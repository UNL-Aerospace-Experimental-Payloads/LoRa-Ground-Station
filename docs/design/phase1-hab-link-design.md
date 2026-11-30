# Phase 1 HAB Link: Frame Decoder, Forwarding, and Quota Guard — Design Doc

Status: **decisions by Luke 2026-11-30.** Phase 1 of closing the gap between the AXP flight kernel
(krnl) and this ground station. The flight-side companion is `krnl/docs/design/downlink-phase1-design.md`.
**The packet ICD (§5 here) is copied from that doc, which is the source of truth.** If they disagree,
the krnl doc wins; raise it rather than picking one.

Work one step of §13 per branch and PR. Do not decide anything §3 leaves open; ask.

---

## 1. Goal

The HAB and this ground station cannot talk today: the radio settings differ, and the firmware accepts
only JSON while the HAB sends binary frames. Phase 1 makes the first end-to-end link work:

```
HAB (krnl) ──LoRa, binary frames──► Heltec: check, decode, JSON + raw ──MQTT──► IoT Hub ──► ingest_telemetry ──► Telemetry table
```

- The firmware checks each frame, decodes the two layouts it knows (telemetry layout 1 and the
  kernel-standard position packet) into the JSON that Azure already ingests, and attaches the whole
  frame as base64 (`raw`).
- A frame it does not know is still forwarded, with its header fields and `raw`. Nothing that passes
  the CRC is dropped for being unfamiliar.
- The firmware keeps the IoT Hub F1 daily quota from cutting off position reports (§8).
- The OLED shows the position, so the recovery team has it without internet (§9).

Phase 2 (not this doc) turns the firmware into a raw forwarder and moves all decoding to Azure, so new
experiments need no reflash. Phase 1 keeps that open by always sending `raw` and never dropping
unknown frames.

## 2. What exists today

| Piece | State |
|---|---|
| `src/ground_station.cpp` | SX1262 RX at 125 kHz, SF9, 4/7; `decodePacket()` accepts one JSON object; Wi-Fi, NTP, MQTT to IoT Hub with SAS; 8-deep telemetry and diagnostic queues; watchdog |
| `src/ground_display.cpp` | One status screen: LoRa, Azure, RX/Bad counts, queue drops, RSSI/SNR |
| `azure/functions/function_app.py` | `ingest_telemetry` stores any JSON body; maps `lat`, `lon`, `alt_m`, `temp_c`, `pressure_hpa`, `rssi`, `snr` to columns; `ts` to `MessageTimestampUtc`; `source` to the partition |
| `platformio.ini` | Merge conflict over `default_envs` resolved to `heltec_wifi_lora_32_v4` |
| `.gitignore` | Contains `lib/` (from the Python template). **It hides PlatformIO's `lib/` folder from Git**, so §10 removes that line |
| Tests | None (`test/README` only) |

## 3. Decisions

| # | Question | Decision | By |
|---|---|---|---|
| 1 | Header now or later | Now: every frame has the 14-byte header | Luke, 2026-11-30 |
| 2 | Version and type values | Version 1; types as §5.2 | Luke, 2026-11-30 |
| 3 | Telemetry layouts | A hand-set 8-bit layout ID is the first payload byte | Luke, 2026-11-30 |
| 4 | Offline recovery | A kernel-standard position packet the ground always decodes and shows | Luke, 2026-11-30 |
| 5 | IoT Hub tier | Stay on F1. The HAB sends less often (§7), and the firmware guards the quota (§8). Flight is at most 1 hour | Luke, 2026-11-30 |
| 6 | Radio settings | 915.0 MHz, 500 kHz, SF9, 4/5, preamble 8, sync word 0x12, explicit header, PHY CRC on | Luke, 2026-11-19 (krnl lora-radio-design §13) |
| 7 | Accelerometer and magnetometer in the JSON | Left out: a realistic telemetry record with them is about 490 bytes, too close to the 512-byte meter. They stay in `raw` for phase 2 | This design |

