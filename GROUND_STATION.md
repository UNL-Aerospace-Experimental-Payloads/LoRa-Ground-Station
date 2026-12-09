# Ground station bring-up

The Heltec WiFi LoRa 32 V4 receives point-to-point 915 MHz LoRa binary frames from the HAB, checks CRC-16, decodes known layouts, and displays link, position, and live sensor readings on the OLED. It forwards compact JSON over Wi-Fi to Azure IoT Hub. The Azure ingestion function stores records in the `Telemetry` table.

## Flash and operate

1. Confirm the Heltec is the 915 MHz model. Check the PCB revision, connect the 915 MHz antenna, and use a USB-C data cable.
2. For offline RF and OLED tests, leave the firmware credentials unset. For Azure tests, copy `.env.example` to `.env` and fill in the Wi-Fi credentials and ground station device connection string. Alternatively copy `include/secrets.example.h` to `include/secrets.h`. Set the Wi-Fi credentials and the IoT Hub host name, device ID, and symmetric device key. Use the ground station device identity provisioned by [the Azure setup](azure/README.md). For a device connection string, the values are labeled `HostName`, `DeviceId`, and `SharedAccessKey`. Both local credential files are ignored by Git. The header takes precedence when both files exist. For eduroam (WPA2-Enterprise, PEAP/MSCHAPv2), set `WIFI_SSID=eduroam`, `WIFI_EAP_USERNAME` to your TrueYou username (`NUID@nebraska.edu`), and `WIFI_PASSWORD` to your TrueYou password. `WIFI_EAP_IDENTITY=anonymous@nebraska.edu` is optional. The firmware does not validate the RADIUS server certificate.
3. Run these commands in the PlatformIO terminal. The first target is for V4.2 (GPIO 46 selects FEM receive mode). For V4.3.1 hardware with GPIO 5 for the FEM mode, replace both target arguments with `heltec_wifi_lora_32_v43`. Check the board revision and pinout before selecting a target.

   ```powershell
   pio run -e heltec_wifi_lora_32_v4
   pio run -e heltec_wifi_lora_32_v4 -t upload
   pio device monitor -b 115200
   ```

4. Look for `Listening on 915 MHz LoRa.` in serial. The OLED rotates every 3 s through **Link**, **Position**, and **Sensors**. Sensors shows the latest received temperature, pressure, acceleration, and magnetic field. It shows `NO DATA` before the first reading and `STALE` after 6 s without telemetry. The position page marks a current fix stale after 30 s without a position frame. For cloud testing, use a 2.4 GHz Wi-Fi network with Internet access that permits NTP and outbound TCP 8883. The Azure status should move through Wi-Fi and clock synchronization to `online`.
5. Verify the matching `session_id` and `seq` in the Azure Storage browser under `Telemetry` → partition `hab` → `RawPayload`. The serial publish line confirms a local MQTT send. The table row confirms Azure ingestion.

## Interfaces

| Interface | Contract |
| --- | --- |
| HAB → Heltec | 915.0 MHz, 500 kHz bandwidth, SF9, coding rate 4/5, sync word `0x12`, 8-symbol preamble, explicit header, normal IQ, LoRa PHY CRC enabled |
| HAB payload | Binary protocol v1 frames per [phase1-hab-link-design.md](docs/design/phase1-hab-link-design.md) (14-byte little-endian header + payload + 2-byte CRC-16/CCITT-FALSE, up to 255 bytes). The Heltec decodes telemetry layout 1 (type 1, 69 bytes) and position (type 4, 39 bytes). Other CRC-valid frames are forwarded as `pkt: "unknown"` with metadata. |
| Telemetry summaries | Every nonempty 10 s window sends the latest decoded telemetry with its original identifiers, pressure, temperature, available GNSS fields, RSSI/SNR, and `sample_count` for the most recent payload session in that window. Acceleration and magnetic field are displayed locally and printed on serial. |
| Position | Each received position frame is separately queued as compact JSON. It retains `pos`, the available GPS fields, and distinct `last_*` keys for a last-known fix. |
| Heltec → IoT Hub | MQTT over TLS on TCP 8883, using the ground station device ID and a short-lived SAS token. Telemetry publishes to `devices/<device-id>/messages/events/` with JSON content metadata. |
| Diagnostics | `source: ground` records carry `event`, `error_code`, `detail`, `uptime_ms`, and a UTC `ts` estimated from the synchronized clock and elapsed time in queue. They appear in the `ground` partition. Radio, Wi-Fi, MQTT, watchdog, and quota transition (`QUOTA_POSITION_ONLY`, `QUOTA_STOPPED`) events have separate codes. |
| OLED | Onboard SSD1306 I²C at `0x3C`, SDA 17, SCL 18, reset 21, Vext GPIO 36 active low. |
| SX1262 | Integrated SPI device. NSS 8, SCK 9, MOSI 10, MISO 11, reset 12, BUSY 13, DIO1 14. |

