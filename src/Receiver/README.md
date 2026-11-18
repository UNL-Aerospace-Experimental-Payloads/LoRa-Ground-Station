# ESP32 LoRa receiver

The PlatformIO firmware in `main.cpp` targets the Heltec WiFi LoRa 32 V4
(ESP32-S3 with integrated SX1262). The older `ESP-sc-gway` sketch is a
single-channel SX127x LoRaWAN gateway from another project; it is not the
firmware built by this PlatformIO configuration.

## Configure and build

1. Deploy the Azure resources as described in [`azure/README.md`](../../azure/README.md).
   Azure deployment configuration (Subscription, Tenant, Client ID, Resource Group) is stored in GitHub Secrets & Variables to enable automated deployment via GitHub Actions.
   The deploy workflow registers the device identities. For manual setup:

   ```powershell
   az iot hub device-identity create --hub-name $env:IOTHUB_NAME --device-id ground-station-esp32
   az iot hub device-identity connection-string show --hub-name $env:IOTHUB_NAME --device-id ground-station-esp32
   ```

2. Configure secrets using `.env` (recommended) or `include/secrets.h`:
   - **Using `.env` (Recommended)**: Copy `.env.example` in the project root to `.env` and fill in:
     - `WIFI_SSID` and `WIFI_PASSWORD`
     - `GROUND_STATION_CONNECTION_STRING` (or discrete `IOTHUB_HOSTNAME`, `IOTHUB_DEVICE_ID`, `IOTHUB_DEVICE_KEY`)
     PlatformIO automatically injects these definitions via `scripts/load_env.py` during build.
   - **Using `include/secrets.h`**: Copy `include/secrets.example.h` to `include/secrets.h` and fill in the macros directly.

3. Build and upload with PlatformIO:

   ```powershell
   # If you haven't yet, create your local .env
   Copy-Item .env.example .env

   # Build firmware
   pio run -e heltec_wifi_lora_32_v4

   # Upload firmware to ESP32 (connect board via USB-C)
   pio run -e heltec_wifi_lora_32_v4 -t upload

   # Monitor serial output (115200 baud)
   pio device monitor -b 115200
   ```

The firmware starts LoRa reception even when Wi-Fi/Azure configuration is
missing. It queues up to eight telemetry records in RAM while Azure is
unavailable; records beyond that limit are logged and dropped. Queued records
are not retained across a reset.

## HAB packet contract

Transmit a UTF-8 JSON object over LoRa. Keep it within the 255-byte LoRa payload
limit and use the exact radio settings below on both ends:

| Setting | Value |
| --- | --- |
| Frequency | 915 MHz |
| Bandwidth | 125 kHz |
| Spreading factor | SF9 |
| Coding rate | 4/7 |
| Sync word | `0x12` |
| CRC | 2-byte LoRa CRC |

Example payload (the sensor values and timestamp are illustrative):

```json
{"session_id":"demo-01","seq":1,"ts":"2026-11-13T16:00:00Z","lat":40.82,"lon":-96.70,"alt_m":12000.5,"temp_c":-40.1,"pressure_hpa":190.2}
```

The receiver validates JSON objects, adds `"source":"hab"` and radio `rssi` /
`snr`, then publishes the result to the IoT Hub device-to-cloud telemetry
endpoint over MQTT/TLS. Azure's existing `ingest_telemetry` function stores the
recognized numeric fields and preserves the complete body in `RawPayload`.
The IoT Hub enqueue time is used as the server timestamp; `ts` is the optional
payload timestamp.
