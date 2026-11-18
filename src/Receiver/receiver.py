
import json
import os
import sqlite3
from pathlib import Path

from dotenv import load_dotenv
from azure.eventhub import EventHubConsumerClient

BASE_DIR = Path(__file__).resolve().parent
PROJECT_ROOT = BASE_DIR.parent.parent
DB_PATH = BASE_DIR / "telemetry.db"

# Load local directory .env if present, then fallback to project root .env
load_dotenv(BASE_DIR / ".env")
load_dotenv(PROJECT_ROOT / ".env")

CONNECTION_STRING = os.getenv("EVENTHUB_CONNECTION_STRING", "")
CONSUMER_GROUP = os.getenv("EVENTHUB_CONSUMER_GROUP", "dashboard")

if not CONNECTION_STRING:
    raise SystemExit("EVENTHUB_CONNECTION_STRING is missing.")


def initialize_database():
    with sqlite3.connect(DB_PATH) as conn:
        conn.execute("""
            CREATE TABLE IF NOT EXISTS telemetry (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                device_id TEXT NOT NULL,
                timestamp TEXT NOT NULL,
                temperature REAL,
                wind_speed REAL,
                humidity REAL,
                last_power_on INTEGER,
                last_command_received INTEGER
            )
        """)


def on_event(partition_context, event):
    if event is None:
        return

    try:
        payload = json.loads(event.body_as_str())

        properties = event.system_properties or {}

        device_id = properties.get(
            b"iothub-connection-device-id"
        )

        if device_id is None:
            device_id = properties.get(
                "iothub-connection-device-id"
            )

        if isinstance(device_id, bytes):
            device_id = device_id.decode("utf-8")

        device_id = device_id or payload.get(
            "DeviceId", "Unknown"
        )

        timestamp = event.enqueued_time.isoformat()

        with sqlite3.connect(DB_PATH, timeout=30) as conn:
            conn.execute("""
                INSERT INTO telemetry (
                    device_id, timestamp, temperature,
                    wind_speed, humidity, last_power_on,
                    last_command_received
                )
                VALUES (?, ?, ?, ?, ?, ?, ?)
            """, (
                device_id,
                timestamp,
                payload.get("Temperature"),
                payload.get(
                    "WindSpeed",
                    payload.get("Wind Speed")
                ),
                payload.get("Humidity"),
                payload.get("LastPowerOn"),
                payload.get("LastCommandReceived")
            ))

        print(
            f"Received from {device_id}: {payload}",
            flush=True
        )

    except (ValueError, TypeError, sqlite3.Error) as exc:
        print(f"Error processing telemetry: {exc}")


def main():
    initialize_database()

    client = EventHubConsumerClient.from_connection_string(
        conn_str=CONNECTION_STRING,
        consumer_group=CONSUMER_GROUP
    )

    print("Listening for IoT Hub telemetry...")

    try:
        with client:
            client.receive(
                on_event=on_event,
                starting_position="@latest"
            )
    except KeyboardInterrupt:
        print("\nReceiver stopped.")


if __name__ == "__main__":
    main()