Bench packet (`telemetry_fix`, 69 bytes, from [frames_v1.json](test/golden/frames_v1.json)):

```text
01010103002900000070170000350100e6aa472efb8fc2f53dcdcc4cbdc3f51c412829b037b5fe96b69c534938d8ac541807905cc600509a440000a8c00903a0b90d6b7e3c
```

Example Azure telemetry summary when this is the only sample in the window:

```json
{"pkt":"telemetry","vehicle_id":1,"session_id":3,"seq":41,"tick":6000,"layout":1,"pressure_hpa":875.00,"temp_c":-12.34,"lat":40.8202456,"lon":-96.7012345,"alt_m":1234.5,"vel_down_mps":-5.25,"sats":9,"fix_type":3,"ts":"2026-11-30T18:00:00Z","source":"hab","rssi":-98.5,"snr":7.25,"sample_count":1}
```

The receiver and display keep running while Azure reconnects. It buffers up to eight HAB records plus eight diagnostics in RAM, drops new records when their queue is full, and clears the queues on reset. MQTT uses QoS 0. Ground firmware discards frames that fail LoRa PHY CRC, length/framing checks, or CRC-16/CCITT-FALSE, and enforces the IoT Hub F1 daily quota guard (position-only at 7,000 512-byte blocks, stopped at 7,800 of 8,000, persisted per UTC day in ESP32 `Preferences`). For local raw capture, add `-DHAB_LOG_RAW_FRAMES` to the build flags for your Heltec target. This prints CRC-valid binary frames as base64 on serial. The Azure `RawPayload` column stores the compact JSON.

## Communication verification

Record sender and receiver revisions, settings, date, locations, known source values, and sent and received sequence numbers with each result.

| Check | Procedure | Pass | Result |
| --- | --- | --- | --- |
| OLED and offline | Power up with no Azure credentials and tilt the transmitting HAB, then stop the transmitter | Link, Position, and Sensors update. Acceleration responds to tilt, Sensors eventually shows `STALE`, and Azure shows `offline mode` | Hardware pending |
| Sync word | HAB at `0x12`; Heltec at `0x12` | Frames received; if not, record it and try RadioLib's two-byte `0x1424` | Hardware pending |
| Decode | `HAB_example` running, 50 telemetry and 10 position frames | Serial records match the HAB's SD frames (`krnl decode_log.py --frames`) for every `seq` | Hardware pending |
| Corruption | A krnl ground-test frame with a bad CRC-16 (or a second sender with a bad frame) | `Bad` +1; no Azure row | Hardware pending |
| Azure | Send known telemetry sequences and both current and last-known position frames | One summary per nonempty 10 s window and one record per position frame. Check `seq`, `sample_count`, and position state in `RawPayload`, which omits `raw` | Hardware and Azure pending |
| Queue | Disconnect Wi-Fi across a summary interval, then reconnect before the queue fills | OLED continues updating and queued summaries and positions arrive after reconnect | Hardware and Azure pending |
| Quota | Temporarily set the thresholds to `20` and `30` | States change at 20 and 30; position still arrives between them; restore the constants | Hardware and Azure pending |
| Recovery view | HAB indoors after a fix outdoors | Position page shows `LAST` with a growing age | Hardware pending |
| Range | Kiewit Hall floor 5 to outside Knoll or Avery Hall | Sent, received, lost, RSSI, SNR recorded | Field test pending |

If nothing arrives, check the frequency, modem settings, antenna, and PCB revision. If the radio shows good RSSI but rejects packets, compare the actual sender bytes against the binary packet ICD in [phase1-hab-link-design.md](docs/design/phase1-hab-link-design.md) and [frames_v1.json](test/golden/frames_v1.json). If serial shows decoded packets but the table is empty, check the OLED Azure state, 2.4 GHz connectivity, device credentials, and ingestion function.
