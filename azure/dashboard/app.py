"""Local web dashboard for HAB telemetry stored in Azure Table Storage."""

import csv
import io
import json
import os
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any

from azure.core.exceptions import AzureError
from azure.data.tables import TableClient
from azure.identity import DefaultAzureCredential
from dotenv import load_dotenv
from flask import Flask, Response, current_app, jsonify, render_template, request
from werkzeug.utils import secure_filename

MAX_EPOCH_MS = 9_999_999_999_999
MAX_RECORDS = 20_000
PAGE_SIZE = 1_000
DEFAULT_HOURS = 24
MAX_HOURS = 168
CSV_PREFERRED_FIELDS = [
    "PartitionKey",
    "RowKey",
    "DeviceId",
    "Source",
    "EnqueuedTimeUtc",
    "MessageTimestampUtc",
    "PacketKind",
    "Latitude",
    "Longitude",
    "AltitudeM",
    "TemperatureC",
    "PressureHpa",
    "Rssi",
    "Snr",
    "Seq",
    "SessionId",
    "VelDownMps",
    "AgeS",
    "SampleCount",
    "RawPayload",
]

load_dotenv(Path(__file__).resolve().parents[1] / ".env", override=False)


class TelemetryConfigurationError(Exception):
    """Raised when the Azure Table Storage settings are missing."""