Not in phase 1: commands and the `relayToHab` direct method, transmitting at all, Azure-side
decoding, device-twin settings.

## 4. Radio settings

Change `startRadio()`:

```cpp
constexpr float   LORA_BANDWIDTH_KHZ = 500.0;   /* was 125.0; SWR05.16 fixes the HAB at 500 kHz */
constexpr uint8_t LORA_CODING_RATE   = 5;       /* was 7 */
/* unchanged: 915.0 MHz, SF9, sync word 0x12, preamble 8, CRC on (setCRC(2)), explicit header */
```

RadioLib turns the one-byte 0x12 into the SX1262's two-byte sync word; the bench check in §12
confirms the HAB's SX1276 hears it (krnl lora-radio-design §9 expects 0x1424).

## 5. Packet ICD, protocol version 1 (copied from krnl)

All multi-byte fields little-endian. Signed integers two's complement. Floats IEEE-754 binary32.

### 5.1 Frame

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | Protocol version | `1` |
| 1 | 1 | Packet type | §5.2 |
| 2 | 1 | Vehicle ID | HAB_example uses 1. Do not filter on it |
| 3 | 2 | Session ID | Goes up by one each HAB boot |
| 5 | 4 | Sequence number | From 0 each session, one counter across all types |
| 9 | 4 | Mission tick when built | 20 ms ticks since the HAB booted |
| 13 | 1 | Payload length *N* | |
| 14 | *N* | Payload | |
| 14 + *N* | 2 | CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no final XOR) | Over bytes 0 to 13 + *N*. Check value: `"123456789"` → 0x29B1 |

### 5.2 Packet types

0 reserved · **1 telemetry** · 2 experiment data · 3 event · **4 position** · 5 command (uplink) ·
6 command acknowledgment · 7 command rejection · 8–254 unassigned · 255 reserved. Phase 1 flies 1
and 4 only.

### 5.3 Telemetry layout 1 (type 1, payload 53 bytes, frame 69 bytes)

| Payload offset | Type | Field | Unit / scale |
|---|---|---|---|
| 0 | u8 | Layout ID | `1` |
| 1 | f32 | Pressure | Pa |
| 5 | i16 | Temperature | °C × 100 |
| 7 | f32 × 3 | Acceleration x, y, z | m/s² |
| 19 | f32 × 3 | Magnetic field x, y, z | T |
| 31 | i32 | Latitude | deg × 1e7 |
| 35 | i32 | Longitude | deg × 1e7 |
| 39 | f32 | Altitude above MSL | m |
| 43 | f32 | Vertical velocity, positive descending | m/s |
| 47 | u8 | Satellites | count |
| 48 | u8 | Fix type | 0 none, 1 DR, 2 2D, 3 3D, 4 GNSS + DR, 5 time only |
| 49 | u32 | GPS UTC | s since 1970-01-01, 0 if unknown |

A stale reading arrives as 0 (integers) or as 0 or NaN (floats). Latitude and longitude are only
real when the fix type is 3 or 4 **and** the altitude is a finite number.

### 5.4 Position (type 4, payload 23 bytes, frame 39 bytes)

| Payload offset | Type | Field | Unit / scale |
|---|---|---|---|
| 0 | u8 | Flags | bit 0 `CURRENT`, bit 1 `LAST_KNOWN`, bit 2 `TIME_VALID` |
| 1 | i32 | Latitude | deg × 1e7 |
| 5 | i32 | Longitude | deg × 1e7 |
| 9 | i32 | Altitude above MSL | mm |
| 13 | i16 | Vertical velocity, positive descending | cm/s |
| 15 | u8 | Fix type | as layout 1 |
| 16 | u8 | Satellites | count |
| 17 | u32 | UTC of the reported position | s since 1970-01-01 |
| 21 | u16 | Age of the reported position | s; 65535 = unknown or older |

`CURRENT`: a fix now. `LAST_KNOWN`: no fix now; the position is the last fix this boot, `age` seconds
old. Neither: no fix since the HAB booted, and the position fields are 0 and meaningless.

