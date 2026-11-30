#include "hab_frame.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hab {
namespace {

uint16_t read_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

int16_t read_i16_le(const uint8_t* p) {
    return static_cast<int16_t>(read_u16_le(p));
}

int32_t read_i32_le(const uint8_t* p) {
    return static_cast<int32_t>(read_u32_le(p));
}

float read_f32_le(const uint8_t* p) {
    const uint32_t bits = read_u32_le(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void set_fixed(JsonDocument& doc, const char* key, double value, int decimals) {
    if (!std::isfinite(value)) {
        return;
    }
    if (value == 0.0) {
        value = 0.0;  // Avoid "-0.00" from negative-zero IEEE-754 floats.
    }
    char buf[32];
    const int n = std::snprintf(buf, sizeof(buf), "%.*f", decimals, value);
    if (n > 0 && static_cast<size_t>(n) < sizeof(buf)) {
        doc[key] = ArduinoJson::serialized(buf, static_cast<size_t>(n));
    }
}

void append_radio_and_raw(JsonDocument& out, float rssi, float snr, const uint8_t* frame, size_t len) {
    out["source"] = "hab";
    set_fixed(out, "rssi", static_cast<double>(rssi), 1);
    set_fixed(out, "snr", static_cast<double>(snr), 2);
    out["raw"] = base64_encode(frame, len);
}

void decode_telemetry_layout1(const uint8_t* payload, TelemetryLayout1& out) {
    out.layout = payload[0];
    out.pressure_pa = read_f32_le(payload + 1);
    out.temp_c_x100 = read_i16_le(payload + 5);
    for (size_t i = 0; i < 3; ++i) {
        out.accel_mps2[i] = read_f32_le(payload + 7 + i * 4);
        out.mag_t[i] = read_f32_le(payload + 19 + i * 4);
    }
    out.lat_e7 = read_i32_le(payload + 31);
    out.lon_e7 = read_i32_le(payload + 35);
    out.alt_m = read_f32_le(payload + 39);
    out.vel_down_mps = read_f32_le(payload + 43);
    out.sats = payload[47];
    out.fix_type = payload[48];
    out.gps_utc = read_u32_le(payload + 49);
}

void decode_position_payload(const uint8_t* payload, PositionPayload& out) {
    out.flags = payload[0];
    out.lat_e7 = read_i32_le(payload + 1);
    out.lon_e7 = read_i32_le(payload + 5);
    out.alt_mm = read_i32_le(payload + 9);
    out.vel_down_cms = read_i16_le(payload + 13);
    out.fix_type = payload[15];
    out.sats = payload[16];
    out.utc_s = read_u32_le(payload + 17);
    out.age_s = read_u16_le(payload + 21);
}

void build_telemetry_record(const DecodedFrame& decoded, float rssi, float snr, const uint8_t* frame,
                            size_t len, JsonDocument& out) {
    const FrameHeader& hdr = decoded.header;
    const TelemetryLayout1& t = decoded.telemetry;

    out["pkt"] = "telemetry";
    out["vehicle_id"] = hdr.vehicle_id;
    out["session_id"] = hdr.session_id;
    out["seq"] = hdr.seq;
    out["tick"] = hdr.tick;
    out["layout"] = t.layout;

    if (std::isfinite(t.pressure_pa)) {
        set_fixed(out, "pressure_hpa", static_cast<double>(t.pressure_pa) / 100.0, 2);
    }
    set_fixed(out, "temp_c", static_cast<double>(t.temp_c_x100) / 100.0, 2);
    if (t.has_valid_fix()) {
        set_fixed(out, "lat", static_cast<double>(t.lat_e7) / 1e7, 7);
        set_fixed(out, "lon", static_cast<double>(t.lon_e7) / 1e7, 7);
    }
    if (std::isfinite(t.alt_m)) {
        set_fixed(out, "alt_m", static_cast<double>(t.alt_m), 1);
    }
    if (std::isfinite(t.vel_down_mps)) {
        set_fixed(out, "vel_down_mps", static_cast<double>(t.vel_down_mps), 2);
    }
    out["sats"] = t.sats;
    out["fix_type"] = t.fix_type;

    char ts[21];
    if (format_utc_iso8601(t.gps_utc, ts, sizeof(ts))) {
        out["ts"] = ts;
    }

    append_radio_and_raw(out, rssi, snr, frame, len);
}

void build_position_record(const DecodedFrame& decoded, float rssi, float snr, const uint8_t* frame,
                           size_t len, JsonDocument& out) {
    const FrameHeader& hdr = decoded.header;
    const PositionPayload& p = decoded.position;
    const PositionState pos_state = p.state();

    out["pkt"] = "position";
    out["vehicle_id"] = hdr.vehicle_id;
    out["session_id"] = hdr.session_id;
    out["seq"] = hdr.seq;
    out["tick"] = hdr.tick;

    switch (pos_state) {
        case PositionState::Current:
            out["pos"] = "current";
            set_fixed(out, "lat", static_cast<double>(p.lat_e7) / 1e7, 7);
            set_fixed(out, "lon", static_cast<double>(p.lon_e7) / 1e7, 7);
            set_fixed(out, "alt_m", static_cast<double>(p.alt_mm) / 1000.0, 3);
            set_fixed(out, "vel_down_mps", static_cast<double>(p.vel_down_cms) / 100.0, 2);
            break;
        case PositionState::LastKnown:
            out["pos"] = "last_known";
            set_fixed(out, "last_lat", static_cast<double>(p.lat_e7) / 1e7, 7);
            set_fixed(out, "last_lon", static_cast<double>(p.lon_e7) / 1e7, 7);
            set_fixed(out, "last_alt_m", static_cast<double>(p.alt_mm) / 1000.0, 3);
            break;
        case PositionState::None:
            out["pos"] = "none";
            break;
    }

    out["fix_type"] = p.fix_type;
    out["sats"] = p.sats;

    if (p.time_valid() && pos_state != PositionState::None) {
        char ts[21];
        if (format_utc_iso8601(p.utc_s, ts, sizeof(ts))) {
            out[pos_state == PositionState::Current ? "ts" : "last_ts"] = ts;
        }
    }
    if (pos_state != PositionState::None && p.age_s != POS_AGE_UNKNOWN) {
        out["age_s"] = p.age_s;
    }

    append_radio_and_raw(out, rssi, snr, frame, len);
}

void build_unknown_record(const DecodedFrame& decoded, float rssi, float snr, const uint8_t* frame,
                          size_t len, JsonDocument& out) {
    const FrameHeader& hdr = decoded.header;

    out["pkt"] = "unknown";
    out["version"] = hdr.version;
    if (hdr.version == PROTOCOL_VERSION_1) {
        out["type"] = hdr.type;
        out["vehicle_id"] = hdr.vehicle_id;
        out["session_id"] = hdr.session_id;
        out["seq"] = hdr.seq;
        out["tick"] = hdr.tick;
    }
    out["len"] = static_cast<uint32_t>(len);

    append_radio_and_raw(out, rssi, snr, frame, len);
}

}  // namespace

bool TelemetryLayout1::has_valid_fix() const {
    return (fix_type == 3 || fix_type == 4) && std::isfinite(alt_m);
}

PositionState PositionPayload::state() const {
    if ((flags & POS_FLAG_CURRENT) != 0) {
        return PositionState::Current;
    }
    if ((flags & POS_FLAG_LAST_KNOWN) != 0) {
        return PositionState::LastKnown;
    }
    return PositionState::None;
}

bool PositionPayload::time_valid() const {
    return (flags & POS_FLAG_TIME_VALID) != 0;
}

uint16_t crc16(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFF;
    if (!data) {
        return crc;
    }
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000U) != 0) {
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021U);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

size_t base64_encoded_length(size_t len) {
    return ((len + 2) / 3) * 4;
}

size_t base64_encode(const uint8_t* data, size_t len, char* out, size_t out_cap) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t needed = base64_encoded_length(len);
    if (!out || out_cap < needed + 1 || (len > 0 && !data)) {
        return 0;
    }