def create_app(table_client: TableClient | None = None) -> Flask:
    app = Flask(__name__)
    app.config["TELEMETRY_TABLE_CLIENT"] = table_client
    app.config["MAX_RECORDS"] = MAX_RECORDS

    @app.get("/")
    def index() -> str:
        return render_template("index.html")

    @app.get("/api/telemetry")
    def telemetry() -> tuple[Response, int] | Response:
        hours, error = _requested_hours()
        if error:
            return jsonify(error=error), 400

        try:
            entities, truncated = _fetch_entities(hours)
        except TelemetryConfigurationError as exc:
            current_app.logger.error("%s", exc)
            return jsonify(error=str(exc)), 503
        except AzureError:
            current_app.logger.exception("Azure telemetry query failed")
            return jsonify(error="Unable to read telemetry from Azure Table Storage."), 503

        records, malformed_count = _normalize_entities(entities)
        sessions = _summarize_sessions(records)
        requested_session = request.args.get("session_id")
        selected_session = requested_session
        if selected_session is None and sessions:
            selected_session = sessions[0]["session_id"]
        session_records = [
            record for record in records if record["session_id"] == selected_session
        ]

        return jsonify(
            sessions=sessions,
            selected_session=selected_session,
            records=session_records,
            truncated=truncated,
            malformed_records=malformed_count,
            hours=hours,
        )

    @app.get("/api/export.csv")
    def export_csv() -> tuple[Response, int] | Response:
        hours, error = _requested_hours()
        if error:
            return jsonify(error=error), 400
        session_id = request.args.get("session_id")
        if not session_id:
            return jsonify(error="Choose a session before exporting."), 400

        try:
            entities, _ = _fetch_entities(hours)
        except TelemetryConfigurationError as exc:
            current_app.logger.error("%s", exc)
            return jsonify(error=str(exc)), 503
        except AzureError:
            current_app.logger.exception("Azure telemetry export query failed")
            return jsonify(error="Unable to read telemetry from Azure Table Storage."), 503

        matching = [
            entity
            for entity in entities
            if _session_id(entity, _decode_payload(entity)[0]) == session_id
        ]
        if not matching:
            return jsonify(error="No telemetry records were found for that session."), 404

        output = io.StringIO(newline="")
        fields = _csv_fields(matching)
        writer = csv.DictWriter(output, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        matching.sort(key=_entity_sort_key)
        for entity in matching:
            writer.writerow(
                {field: _csv_value(entity.get(field)) for field in fields}
            )

        filename_session = secure_filename(session_id) or "session"
        return Response(
            output.getvalue(),
            mimetype="text/csv",
            headers={
                "Content-Disposition": (
                    f'attachment; filename="hab-session-{filename_session}.csv"'
                )
            },
        )

    return app


def _requested_hours() -> tuple[int, str | None]:
    raw_hours = request.args.get("hours", str(DEFAULT_HOURS))
    try:
        hours = int(raw_hours)
    except ValueError:
        return DEFAULT_HOURS, "hours must be a whole number from 1 to 168."
    if not 1 <= hours <= MAX_HOURS:
        return DEFAULT_HOURS, "hours must be a whole number from 1 to 168."
    return hours, None


def _table_client() -> TableClient:
    configured = current_app.config.get("TELEMETRY_TABLE_CLIENT")
    if configured is not None:
        return configured

    endpoint = os.environ.get("TELEMETRY_TABLE_ENDPOINT")
    table_name = os.environ.get("TELEMETRY_TABLE_NAME")
    if not endpoint or not table_name:
        raise TelemetryConfigurationError(
            "Set TELEMETRY_TABLE_ENDPOINT and TELEMETRY_TABLE_NAME in azure/.env."
        )

    configured = TableClient(
        endpoint=endpoint,
        table_name=table_name,
        credential=DefaultAzureCredential(),
    )
    current_app.config["TELEMETRY_TABLE_CLIENT"] = configured
    return configured


def _fetch_entities(hours: int) -> tuple[list[dict[str, Any]], bool]:
    cutoff_ms = int(
        (datetime.now(timezone.utc) - timedelta(hours=hours)).timestamp() * 1000
    )
    inverted_cutoff = MAX_EPOCH_MS - cutoff_ms
    # RowKeys start with the inverted epoch timestamp; '~' includes the entire
    # suffix for rows whose timestamp exactly matches the cutoff.
    row_key_ceiling = f"{inverted_cutoff:013d}~"
    query_filter = (
        f"PartitionKey eq 'hab' and RowKey le '{row_key_ceiling}'"
    )
    entities: list[dict[str, Any]] = []
    for entity in _table_client().query_entities(
        query_filter=query_filter,
        results_per_page=PAGE_SIZE,
    ):
        entities.append(dict(entity))
        if len(entities) > current_app.config["MAX_RECORDS"]:
            break

    limit = current_app.config["MAX_RECORDS"]
    truncated = len(entities) > limit
    return entities[:limit], truncated


def _normalize_entities(
    entities: list[dict[str, Any]],
) -> tuple[list[dict[str, Any]], int]:
    records: list[dict[str, Any]] = []
    malformed_count = 0
    for entity in entities:
        payload, malformed = _decode_payload(entity)
        malformed_count += int(malformed)

        timestamp = _iso_timestamp(
            entity.get("MessageTimestampUtc")
            or payload.get("ts")
            or payload.get("last_ts")
        )
        enqueued_at = _iso_timestamp(entity.get("EnqueuedTimeUtc"))
        record = {
            "timestamp": timestamp or enqueued_at,
            "enqueued_at": enqueued_at,
            "session_id": _session_id(entity, payload),
            "sequence": _integer(_first_value(entity.get("Seq"), payload.get("seq"))),
            "packet_kind": _first_value(
                entity.get("PacketKind"), payload.get("pkt"), "unknown"
            ),
            "latitude": _number(
                _first_value(
                    entity.get("Latitude"),
                    payload.get("lat"),
                    payload.get("last_lat"),
                )
            ),
            "longitude": _number(
                _first_value(
                    entity.get("Longitude"),
                    payload.get("lon"),
                    payload.get("last_lon"),
                )
            ),
            "altitude_m": _number(
                _first_value(
                    entity.get("AltitudeM"),
                    payload.get("alt_m"),
                    payload.get("last_alt_m"),
                )
            ),
            "temperature_c": _number(
                _first_value(entity.get("TemperatureC"), payload.get("temp_c"))
            ),
            "pressure_hpa": _number(
                _first_value(entity.get("PressureHpa"), payload.get("pressure_hpa"))
            ),
            "velocity_down_mps": _number(
                _first_value(entity.get("VelDownMps"), payload.get("vel_down_mps"))
            ),
            "rssi": _number(_first_value(entity.get("Rssi"), payload.get("rssi"))),
            "snr": _number(_first_value(entity.get("Snr"), payload.get("snr"))),
            "satellites": _first_value(payload.get("sats")),
            "fix_type": _first_value(payload.get("fix_type")),
            "device_id": entity.get("DeviceId"),
        }
        records.append(record)

    records.sort(key=_record_sort_key)
    return records, malformed_count


def _summarize_sessions(records: list[dict[str, Any]]) -> list[dict[str, Any]]:
    grouped: dict[str, list[dict[str, Any]]] = {}
    for record in records:
        grouped.setdefault(record["session_id"], []).append(record)

    sessions = [
        {
            "session_id": session_id,
            "record_count": len(session_records),
            "first_seen": session_records[0]["timestamp"],
            "latest_seen": session_records[-1]["timestamp"],
        }
        for session_id, session_records in grouped.items()
    ]
    sessions.sort(key=lambda session: session["latest_seen"] or "", reverse=True)
    return sessions


def _session_id(
    entity: dict[str, Any], payload: dict[str, Any] | None = None
) -> str:
    value = entity.get("SessionId")
    if value is None:
        if payload is None:
            payload, _ = _decode_payload(entity)
        value = payload.get("session_id")
    integer_value = _integer(value)
    if integer_value is not None:
        return str(integer_value)
    return str(value) if value is not None else "unknown"


def _decode_payload(entity: dict[str, Any]) -> tuple[dict[str, Any], bool]:
    raw_payload = entity.get("RawPayload")
    if raw_payload is None:
        return {}, False
    try:
        decoded = json.loads(raw_payload)
    except (TypeError, json.JSONDecodeError):
        current_app.logger.warning(
            "Ignoring invalid RawPayload for table row %s",
            entity.get("RowKey", "<unknown>"),
        )
        return {}, True
    if not isinstance(decoded, dict):
        current_app.logger.warning(
            "Ignoring non-object RawPayload for table row %s",
            entity.get("RowKey", "<unknown>"),
        )
        return {}, True
    return decoded, False


def _first_value(*values: Any) -> Any:
    return next((value for value in values if value is not None), None)


def _number(value: Any) -> int | float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    return value if value == value and abs(value) != float("inf") else None


def _integer(value: Any) -> int | None:
    numeric = _number(value)
    if numeric is not None and numeric == int(numeric):
        return int(numeric)
    return None


def _iso_timestamp(value: Any) -> str | None:
    if isinstance(value, datetime):
        parsed = value
    elif isinstance(value, str):
        try:
            parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
        except ValueError:
            return None
    else:
        return None

    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed.astimezone(timezone.utc).isoformat().replace("+00:00", "Z")


def _record_sort_key(record: dict[str, Any]) -> datetime:
    for value in (record["timestamp"], record["enqueued_at"]):
        if value:
            parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
            return parsed
    return datetime.min.replace(tzinfo=timezone.utc)


def _entity_sort_key(entity: dict[str, Any]) -> datetime:
    timestamp = _iso_timestamp(
        entity.get("MessageTimestampUtc") or entity.get("EnqueuedTimeUtc")
    )
    if timestamp:
        return datetime.fromisoformat(timestamp.replace("Z", "+00:00"))
    return datetime.min.replace(tzinfo=timezone.utc)


def _csv_fields(entities: list[dict[str, Any]]) -> list[str]:
    present = {key for entity in entities for key in entity}
    preferred = [field for field in CSV_PREFERRED_FIELDS if field in present]
    return preferred + sorted(present.difference(preferred))


def _csv_value(value: Any) -> Any:
    if isinstance(value, datetime):
        return _iso_timestamp(value) or ""
    if isinstance(value, (dict, list)):
        return json.dumps(value, separators=(",", ":"), ensure_ascii=False)
    return value


app = create_app()


if __name__ == "__main__":
    app.run(host="127.0.0.1", port=int(os.environ.get("PORT", "5000")), debug=False)
