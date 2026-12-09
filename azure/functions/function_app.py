"""Azure Functions for the LoRa HAB ground station (Python v2 programming model).

Data flow:
    HAB (Teensy 4.1) --LoRa--> ground station (ESP32) --MQTT--> IoT Hub
    IoT Hub --> ingest_telemetry --> Azure Table Storage "Telemetry" --> matplotlib web app

Command flow:
    POST /api/commands --> send_command --> IoT Hub direct method on the ESP32 --LoRa--> HAB

Telemetry table layout:
    PartitionKey = source ("hab" or "ground")
    RowKey       = "<inverted epoch ms>_<device id>_<sequence number>", so queries return newest first
"""

import json
import logging
import math
import os
from collections import defaultdict
from datetime import datetime, timezone
from functools import lru_cache
from itertools import islice
from typing import Any, List

import azure.functions as func
import requests
from azure.data.tables import TableClient
from azure.identity import DefaultAzureCredential

app = func.FunctionApp(http_auth_level=func.AuthLevel.FUNCTION)

IOTHUB_API_VERSION = "2021-04-12"
IOTHUB_SCOPE = "https://iothubs.azure.net/.default"
MAX_EPOCH_MS = 9_999_999_999_999
TABLE_BATCH_LIMIT = 100
LANDING_SAMPLE_COUNT = 60
NUMERIC_FIELDS = {
    "lat": "Latitude",
    "lon": "Longitude",
    "alt_m": "AltitudeM",
    "temp_c": "TemperatureC",
    "pressure_hpa": "PressureHpa",
    "rssi": "Rssi",
    "snr": "Snr",
    "seq": "Seq",
    "session_id": "SessionId",
    "vel_down_mps": "VelDownMps",
    "age_s": "AgeS",
    "sample_count": "SampleCount",
}

_credential = DefaultAzureCredential()


@lru_cache(maxsize=1)
def _telemetry_table() -> TableClient:
    return TableClient(
        endpoint=os.environ["TELEMETRY_TABLE_ENDPOINT"],
        table_name=os.environ["TELEMETRY_TABLE_NAME"],
        credential=_credential,
    )


@app.function_name("ingest_telemetry")
@app.event_hub_message_trigger(
    arg_name="events",
    event_hub_name="%IOTHUB_EVENTHUB_NAME%",
    connection="IOTHUB_EVENTS_CONNECTION",
    consumer_group="%IOTHUB_CONSUMER_GROUP%",
    cardinality=func.Cardinality.MANY,
)
def ingest_telemetry(events: List[func.EventHubEvent]) -> None:  # the worker rejects built-in list[...] here
    """Writes device-to-cloud messages from IoT Hub into the Telemetry table.

    Expected JSON body sent by the ESP32 (all fields optional):
        {"source": "hab", "ts": "2026-11-11T17:00:00Z", "lat": 40.82, "lon": -96.70,
         "alt_m": 12000.5, "temp_c": -40.1, "pressure_hpa": 190.2, "rssi": -98, "snr": 7.5}
    """
    entities = [e for e in (_to_telemetry_entity(event) for event in events) if e]

    # Table transactions must share a PartitionKey and hold at most 100 unique entities.
    by_partition: dict[str, dict[str, dict[str, Any]]] = defaultdict(dict)
    for entity in entities:
        by_partition[entity["PartitionKey"]][entity["RowKey"]] = entity

    table = _telemetry_table()
    for partition in by_partition.values():
        rows = list(partition.values())
        for start in range(0, len(rows), TABLE_BATCH_LIMIT):
            # Upsert so Event Hubs at-least-once redeliveries overwrite instead of duplicating.
            table.submit_transaction(
                [("upsert", row) for row in rows[start : start + TABLE_BATCH_LIMIT]]
            )

    logging.info("Stored %d of %d IoT Hub messages", len(entities), len(events))


