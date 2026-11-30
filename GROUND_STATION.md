# Ground station bring-up

The Heltec WiFi LoRa 32 V4 receives point-to-point 915 MHz LoRa from the HAB, decodes the telemetry, displays link status, and forwards data over Wi-Fi to Azure IoT Hub. The Azure ingestion function stores it in the `Telemetry` table.

## Flash and operate

1. Confirm the Heltec is the 915 MHz model. Check the PCB revision, connect the 915 MHz antenna, and use a USB-C data cable.
2. For offline RF and OLED tests, leave the firmware credentials unset. For Azure tests, copy `.env.example` to `.env` and fill in the Wi-Fi credentials and ground station device connection string. Alternatively copy `include/secrets.example.h` to `include/secrets.h`. Set the Wi-Fi credentials and the IoT Hub host name, device ID, and symmetric device key. Use the ground station device identity provisioned by [the Azure setup](azure/README.md). For a device connection string, the values are labeled `HostName`, `DeviceId`, and `SharedAccessKey`. Both local credential files are ignored by Git. The header takes precedence when both files exist.
3. Run these commands in the PlatformIO terminal. The first target is for V4.2 (GPIO 46 selects FEM receive mode). For V4.3.1 hardware with GPIO 5 for the FEM mode, replace both target arguments with `heltec_wifi_lora_32_v43`. Check the board revision and pinout before selecting a target.

   ```powershell
   pio run -e heltec_wifi_lora_32_v4
   pio run -e heltec_wifi_lora_32_v4 -t upload
   pio device monitor -b 115200
   ```

4. Look for `Listening on 915 MHz LoRa.` in serial. The OLED shows radio state, Azure state, decoded and rejected packet counts, queue drops, and RSSI/SNR for the latest decoded packet. For cloud testing, use a 2.4 GHz Wi-Fi network with Internet access that permits NTP and outbound TCP 8883. The Azure status should move through Wi-Fi and clock synchronization to `online`.
5. Verify the matching `session_id` and `seq` in the Azure Storage browser under `Telemetry` → partition `hab` → `RawPayload`. The serial publish line confirms a local MQTT send. The table row confirms Azure ingestion.

## Interfaces

| Interface | Contract |
| --- | --- |
| HAB → Heltec | 915 MHz, 125 kHz bandwidth, SF9, coding rate 4/7, private sync word `0x12`, 8-symbol preamble, explicit header, normal IQ, LoRa PHY CRC enabled |
| HAB payload | One nonempty UTF-8 JSON object per packet, up to 255 bytes. Bench format follows the existing receiver branch. Confirm the flight-side serializer and settings before testing the real transmitter. The lab’s RadioHead sender uses its own framing and binary struct. |
| Telemetry fields | Preserve supplied fields such as `session_id`, `seq`, `ts` (ISO 8601 UTC), `lat` and `lon` (degrees), `alt_m`, `temp_c`, `pressure_hpa`, and IMU data. Supplied non-null location and environmental values must be numbers. The ground station adds `source: hab`, `rssi` (dBm), and `snr` (dB). |
| Heltec → IoT Hub | MQTT over TLS on TCP 8883, using the ground station device ID and a short-lived SAS token. Telemetry publishes to `devices/<device-id>/messages/events/` with JSON content metadata. |
| Diagnostics | `source: ground` records carry `event`, `error_code`, `detail`, `uptime_ms`, and a UTC `ts` estimated from the synchronized clock and elapsed time in queue. They appear in the `ground` partition. Radio, Wi-Fi, MQTT, and watchdog events have separate diagnostic codes. |
| OLED | Onboard SSD1306 I²C at `0x3C`, SDA 17, SCL 18, reset 21, Vext GPIO 36 active low. |
| SX1262 | Integrated SPI device. NSS 8, SCK 9, MOSI 10, MISO 11, reset 12, BUSY 13, DIO1 14. |

Bench packet:

```json
{"session_id":"gs-bench-01","seq":1,"ts":"2026-11-19T18:00:00Z","lat":40.82,"lon":-96.70,"alt_m":1200.5,"temp_c":4.2,"pressure_hpa":875.0}
```

The receiver keeps running while Azure reconnects. It buffers up to eight telemetry records plus eight diagnostics in RAM, drops new records when their queue is full, and clears the queues on reset. MQTT uses QoS 0. Ground firmware discards bad PHY CRC and malformed packet data. Azure-side checksum validation in E7 needs an agreed application checksum with the flight and cloud leads. The requirements tables cover downlink, so the firmware currently runs in receive mode.

## Communication verification

Record sender and receiver revisions, settings, date, locations, known source values, and sent and received sequence numbers with each result.

| Check | Procedure and evidence | Result |
| --- | --- | --- |
| OLED and offline operation | Power up without Azure credentials. Confirm `915 MHz RX` and `offline mode`. Send the bench packet. Save the serial line and photograph the OLED. | Hardware pending |
| E2 and E8 packet decoding and recovery | Send valid sequence 1, malformed JSON over LoRa with valid PHY CRC, then valid sequence 3. Confirm serial fields match the sender, OLED shows 2 RX and 1 Bad, and Azure has only sequences 1 and 3 as HAB telemetry. | Hardware and Azure pending |
| E3 and E5 Azure forwarding | With the ground station online, send 50 numbered packets at the payload's planned cadence. Compare sender, receiver, and Azure sequence counts. Compute delivery as unique Azure records divided by packets sent. | Hardware and Azure pending |
| Queue recovery and E12 | Disconnect Wi-Fi, send three numbered packets, and keep the hotspot off past the Wi-Fi diagnostic threshold. Reconnect and verify the three packets and the Wi-Fi diagnostic in their respective Azure partitions. | Hardware and Azure pending |
| C1 and E1 RF range | Send a known numbered sequence from Kiewit Hall floor 5 to the station outside Knoll or Avery Hall. Record sent/decoded counts, RSSI, SNR, and antenna placement. | Field test pending |
| E11 and E12 watchdog recovery | On the bench, temporarily add a one-time stall longer than the framework watchdog interval to the receive loop. Confirm a reboot, renewed reception, and a `WATCHDOG_RESET` record in Azure. Restore the standard build before further tests. | Hardware and Azure pending |

If nothing arrives, check the frequency, modem settings, antenna, and PCB revision. If the radio shows good RSSI but rejects packets, compare the actual sender bytes against the JSON example. If serial shows decoded packets but the table is empty, check the OLED Azure state, 2.4 GHz connectivity, device credentials, and ingestion function.
