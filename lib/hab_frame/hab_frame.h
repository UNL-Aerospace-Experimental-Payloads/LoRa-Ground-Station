#pragma once

#include <ArduinoJson.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace hab {

constexpr uint8_t PROTOCOL_VERSION_1 = 1;
constexpr size_t FRAME_HEADER_BYTES = 14;
constexpr size_t FRAME_CRC_BYTES = 2;
constexpr size_t FRAME_MIN_BYTES = FRAME_HEADER_BYTES + FRAME_CRC_BYTES;
constexpr size_t FRAME_MAX_BYTES = 255;

constexpr uint8_t PKT_TYPE_TELEMETRY = 1;
constexpr uint8_t PKT_TYPE_POSITION = 4;

constexpr uint8_t TELEMETRY_LAYOUT_1 = 1;
constexpr size_t TELEMETRY_LAYOUT_1_PAYLOAD_BYTES = 53;
constexpr size_t POSITION_PAYLOAD_BYTES = 23;

constexpr uint8_t POS_FLAG_CURRENT = 0x01;
constexpr uint8_t POS_FLAG_LAST_KNOWN = 0x02;
constexpr uint8_t POS_FLAG_TIME_VALID = 0x04;
constexpr uint16_t POS_AGE_UNKNOWN = 65535;

constexpr size_t TELEMETRY_RECORD_BUFFER_BYTES = 640;

constexpr uint32_t DEFAULT_QUOTA_DAILY_LIMIT = 8000;
constexpr uint32_t DEFAULT_QUOTA_POSITION_ONLY = 7000;
constexpr uint32_t DEFAULT_QUOTA_STOP = 7800;

enum class FrameKind : uint8_t {
    Rejected,
    Unknown,
    Telemetry,
    Position,
};

enum class PositionState : uint8_t {
    None,
    Current,
    LastKnown,
};

struct FrameHeader {
    uint8_t version = 0;
    uint8_t type = 0;
    uint8_t vehicle_id = 0;
    uint16_t session_id = 0;
    uint32_t seq = 0;
    uint32_t tick = 0;
    uint8_t payload_len = 0;
};

struct TelemetryLayout1 {
    uint8_t layout = 0;
    float pressure_pa = 0.0f;
    int16_t temp_c_x100 = 0;
    float accel_mps2[3] = {};
    float mag_t[3] = {};
    int32_t lat_e7 = 0;
    int32_t lon_e7 = 0;
    float alt_m = 0.0f;
    float vel_down_mps = 0.0f;
    uint8_t sats = 0;
    uint8_t fix_type = 0;
    uint32_t gps_utc = 0;

    bool has_valid_fix() const;
};

struct PositionPayload {
    uint8_t flags = 0;
    int32_t lat_e7 = 0;
    int32_t lon_e7 = 0;
    int32_t alt_mm = 0;
    int16_t vel_down_cms = 0;
    uint8_t fix_type = 0;
    uint8_t sats = 0;
    uint32_t utc_s = 0;
    uint16_t age_s = 0;

    PositionState state() const;
    bool time_valid() const;
};

struct DecodedFrame {
    FrameKind kind = FrameKind::Rejected;
    FrameHeader header{};
    TelemetryLayout1 telemetry{};
    PositionPayload position{};
    size_t frame_len = 0;
};

/** Computes CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection/XOR). */
uint16_t crc16(const uint8_t* data, size_t len);

/** Returns the exact base64 character count (excluding null terminator) for len bytes. */
size_t base64_encoded_length(size_t len);

/** Encodes len bytes into out (null-terminated). Returns chars written, or 0 on insufficient cap. */
size_t base64_encode(const uint8_t* data, size_t len, char* out, size_t out_cap);

/** Encodes len bytes as a base64 std::string. */
std::string base64_encode(const uint8_t* data, size_t len);

/** Formats UTC epoch seconds as YYYY-MM-DDThh:mm:ssZ. Returns false if utc_s == 0 or conversion fails. */
bool format_utc_iso8601(uint32_t utc_s, char* out, size_t out_cap);

/** Validates frame length, CRC-16, and payload length, then classifies the frame. */
FrameKind classify_frame(const uint8_t* frame, size_t len);

/** Validates and decodes a binary HAB frame into a DecodedFrame struct. */
bool decode_frame(const uint8_t* frame, size_t len, DecodedFrame& out);

/** Serializes the decoded fields and radio metadata without the original frame bytes. */
bool build_compact_record(const DecodedFrame& decoded, float rssi, float snr, JsonDocument& out);

/** Validates, decodes, and serializes a HAB frame with its original bytes. */
bool build_record(const uint8_t* frame, size_t len, float rssi, float snr, JsonDocument& out);

/** Overload that also populates decoded_out with the parsed frame metadata and structs. */
bool build_record(const uint8_t* frame, size_t len, float rssi, float snr, JsonDocument& out,
                  DecodedFrame& decoded_out);

/** Tracks per-session sequence gaps and per-kind frame counts (§6.4). */
struct LinkStats {
    bool has_session = false;
    uint16_t last_session_id = 0;
    uint32_t last_seq = 0;
    uint32_t lost = 0;
    uint32_t telemetry = 0;
    uint32_t position = 0;
    uint32_t unknown = 0;
    uint32_t rejected = 0;

    uint32_t received() const { return telemetry + position + unknown; }
    void record(const DecodedFrame& frame);
};

enum class QuotaState : uint8_t {
    Normal,
    PositionOnly,
    Stopped,
};

struct QuotaTransition {
    bool day_reset = false;
    bool state_changed = false;
    QuotaState previous_state = QuotaState::Normal;
    QuotaState current_state = QuotaState::Normal;
};

/** Tracks IoT Hub F1 daily 512-byte message blocks and enforces quota thresholds (§8). */
struct QuotaGuard {
    uint32_t daily_limit = DEFAULT_QUOTA_DAILY_LIMIT;
    uint32_t position_only_threshold = DEFAULT_QUOTA_POSITION_ONLY;
    uint32_t stop_threshold = DEFAULT_QUOTA_STOP;
    uint32_t day = 0;
    uint32_t count = 0;
    bool initialized = false;

    static uint32_t day_from_utc(uint32_t utc_seconds);
    static uint32_t blocks_for_bytes(size_t body_bytes);

    QuotaState state_for_count(uint32_t block_count) const;
    QuotaState state() const;

    void load(uint32_t saved_day, uint32_t saved_count, uint32_t current_utc);
    bool sync_day(uint32_t current_utc);
    bool allows(FrameKind kind, bool is_diagnostic) const;
    QuotaTransition record_published(size_t body_bytes, uint32_t current_utc);
};

}  // namespace hab