### 5.5 Golden frames

Computed in Python independently of both codebases. Commit them as `test/golden/frames_v1.json`
(the krnl repo commits the same vectors). All use vehicle 1, session 3. UTC 1796061600 is
2026-11-30T18:00:00Z.

| Name | Length | Hex |
|---|---|---|
| `telemetry_fix` | 69 | `01010103002900000070170000350100e6aa472efb8fc2f53dcdcc4cbdc3f51c412829b037b5fe96b69c534938d8ac541807905cc600509a440000a8c00903a0b90d6b7e3c` |
| `telemetry_no_fix` | 69 | `01010103000000000032000000350180e6c54766080000000000000000cdcc1c41acc5a73700000000acc5273800000000000000000000c07f0000c07f0000000000003f8c` |
| `position_current` | 39 | `01040103002a0000007a1700001705d8ac541807905cc644d61200f3fd0309a0b90d6b0000793d` |
| `position_last_known` | 39 | `010401030078000000b4aa00001706d8ac541807905cc644d6120000000000a0b90d6bf202c6a1` |
| `position_none` | 39 | `0104010300010000003c00000017000000000000000000000000000000000000000000ffff59aa` |
| `unknown_layout` | 21 | `01010103002b000000841700000502deadbeef66f6` |
| `telemetry_bad_crc` | 69 | `01010103002900000070170000350100e6aa472efa8fc2f53dcdcc4cbdc3f51c412829b037b5fe96b69c534938d8ac541807905cc600509a440000a8c00903a0b90d6b7e3c` |

Their expected JSON is in §6.3.

## 6. Receive path

### 6.1 Classification

In `receivePacket()`, after RadioLib has already dropped frames with a bad PHY CRC:

1. **Reject** (count in `rejected`, log `LORA_PACKET_REJECTED` as today, forward nothing) if the frame
   is shorter than 16 bytes, its CRC-16 does not match, or its payload length byte is not
   frame length − 16.
2. **Unknown version:** byte 0 is not 1 → record kind `unknown`, with only `version`, `len` and `raw`
   (the other header fields may mean something else in another version).
3. **Telemetry:** type 1, payload length 53, layout byte 1 → record kind `telemetry`.
4. **Position:** type 4, payload length 23 → record kind `position`.
5. **Anything else** → record kind `unknown`, with the header fields, `len` and `raw`.

Every forwarded record also gets `source: "hab"`, `rssi` (dBm) and `snr` (dB) from the radio, as today.

### 6.2 JSON records

Keys appear in this order. A value that is not available is **left out**, never sent as `null`, 0, or
NaN. Numbers are formatted with the decimals shown (`snprintf("%.Nf")`, then `serialized()` in
ArduinoJson) so the size stays predictable.

**Telemetry** (`"pkt":"telemetry"`):

| Key | From | Format | Left out when |
|---|---|---|---|
| `pkt` | | `"telemetry"` | |
| `vehicle_id`, `session_id`, `seq`, `tick` | Header | integer | |
| `layout` | Payload byte 0 | integer | |
| `pressure_hpa` | Pa ÷ 100 | 2 decimals | NaN |
| `temp_c` | ÷ 100 | 2 decimals | |
| `lat`, `lon` | ÷ 1e7 | 7 decimals | Not a valid fix (§5.3) |
| `alt_m` | | 1 decimal | NaN |
| `vel_down_mps` | | 2 decimals | NaN |
| `sats`, `fix_type` | | integer | |
| `ts` | GPS UTC | `YYYY-MM-DDThh:mm:ssZ` | 0 |
| `source`, `rssi`, `snr` | | `"hab"`, 1 decimal, 2 decimals | |
| `raw` | Whole frame | base64 (92 characters) | |

Acceleration and magnetic field are not in the JSON (decision 7); print them on serial for the bench.

**Position** (`"pkt":"position"`):