@app.function_name("send_command")
@app.route(route="commands", methods=["POST"])
def send_command(req: func.HttpRequest) -> func.HttpResponse:
    """Invokes a direct method on the ground station, which can relay it to the HAB over LoRa.

    Request body: {"method": "relayToHab", "payload": {"cmd": "ping"}, "deviceId": "<optional>"}
    The ESP32 firmware must register a handler for the method name.
    """
    try:
        body = req.get_json()
    except ValueError:
        return _json_response({"error": "Body must be JSON."}, 400)
    if not isinstance(body, dict):
        return _json_response({"error": "Body must be a JSON object."}, 400)

    method = body.get("method", "relayToHab")
    device_id = body.get("deviceId") or os.environ["GROUND_STATION_DEVICE_ID"]
    url = (
        f"https://{os.environ['IOTHUB_HOSTNAME']}/twins/{device_id}/methods"
        f"?api-version={IOTHUB_API_VERSION}"
    )
    token = _credential.get_token(IOTHUB_SCOPE).token
    try:
        response = requests.post(
            url,
            json={
                "methodName": method,
                "payload": body.get("payload", {}),
                "responseTimeoutInSeconds": 30,
                "connectTimeoutInSeconds": 10,
            },
            headers={"Authorization": f"Bearer {token}"},
            timeout=45,
        )
    except requests.RequestException as exc:
        logging.exception("Direct method call failed")
        return _json_response({"error": str(exc)}, 502)

    return func.HttpResponse(
        response.text, status_code=response.status_code, mimetype="application/json"
    )


@app.function_name("predict_landing")
@app.route(route="landing-prediction", methods=["GET"])
def predict_landing(req: func.HttpRequest) -> func.HttpResponse:
    """Stub: returns the latest HAB fix as a placeholder landing prediction.

    TODO: replace with a real model (e.g. descent-rate + wind-drift integration), and
    consider switching to a timer trigger that stores predictions in their own table.
    """
    entities = _telemetry_table().query_entities(
        "PartitionKey eq 'hab'",
        select=["MessageTimestampUtc", "EnqueuedTimeUtc", "Latitude", "Longitude", "AltitudeM"],
        results_per_page=LANDING_SAMPLE_COUNT,
    )
    with_fix = (e for e in entities if e.get("Latitude") is not None and e.get("Longitude") is not None)
    samples = [dict(e) for e in islice(with_fix, LANDING_SAMPLE_COUNT)]
    if not samples:
        return _json_response({"status": "no_data"}, 404)

    latest = samples[0]
    return _json_response(
        {
            "status": "stub",
            "samplesUsed": len(samples),
            "latestFix": latest,
            "predictedLanding": {
                "latitude": latest["Latitude"],
                "longitude": latest["Longitude"],
            },
        }
    )


def _to_telemetry_entity(event: func.EventHubEvent) -> dict[str, Any] | None:
    try:
        body = json.loads(event.get_body().decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        logging.warning("Skipping non-JSON message (sequence %s)", event.sequence_number)
        return None
    if not isinstance(body, dict):
        logging.warning("Skipping non-object JSON message (sequence %s)", event.sequence_number)
        return None

    device_id = (event.iothub_metadata or {}).get("connection-device-id", "unknown")
    enqueued = _utc_datetime(event.enqueued_time) or datetime.now(timezone.utc)
    default_source = "hab" if device_id == os.environ.get("HAB_DEVICE_ID") else "ground"
    source = _key_safe(str(body.get("source", default_source)))[:32]
    inverted_ms = MAX_EPOCH_MS - int(enqueued.timestamp() * 1000)

    entity: dict[str, Any] = {
        "PartitionKey": source,
        "RowKey": f"{inverted_ms:013d}_{_key_safe(device_id)}_{event.sequence_number}",
        "DeviceId": device_id,
        "Source": source,
        "EnqueuedTimeUtc": enqueued,
        "RawPayload": json.dumps(body),
    }
    message_time = _utc_datetime(body.get("ts"))
    if message_time:
        entity["MessageTimestampUtc"] = message_time
    pkt = body.get("pkt")
    if isinstance(pkt, str) and pkt:
        entity["PacketKind"] = pkt[:32]
    for json_name, column in NUMERIC_FIELDS.items():
        value = body.get(json_name)
        # Tables can't store nulls, and bool is a subclass of int.
        if isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value):
            entity[column] = float(value)
    return entity


def _utc_datetime(value: Any) -> datetime | None:
    """Parses a datetime or ISO 8601 string into an aware UTC datetime."""
    if isinstance(value, str):
        try:
            value = datetime.fromisoformat(value)
        except ValueError:
            return None
    if not isinstance(value, datetime):
        return None
    if value.tzinfo is None:
        return value.replace(tzinfo=timezone.utc)
    return value.astimezone(timezone.utc)


def _key_safe(value: str) -> str:
    """Replaces characters that aren't allowed in Table PartitionKey/RowKey values."""
    return "".join("_" if c in "/\\#?" or ord(c) < 0x20 or 0x7F <= ord(c) <= 0x9F else c for c in value)


def _json_response(payload: dict[str, Any], status_code: int = 200) -> func.HttpResponse:
    return func.HttpResponse(
        json.dumps(payload, default=str), status_code=status_code, mimetype="application/json"
    )
