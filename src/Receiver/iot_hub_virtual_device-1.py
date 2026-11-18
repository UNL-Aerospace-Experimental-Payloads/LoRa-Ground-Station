"""Virtual IoT device for the Azure IoT Hub lab.

Credit: Luke Doughty identified and demonstrated the IoT Hub workaround
and supplied the original script. This adaptation adds configuration
validation, a default interval, explicit .env loading, and safe cleanup.
Luke's notes identify the original script as AI-assisted.

Install: python -m pip install azure-iot-device python-dotenv
Create .env beside this file with IOTHUB_DEVICE_CONNECTION_STRING and
SEND_INTERVAL_SECONDS=60. Never share the connection string.
This simulator does not read physical sensors or control hardware.
"""

import json
import os
from pathlib import Path
import random
import time
import threading

from dotenv import load_dotenv
from azure.iot.device import IoTHubDeviceClient, Message, MethodResponse


def read_configuration():
    """Read .env beside the script or from project root; existing environment variables take priority."""
    script_dir = Path(__file__).resolve().parent
    project_root = script_dir.parent.parent
    load_dotenv(script_dir / ".env")
    load_dotenv(project_root / ".env")
    connection_string = os.getenv("IOTHUB_DEVICE_CONNECTION_STRING", "").strip()
    if not connection_string:
        raise SystemExit(
            "IOTHUB_DEVICE_CONNECTION_STRING is not set. Check .env beside the script."
        )
    fields = dict(
        part.split("=", 1) for part in connection_string.split(";") if "=" in part
    )
    if not all(fields.get(key) for key in ("HostName", "DeviceId", "SharedAccessKey")):
        raise SystemExit(
            "Use the device's Primary connection string with HostName, DeviceId, "
            "and SharedAccessKey (not a hub policy connection string)."
        )
    try:
        interval = int(os.getenv("SEND_INTERVAL_SECONDS", "15"))
    except ValueError:
        raise SystemExit("SEND_INTERVAL_SECONDS must be a positive integer.") from None
    if interval <= 0:
        raise SystemExit("SEND_INTERVAL_SECONDS must be greater than zero.")
    return connection_string, interval


def main():
    connection_string, interval = read_configuration()
    client = IoTHubDeviceClient.create_from_connection_string(connection_string)

    last_power_on = int(time.time())
    last_command_received = None

    send_lock = threading.Lock()

    def send_telemetry():
        with send_lock:
            payload = json.dumps({
                "Temperature": random.randint(0, 40),
                "WindSpeed": random.randint(0, 40),
                "Humidity": random.randint(0, 100),
                "LastPowerOn": last_power_on,
                "LastCommandReceived": last_command_received
            })

            message = Message(payload)
            message.content_type = "application/json"
            message.content_encoding = "utf-8"

            client.send_message(message)
            print("Sent:", payload, flush=True)

    def on_method(method_request):
        nonlocal last_command_received

        last_command_received = int(time.time())

        print(f"{method_request.name} command received", flush=True)

        if method_request.name == "SendData":
            response = MethodResponse.create_from_method_request(
                method_request, status=200, payload={"result": "ok"}
            )
            client.send_method_response(response)

            send_telemetry()
        else:
            response = MethodResponse.create_from_method_request(
                method_request, status=404,
                payload={"error": "Unknown command"}
            )
            client.send_method_response(response)

    try:
        client.on_method_request_received = on_method
        client.connect()
        print(f"Connected. Sending every {interval} seconds. Ctrl+C to stop.")
        client.patch_twin_reported_properties({
            "LastPowerOn": int(time.time())
        })
        while True:
            send_telemetry()
            time.sleep(interval)
    except KeyboardInterrupt:
        print("\nStopping virtual device.")
    except Exception as exc:
        raise SystemExit(
            f"IoT Hub operation failed ({type(exc).__name__}). "
            "Check credentials, network access, device status, and hub quota."
        ) from None
    finally:
        try:
            client.shutdown()
        except Exception as exc:
            print(f"Cleanup did not finish ({type(exc).__name__}).")


if __name__ == "__main__":
    main()