| Key | From | Format | Present when |
|---|---|---|---|
| `pkt` | | `"position"` | always |
| `vehicle_id`, `session_id`, `seq`, `tick` | Header | integer | always |
| `pos` | Flags | `"current"`, `"last_known"`, or `"none"` | always |
| `lat`, `lon`, `alt_m` | ÷ 1e7, ÷ 1e7, mm ÷ 1000 | 7, 7, 3 decimals | `current` |
| `last_lat`, `last_lon`, `last_alt_m` | same | same | `last_known` |
| `vel_down_mps` | cm/s ÷ 100 | 2 decimals | `current` |
| `fix_type`, `sats` | | integer | always |
| `ts` | UTC | ISO 8601 | `current` and `TIME_VALID` |
| `last_ts` | UTC | ISO 8601 | `last_known` and `TIME_VALID` |
| `age_s` | | integer | `current` or `last_known`, and not 65535 |
| `source`, `rssi`, `snr`, `raw` | | as telemetry | always |

A last-known position uses `last_*` keys on purpose: `ingest_telemetry` maps `lat`, `lon`, `alt_m`
and `ts` to columns that `predict_landing` and the web app read as the current position.

**Unknown** (`"pkt":"unknown"`): `version`, then (version 1 only) `type`, `vehicle_id`,
`session_id`, `seq`, `tick`, then `len` (frame bytes), `source`, `rssi`, `snr`, `raw`.

Sizes, worst case: telemetry about 420 bytes (about 390 typical), position about 375, unknown up to 514 (a 255-byte
frame). Raise `TELEMETRY_BUFFER_BYTES` from 512 to 640 so the largest unknown record fits;
`MQTT_BUFFER_BYTES` (768) already covers it plus the topic.

### 6.3 Expected records for the golden frames

With `rssi` −98.5 and `snr` 7.25 as test inputs. `raw` is the frame's base64, left out here.

| Frame | Expected (without `source`, `rssi`, `snr`, `raw`) |
|---|---|
| `telemetry_fix` | `{"pkt":"telemetry","vehicle_id":1,"session_id":3,"seq":41,"tick":6000,"layout":1,"pressure_hpa":875.00,"temp_c":-12.34,"lat":40.8202456,"lon":-96.7012345,"alt_m":1234.5,"vel_down_mps":-5.25,"sats":9,"fix_type":3,"ts":"2026-11-30T18:00:00Z"}` |
| `telemetry_no_fix` | `{"pkt":"telemetry","vehicle_id":1,"session_id":3,"seq":0,"tick":50,"layout":1,"pressure_hpa":1013.25,"temp_c":21.50,"sats":0,"fix_type":0}` |
| `position_current` | `{"pkt":"position","vehicle_id":1,"session_id":3,"seq":42,"tick":6010,"pos":"current","lat":40.8202456,"lon":-96.7012345,"alt_m":1234.500,"vel_down_mps":-5.25,"fix_type":3,"sats":9,"ts":"2026-11-30T18:00:00Z","age_s":0}` |
| `position_last_known` | `{"pkt":"position","vehicle_id":1,"session_id":3,"seq":120,"tick":43700,"pos":"last_known","last_lat":40.8202456,"last_lon":-96.7012345,"last_alt_m":1234.500,"fix_type":0,"sats":0,"last_ts":"2026-11-30T18:00:00Z","age_s":754}` |
| `position_none` | `{"pkt":"position","vehicle_id":1,"session_id":3,"seq":1,"tick":60,"pos":"none","fix_type":0,"sats":0}` |
| `unknown_layout` | `{"pkt":"unknown","version":1,"type":1,"vehicle_id":1,"session_id":3,"seq":43,"tick":6020,"len":21}` |
| `telemetry_bad_crc` | Rejected; no record |

`telemetry_fix`'s `raw` is `AQEBAwApAAAAcBcAADUBAOaqRy77j8L1Pc3MTL3D9RxBKCmwN7X+lracU0k42KxUGAeQXMYAUJpEAACowAkDoLkNa348`.
Tests compare parsed values (numbers within half the last printed decimal), not strings.

### 6.4 Link statistics