    size_t out_pos = 0;
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const bool has_b1 = (i + 1) < len;
        const bool has_b2 = (i + 2) < len;
        const uint32_t b1 = has_b1 ? data[i + 1] : 0;
        const uint32_t b2 = has_b2 ? data[i + 2] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

        out[out_pos++] = kAlphabet[(triple >> 18) & 0x3F];
        out[out_pos++] = kAlphabet[(triple >> 12) & 0x3F];
        out[out_pos++] = has_b1 ? kAlphabet[(triple >> 6) & 0x3F] : '=';
        out[out_pos++] = has_b2 ? kAlphabet[triple & 0x3F] : '=';
    }
    out[out_pos] = '\0';
    return out_pos;
}

std::string base64_encode(const uint8_t* data, size_t len) {
    const size_t encoded_len = base64_encoded_length(len);
    std::string out(encoded_len, '\0');
    if (encoded_len > 0) {
        base64_encode(data, len, &out[0], encoded_len + 1);
    }
    return out;
}

bool format_utc_iso8601(uint32_t utc_s, char* out, size_t out_cap) {
    if (utc_s == 0 || !out || out_cap < 21) {
        return false;
    }
    const time_t epoch = static_cast<time_t>(utc_s);
    struct tm utc {};
#if defined(_WIN32)
    if (gmtime_s(&utc, &epoch) != 0) {
        return false;
    }
#else
    if (gmtime_r(&epoch, &utc) == nullptr) {
        return false;
    }
#endif
    const size_t written = std::strftime(out, out_cap, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return written == 20;
}

FrameKind classify_frame(const uint8_t* frame, size_t len) {
    if (!frame || len < FRAME_MIN_BYTES || len > FRAME_MAX_BYTES) {
        return FrameKind::Rejected;
    }

    const uint8_t payload_len = frame[13];
    if (static_cast<size_t>(payload_len) != len - FRAME_MIN_BYTES) {
        return FrameKind::Rejected;
    }

    const uint16_t actual_crc = crc16(frame, len - FRAME_CRC_BYTES);
    const uint16_t expected_crc = read_u16_le(frame + len - FRAME_CRC_BYTES);
    if (actual_crc != expected_crc) {
        return FrameKind::Rejected;
    }

    const uint8_t version = frame[0];
    if (version != PROTOCOL_VERSION_1) {
        return FrameKind::Unknown;
    }

    const uint8_t type = frame[1];
    if (type == PKT_TYPE_TELEMETRY && payload_len == TELEMETRY_LAYOUT_1_PAYLOAD_BYTES &&
        frame[FRAME_HEADER_BYTES] == TELEMETRY_LAYOUT_1) {
        return FrameKind::Telemetry;
    }
    if (type == PKT_TYPE_POSITION && payload_len == POSITION_PAYLOAD_BYTES) {
        return FrameKind::Position;
    }
    return FrameKind::Unknown;
}

bool decode_frame(const uint8_t* frame, size_t len, DecodedFrame& out) {
    out = DecodedFrame{};
    out.kind = classify_frame(frame, len);
    if (out.kind == FrameKind::Rejected) {
        return false;
    }

    out.frame_len = len;
    out.header.version = frame[0];
    out.header.payload_len = frame[13];

    if (out.header.version == PROTOCOL_VERSION_1) {
        out.header.type = frame[1];
        out.header.vehicle_id = frame[2];
        out.header.session_id = read_u16_le(frame + 3);
        out.header.seq = read_u32_le(frame + 5);
        out.header.tick = read_u32_le(frame + 9);
    }

    const uint8_t* payload = frame + FRAME_HEADER_BYTES;
    if (out.kind == FrameKind::Telemetry) {
        decode_telemetry_layout1(payload, out.telemetry);
    } else if (out.kind == FrameKind::Position) {
        decode_position_payload(payload, out.position);
    }

    return true;
}

bool build_record(const uint8_t* frame, size_t len, float rssi, float snr, JsonDocument& out,
                  DecodedFrame& decoded_out) {
    out.clear();
    if (!decode_frame(frame, len, decoded_out)) {
        return false;
    }

    switch (decoded_out.kind) {
        case FrameKind::Telemetry:
            build_telemetry_record(decoded_out, rssi, snr, frame, len, out);
            return !out.overflowed();
        case FrameKind::Position:
            build_position_record(decoded_out, rssi, snr, frame, len, out);
            return !out.overflowed();
        case FrameKind::Unknown:
            build_unknown_record(decoded_out, rssi, snr, frame, len, out);
            return !out.overflowed();
        case FrameKind::Rejected:
            return false;
    }
    return false;
}

bool build_record(const uint8_t* frame, size_t len, float rssi, float snr, JsonDocument& out) {
    DecodedFrame decoded;
    return build_record(frame, len, rssi, snr, out, decoded);
}

void LinkStats::record(const DecodedFrame& frame) {
    switch (frame.kind) {
        case FrameKind::Rejected:
            ++rejected;
            return;
        case FrameKind::Telemetry:
            ++telemetry;
            break;
        case FrameKind::Position:
            ++position;
            break;
        case FrameKind::Unknown:
            ++unknown;
            break;
    }

    if (frame.header.version != PROTOCOL_VERSION_1) {
        return;
    }

    if (!has_session || frame.header.session_id != last_session_id) {
        has_session = true;
        last_session_id = frame.header.session_id;
        last_seq = frame.header.seq;
        lost = 0;
        return;
    }

    if (frame.header.seq > last_seq) {
        lost += (frame.header.seq - last_seq - 1);
        last_seq = frame.header.seq;
    }
}

uint32_t QuotaGuard::day_from_utc(uint32_t utc_seconds) {
    return utc_seconds / 86400U;
}

uint32_t QuotaGuard::blocks_for_bytes(size_t body_bytes) {
    return body_bytes == 0 ? 0U : static_cast<uint32_t>((body_bytes + 511U) / 512U);
}

QuotaState QuotaGuard::state_for_count(uint32_t block_count) const {
    if (block_count >= stop_threshold) {
        return QuotaState::Stopped;
    }
    if (block_count >= position_only_threshold) {
        return QuotaState::PositionOnly;
    }
    return QuotaState::Normal;
}

QuotaState QuotaGuard::state() const {
    return state_for_count(count);
}

void QuotaGuard::load(uint32_t saved_day, uint32_t saved_count, uint32_t current_utc) {
    const uint32_t today = day_from_utc(current_utc);
    day = today;
    count = (saved_day == today) ? saved_count : 0U;
    initialized = true;
}

bool QuotaGuard::sync_day(uint32_t current_utc) {
    const uint32_t today = day_from_utc(current_utc);
    if (!initialized) {
        day = today;
        count = 0;
        initialized = true;
        return false;
    }
    if (today != day) {
        day = today;
        count = 0;
        return true;
    }
    return false;
}

bool QuotaGuard::allows(FrameKind kind, bool is_diagnostic) const {
    switch (state()) {
        case QuotaState::Normal:
            return true;
        case QuotaState::PositionOnly:
            return is_diagnostic || kind == FrameKind::Position;
        case QuotaState::Stopped:
            return false;
    }
    return false;
}

QuotaTransition QuotaGuard::record_published(size_t body_bytes, uint32_t current_utc) {
    QuotaTransition transition;
    transition.previous_state = state();
    transition.day_reset = sync_day(current_utc);
    if (transition.day_reset) {
        transition.previous_state = QuotaState::Normal;
    }
    count += blocks_for_bytes(body_bytes);
    transition.current_state = state();
    transition.state_changed = (transition.current_state != transition.previous_state);
    return transition;
}

}  // namespace hab
