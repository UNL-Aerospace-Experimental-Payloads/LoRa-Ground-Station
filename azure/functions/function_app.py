"""Azure Functions for the LoRa HAB ground station (Python v2 programming model).

Data flow:
    HAB (Teensy 4.1) --LoRa--> ground station (ESP32) --MQTT--> IoT Hub
    IoT Hub --> ingest_telemetry --> Azure SQL dbo.Telemetry --> matplotlib web app

Command flow:
    POST /api/commands --> send_command --> IoT Hub direct method on the ESP32 --LoRa--> HAB
"""

import json
import logging
import os
import uuid
from datetime import datetime, timezone
from typing import Any

import azure.functions as func
import requests
from azure.identity import DefaultAzureCredential

app = func.FunctionApp(http_auth_level=func.AuthLevel.FUNCTION)

IOTHUB_API_VERSION = "2021-04-12"
IOTHUB_SCOPE = "https://iothubs.azure.net/.default"
TELEMETRY_NAMESPACE = uuid.UUID("5d0c1f0e-7a52-4b8e-9a43-2f3c6f4d8b10")

_credential = DefaultAzureCredential()


@app.function_name("ingest_telemetry")
@app.event_hub_message_trigger(
    arg_name="events",
    event_hub_name="%IOTHUB_EVENTHUB_NAME%",
    connection="IOTHUB_EVENTS_CONNECTION",
    consumer_group="%IOTHUB_CONSUMER_GROUP%",
    cardinality=func.Cardinality.MANY,
)
@app.sql_output(
    arg_name="rows",
    command_text="[dbo].[Telemetry]",
    connection_string_setting="SqlConnectionString",
)
def ingest_telemetry(
    events: list[func.EventHubEvent], rows: func.Out[func.SqlRowList]
) -> None:
    """Writes device-to-cloud messages from IoT Hub into dbo.Telemetry.

    Expected JSON body sent by the ESP32 (all fields except the body itself are optional):
        {"source": "hab", "ts": "2026-11-11T17:00:00Z", "lat": 40.82, "lon": -96.70,
         "alt_m": 12000.5, "temp_c": -40.1, "pressure_hpa": 190.2, "rssi": -98, "snr": 7.5}
    """
    telemetry = [row for row in (_to_telemetry_row(e) for e in events) if row]
    if telemetry:
        rows.set(func.SqlRowList(func.SqlRow.from_dict(r) for r in telemetry))
    logging.info("Stored %d of %d IoT Hub messages", len(telemetry), len(events))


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
@app.sql_input(
    arg_name="recent",
    command_text=(
        "SELECT TOP (60) MessageTimestampUtc, EnqueuedTimeUtc, Latitude, Longitude, AltitudeM "
        "FROM dbo.Telemetry "
        "WHERE Source = 'hab' AND Latitude IS NOT NULL AND Longitude IS NOT NULL "
        "ORDER BY COALESCE(MessageTimestampUtc, EnqueuedTimeUtc) DESC"
    ),
    command_type="Text",
    connection_string_setting="SqlConnectionString",
)
def predict_landing(req: func.HttpRequest, recent: func.SqlRowList) -> func.HttpResponse:
    """Stub: returns the latest HAB fix as a placeholder landing prediction.

    TODO: replace with a real model (e.g. descent-rate + wind-drift integration), and
    consider switching to a timer trigger that writes predictions to a SQL table.
    """
    samples = [json.loads(row.to_json()) for row in recent]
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


def _to_telemetry_row(event: func.EventHubEvent) -> dict[str, Any] | None:
    try:
        body = json.loads(event.get_body().decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        logging.warning("Skipping non-JSON message (sequence %s)", event.sequence_number)
        return None
    if not isinstance(body, dict):
        logging.warning("Skipping non-object JSON message (sequence %s)", event.sequence_number)
        return None

    device_id = (event.iothub_metadata or {}).get("connection-device-id", "unknown")
    enqueued = event.enqueued_time or datetime.now(timezone.utc)
    default_source = "hab" if device_id == os.environ.get("HAB_DEVICE_ID") else "ground"

    return {
        # Deterministic ID so Event Hubs at-least-once redeliveries upsert instead of duplicating.
        "Id": str(uuid.uuid5(TELEMETRY_NAMESPACE, f"{device_id}:{event.sequence_number}")),
        "DeviceId": device_id,
        "Source": str(body.get("source", default_source))[:32],
        "MessageTimestampUtc": _sql_datetime(body.get("ts")),
        "EnqueuedTimeUtc": _sql_datetime(enqueued),
        "Latitude": body.get("lat"),
        "Longitude": body.get("lon"),
        "AltitudeM": body.get("alt_m"),
        "TemperatureC": body.get("temp_c"),
        "PressureHpa": body.get("pressure_hpa"),
        "Rssi": body.get("rssi"),
        "Snr": body.get("snr"),
        "RawPayload": json.dumps(body),
    }


def _sql_datetime(value: Any) -> str | None:
    """Normalizes a datetime or ISO 8601 string to a naive UTC string accepted by DATETIME2."""
    if isinstance(value, str):
        try:
            value = datetime.fromisoformat(value)
        except ValueError:
            return None
    if not isinstance(value, datetime):
        return None
    if value.tzinfo is not None:
        value = value.astimezone(timezone.utc).replace(tzinfo=None)
    return value.isoformat(timespec="milliseconds")


def _json_response(payload: dict[str, Any], status_code: int = 200) -> func.HttpResponse:
    return func.HttpResponse(
        json.dumps(payload, default=str), status_code=status_code, mimetype="application/json"
    )