Keep, per HAB session: the last `seq` and a lost count (when a frame's `seq` is more than one past
the last, add the gap; a lower `seq` in the same session is ignored; a new session ID resets both).
Count frames by kind: telemetry, position, unknown, rejected. Keep the last position record and the
`millis()` it arrived for §9.

## 7. HAB downlink rate

Set by the HAB (krnl doc §5): telemetry every 2 s, position every 10 s. Budget for a flight day with
up to 3 hours of downlink (pad, flight of at most 1 hour, recovery):

| Source | Messages |
|---|---|
| Telemetry, 0.5 per second | 5,400 |
| Position, 0.1 per second | 1,080 |
| Ground diagnostics (rate-limited to one per code per 30 s) | about 300 |
| **Total** | **about 6,800 of 8,000** |

F1 allows 8,000 messages per UTC day and meters each message in 0.5 KB blocks
([pricing](https://azure.microsoft.com/en-us/pricing/details/iot-hub/),
[quotas](https://learn.microsoft.com/azure/iot-hub/iot-hub-devguide-quotas-throttling)). The day
resets at 00:00 UTC, which is 18:00 CST. Bench tests on flight day spend the same quota.

## 8. Daily quota guard

If the hub's quota runs out mid-recovery, position reports stop reaching Azure. The firmware counts
what it spends and protects position reports.

- **Count:** after each successful publish, add `ceil(body bytes / 512)` to today's count. Today is
  `floor(UTC seconds / 86400)`; publishing already requires NTP time, so it is always known.
- **Persist:** store `{day, count}` with ESP32 `Preferences` (namespace `quota`) every 20 blocks and
  on every state change, so a reboot does not reset the count. On boot, load it if `day` is today.
- **States:**

| Count today | State | Forwards | OLED |
|---|---|---|---|
| < 7,000 | Normal | Everything | `IoT 6123/8000` |
| 7,000 to 7,799 | Position only | Position records and diagnostics; telemetry and unknown records are dropped from the queue and counted as `held_back` | `IoT POS ONLY` |
| ≥ 7,800 | Stopped | Nothing; queues drain into `held_back` | `IoT QUOTA` |

- Thresholds are constants at the top of `ground_station.cpp` (`QUOTA_DAILY_LIMIT 8000`,
  `QUOTA_POSITION_ONLY 7000`, `QUOTA_STOP 7800`).
- Entering each state sends one diagnostic (`QUOTA_POSITION_ONLY`, `QUOTA_STOPPED`) while publishing
  is still allowed, and prints to serial. Records held back still print on serial; the HAB has every
  frame on its SD card.
- The count is this device's own estimate. Azure's count is the real one; if the hub refuses
  messages earlier, the existing `AZURE_MQTT_IO_FAILED` path handles it.

## 9. OLED

Two pages, switching every 3 s.

- **Link:** LoRa state, Azure state, `RX <n> Bad <n> Unk <n>`, `Seq <last> Lost <n>`, RSSI/SNR of the
  last frame, and the quota line from §8.
- **Position:** from the last position record. `current`: latitude and longitude to 5 decimals,
  altitude in m, fix type and satellites. `last_known`: the same, marked `LAST`, with its age.
  `none`: `NO GPS FIX`. Always: seconds since a position frame was heard. Before the first one:
  `no position yet`.

`showGroundStatus()` grows a struct argument rather than more positional parameters.

## 10. Code structure

- **`.gitignore`:** delete the `lib/` line (and `lib64/`). They come from the Python template and
  would keep `lib/hab_frame/` out of Git. Check `git status` shows the new library before committing.
- **`lib/hab_frame/hab_frame.{h,cpp}`:** everything in §5–§6 that needs no hardware: `crc16()`,
  base64 encoding, frame classification, layout 1 and position decoding into structs, and
  `bool build_record(const uint8_t* frame, size_t len, float rssi, float snr, JsonDocument& out)`.
  Depends on ArduinoJson only, no `Arduino.h`, so it builds on the host. Little-endian reads with
  shifts, never by casting the buffer to a struct. UTC to ISO 8601 with `gmtime_r`.
- **`src/ground_station.cpp`:** `receivePacket()` calls `build_record()`, updates §6.4 statistics,
  and enqueues. Delete `decodePacket()` and `PacketReader`. Quota guard (§8) around
  `publishQueuedRecord()`. Radio settings (§4).
- **`src/ground_display.cpp`:** the two pages (§9).
- **`platformio.ini`:** a host test environment:

```ini
[env:native]
platform = native
test_framework = unity
build_src_filter = -<*>
lib_deps = bblanchon/ArduinoJson@^7.4.2
```

- **CI:** a workflow `.github/workflows/firmware-tests.yaml` running `pio test -e native` and
  `pio run -e heltec_wifi_lora_32_v4` on push and pull request. (On Windows, `native` needs a host
  GCC; CI on Ubuntu does not.)

## 11. Azure

Nothing is required: `ingest_telemetry` stores every record and maps the columns it knows.
Optional, in its own PR: add `seq`, `session_id`, `vel_down_mps` and `age_s` to `NUMERIC_FIELDS`, and
a `PacketKind` column from `pkt`. Do not map `last_*` keys to the current-position columns.

## 12. Tests

**Native (`test/test_hab_frame/`):** each golden frame gives the §6.3 record; `raw` is the frame's
base64; every single-byte flip of `telemetry_fix` is rejected; lengths 0, 15, and 256 are rejected;
a payload length byte that disagrees is rejected; version 2 gives a version-only unknown record;
type 4 with a 22-byte payload gives a full-header unknown record; a NaN pressure is left out; the
§6.4 lost count over sequences 0, 1, 4 (lost 2), a new session (reset), and a repeat (ignored); the
quota state machine at 6,999, 7,000, 7,799, 7,800 and across a day change.

**Bench**, replacing the JSON rows of `GROUND_STATION.md`:

| Check | Procedure | Pass |
|---|---|---|
| OLED and offline | Power up with no Azure credentials, HAB sending | Both pages update; Azure shows `offline mode` |
| Sync word | HAB at 0x12; Heltec at 0x12 | Frames received; if not, record it and try RadioLib's two-byte 0x1424 |
| Decode | HAB_example running, 50 telemetry and 10 position frames | Serial records match the HAB's SD frames (krnl `decode_log.py --frames`) for every `seq` |
| Corruption | A krnl ground-test frame with a bad CRC-16 (or a second sender with a bad frame) | `Bad` +1; no Azure row |
| Azure | 50 frames online | 50 rows in `Telemetry`; each `RawPayload` holds the frame's `raw` |
| Queue | Wi-Fi off for 3 telemetry frames, then on | All 3 arrive |
| Quota | Temporarily set the thresholds to 20 and 30 | States change at 20 and 30; position still arrives between them; restore the constants |
| Recovery view | HAB indoors after a fix outdoors | Position page shows `LAST` with a growing age |
| Range | Kiewit Hall floor 5 to outside Knoll or Avery Hall | Sent, received, lost, RSSI, SNR recorded |

## 13. Implementation order (one branch and PR each)

1. `.gitignore` fix, `lib/hab_frame` with its native tests against the golden frames, `[env:native]`,
   the CI workflow. No hardware needed; can start now.
2. Radio settings and `receivePacket()` integration, buffer size, §6.4 statistics, serial output.
3. Quota guard.
4. OLED pages.
5. `GROUND_STATION.md`: the interface table (HAB → Heltec settings, HAB payload: binary frames per
   this doc), the bench packet (the `telemetry_fix` hex instead of the JSON example), and the
   verification table from §12.
6. Optional Azure columns (§11).
7. Bench tests with the HAB once krnl's downlink (its step 4) is on the bench.

## 14. Out of scope

Transmitting, commands, and the `relayToHab` direct method; phase 2 raw forwarding and Azure-side
decoding; device-twin configuration; multiple ground stations; any change to the Azure
infrastructure.
