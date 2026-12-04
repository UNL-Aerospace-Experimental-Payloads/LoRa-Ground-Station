#include <ArduinoJson.h>
#include <unity.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "hab_frame.h"

namespace {

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::vector<uint8_t> hex_to_bytes(const char* hex) {
    std::vector<uint8_t> out;
    const size_t n = std::strlen(hex);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, n % 2, "Hex string length must be even");
    out.reserve(n / 2);
    for (size_t i = 0; i < n; i += 2) {
        const int hi = hex_nibble(hex[i]);
        const int lo = hex_nibble(hex[i + 1]);
        TEST_ASSERT_TRUE_MESSAGE(hi >= 0 && lo >= 0, "Invalid hex digit");
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

void write_u16_le(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}

void write_u32_le(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}

void finalize_crc(std::vector<uint8_t>& frame) {
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(hab::FRAME_MIN_BYTES, frame.size());
    frame[13] = static_cast<uint8_t>(frame.size() - hab::FRAME_MIN_BYTES);
    const uint16_t crc = hab::crc16(frame.data(), frame.size() - hab::FRAME_CRC_BYTES);
    write_u16_le(frame.data() + frame.size() - hab::FRAME_CRC_BYTES, crc);
}

std::string load_golden_file() {
    const char* candidates[] = {
        "test/golden/frames_v1.json",
        "../../test/golden/frames_v1.json",
        "../test/golden/frames_v1.json",
    };
    for (const char* path : candidates) {
        std::ifstream f(path);
        if (f.is_open()) {
            std::ostringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }
    }
    TEST_FAIL_MESSAGE("Could not open test/golden/frames_v1.json");
    return {};
}

double numeric_tolerance_for_key(const char* key) {
    if (std::strcmp(key, "lat") == 0 || std::strcmp(key, "lon") == 0 ||
        std::strcmp(key, "last_lat") == 0 || std::strcmp(key, "last_lon") == 0) {
        return 0.5e-7;
    }
    if (std::strcmp(key, "last_alt_m") == 0) {
        return 0.5e-3;
    }
    if (std::strcmp(key, "alt_m") == 0) {
        // Position uses 3 decimals, telemetry uses 1 decimal; 0.05 covers both safely.
        return 0.05;
    }
    if (std::strcmp(key, "rssi") == 0) {
        return 0.05;
    }
    if (std::strcmp(key, "pressure_hpa") == 0 || std::strcmp(key, "temp_c") == 0 ||
        std::strcmp(key, "vel_down_mps") == 0 || std::strcmp(key, "snr") == 0) {
        return 0.005;
    }
    return 0.0;
}

void assert_json_matches_expected(JsonObjectConst expected, JsonObjectConst actual,
                                  const char* frame_name) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(expected.size(), actual.size(), frame_name);
    auto actual_it = actual.begin();
    for (JsonPairConst kv : expected) {
        const char* key = kv.key().c_str();
        TEST_ASSERT_TRUE_MESSAGE(actual_it != actual.end(), frame_name);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(key, actual_it->key().c_str(), frame_name);
        ++actual_it;
        TEST_ASSERT_TRUE_MESSAGE(!actual[key].isNull(), key);
        if (kv.value().is<const char*>()) {
            TEST_ASSERT_TRUE_MESSAGE(actual[key].is<const char*>(), key);
            TEST_ASSERT_EQUAL_STRING_MESSAGE(kv.value().as<const char*>(),
                                             actual[key].as<const char*>(), key);
        } else if (kv.value().is<double>()) {
            TEST_ASSERT_TRUE_MESSAGE(actual[key].is<double>(), key);
            const double expected_val = kv.value().as<double>();
            const double actual_val = actual[key].as<double>();
            const double tol = numeric_tolerance_for_key(key);
            TEST_ASSERT_TRUE_MESSAGE(std::fabs(expected_val - actual_val) <= tol, key);
            TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(tol, expected_val, actual_val, key);
        } else {
            TEST_FAIL_MESSAGE(key);
        }
    }
}

void test_crc16_check_value() {
    const uint8_t sample[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    TEST_ASSERT_EQUAL_HEX16(0x29B1, hab::crc16(sample, sizeof(sample)));
}

void test_golden_frames() {
    const std::string golden_text = load_golden_file();
    JsonDocument golden_doc;
    const DeserializationError err = deserializeJson(golden_doc, golden_text);
    TEST_ASSERT_FALSE_MESSAGE(err, err.c_str());

    const float rssi = golden_doc["test_radio"]["rssi"].as<float>();
    const float snr = golden_doc["test_radio"]["snr"].as<float>();
    JsonArrayConst frames = golden_doc["frames"].as<JsonArrayConst>();
    TEST_ASSERT_EQUAL_UINT(7, frames.size());

    for (JsonObjectConst entry : frames) {
        const char* name = entry["name"].as<const char*>();
        const size_t expected_len = entry["length"].as<size_t>();
        const std::vector<uint8_t> bytes = hex_to_bytes(entry["hex"].as<const char*>());
        TEST_ASSERT_EQUAL_UINT_MESSAGE(expected_len, bytes.size(), name);

        const bool rejected = entry["rejected"].as<bool>();
        JsonDocument record;
        const bool ok = hab::build_record(bytes.data(), bytes.size(), rssi, snr, record);

        if (rejected) {
            TEST_ASSERT_FALSE_MESSAGE(ok, name);
            continue;
        }

        TEST_ASSERT_TRUE_MESSAGE(ok, name);
        TEST_ASSERT_LESS_THAN_UINT_MESSAGE(hab::TELEMETRY_RECORD_BUFFER_BYTES,
                                           measureJson(record), name);

        std::string json_str;
        serializeJson(record, json_str);

        JsonDocument reparsed;
        TEST_ASSERT_FALSE_MESSAGE(deserializeJson(reparsed, json_str), name);
        assert_json_matches_expected(entry["expected"].as<JsonObjectConst>(),
                                     reparsed.as<JsonObjectConst>(), name);

        const std::string expected_b64 = hab::base64_encode(bytes.data(), bytes.size());
        TEST_ASSERT_EQUAL_STRING_MESSAGE(expected_b64.c_str(),
                                         reparsed["raw"].as<const char*>(), name);
        if (!entry["raw_base64"].isNull()) {
            TEST_ASSERT_EQUAL_STRING_MESSAGE(entry["raw_base64"].as<const char*>(),
                                             reparsed["raw"].as<const char*>(), name);
        }

        hab::DecodedFrame decoded;
        TEST_ASSERT_TRUE_MESSAGE(hab::decode_frame(bytes.data(), bytes.size(), decoded), name);
        TEST_ASSERT_TRUE_MESSAGE(hab::build_compact_record(decoded, rssi, snr, record), name);
        TEST_ASSERT_TRUE_MESSAGE(record["raw"].isNull(), name);
        TEST_ASSERT_LESS_THAN_UINT_MESSAGE(512, measureJson(record), name);

        json_str.clear();
        serializeJson(record, json_str);
        TEST_ASSERT_FALSE_MESSAGE(deserializeJson(reparsed, json_str), name);
        JsonDocument compact_expected;
        compact_expected.set(entry["expected"]);
        compact_expected.remove("raw");
        assert_json_matches_expected(compact_expected.as<JsonObjectConst>(),
                                     reparsed.as<JsonObjectConst>(), name);
    }
}

void test_single_byte_flips_of_telemetry_fix_rejected() {
    const std::string golden_text = load_golden_file();
    JsonDocument golden_doc;
    TEST_ASSERT_FALSE(deserializeJson(golden_doc, golden_text));
    const char* fix_hex = golden_doc["frames"][0]["hex"].as<const char*>();
    const std::vector<uint8_t> base = hex_to_bytes(fix_hex);
    TEST_ASSERT_EQUAL_UINT(69, base.size());

    for (size_t i = 0; i < base.size(); ++i) {
        for (uint8_t bit = 0; bit < 8; ++bit) {
            std::vector<uint8_t> mutated = base;
            mutated[i] ^= static_cast<uint8_t>(1U << bit);
            JsonDocument out;
            TEST_ASSERT_FALSE(hab::build_record(mutated.data(), mutated.size(), -98.5f, 7.25f, out));
        }
    }
}

void test_invalid_lengths_rejected() {
    uint8_t buf[256] = {};
    JsonDocument out;

    TEST_ASSERT_FALSE(hab::build_record(nullptr, 0, -90.0f, 5.0f, out));
    TEST_ASSERT_FALSE(hab::build_record(buf, 0, -90.0f, 5.0f, out));
    TEST_ASSERT_FALSE(hab::build_record(buf, 15, -90.0f, 5.0f, out));

    // Even with a valid-looking header and CRC over 254 bytes, len=256 exceeds MAX_PACKET_BYTES.
    buf[0] = 1;
    buf[13] = static_cast<uint8_t>(256 - 16);
    const uint16_t crc = hab::crc16(buf, 254);
    write_u16_le(buf + 254, crc);
    TEST_ASSERT_FALSE(hab::build_record(buf, 256, -90.0f, 5.0f, out));
}

void test_payload_length_mismatch_rejected() {
    std::vector<uint8_t> frame(21, 0);
    frame[0] = 1;
    frame[1] = 1;
    frame[13] = 4;  // Actual payload length is 21 - 16 = 5.
    const uint16_t crc = hab::crc16(frame.data(), frame.size() - 2);
    write_u16_le(frame.data() + frame.size() - 2, crc);

    JsonDocument out;
    TEST_ASSERT_FALSE(hab::build_record(frame.data(), frame.size(), -90.0f, 5.0f, out));
}

void test_unknown_version_two_only_version_fields() {
    std::vector<uint8_t> frame(20, 0);
    frame[0] = 2;  // version 2
    frame[1] = 1;
    frame[2] = 7;
    write_u16_le(&frame[3], 99);
    write_u32_le(&frame[5], 123);
    write_u32_le(&frame[9], 456);
    finalize_crc(frame);

    JsonDocument out;
    TEST_ASSERT_TRUE(hab::build_record(frame.data(), frame.size(), -98.5f, 7.25f, out));
    TEST_ASSERT_EQUAL_STRING("unknown", out["pkt"].as<const char*>());
    TEST_ASSERT_EQUAL_UINT(2, out["version"].as<unsigned>());
    TEST_ASSERT_EQUAL_UINT(20, out["len"].as<unsigned>());
    TEST_ASSERT_TRUE(out["type"].isNull());
    TEST_ASSERT_TRUE(out["vehicle_id"].isNull());
    TEST_ASSERT_TRUE(out["session_id"].isNull());
    TEST_ASSERT_TRUE(out["seq"].isNull());
    TEST_ASSERT_TRUE(out["tick"].isNull());
    TEST_ASSERT_EQUAL_STRING("hab", out["source"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING(hab::base64_encode(frame.data(), frame.size()).c_str(),
                             out["raw"].as<const char*>());
}

void test_type4_wrong_payload_length_is_full_header_unknown() {
    std::vector<uint8_t> frame(14 + 22 + 2, 0);
    frame[0] = 1;
    frame[1] = hab::PKT_TYPE_POSITION;
    frame[2] = 1;
    write_u16_le(&frame[3], 3);
    write_u32_le(&frame[5], 77);
    write_u32_le(&frame[9], 888);
    finalize_crc(frame);

    JsonDocument out;
    TEST_ASSERT_TRUE(hab::build_record(frame.data(), frame.size(), -98.5f, 7.25f, out));
    TEST_ASSERT_EQUAL_STRING("unknown", out["pkt"].as<const char*>());
    TEST_ASSERT_EQUAL_UINT(1, out["version"].as<unsigned>());
    TEST_ASSERT_EQUAL_UINT(4, out["type"].as<unsigned>());
    TEST_ASSERT_EQUAL_UINT(1, out["vehicle_id"].as<unsigned>());
    TEST_ASSERT_EQUAL_UINT(3, out["session_id"].as<unsigned>());
    TEST_ASSERT_EQUAL_UINT(77, out["seq"].as<unsigned>());
    TEST_ASSERT_EQUAL_UINT(888, out["tick"].as<unsigned>());
    TEST_ASSERT_EQUAL_UINT(38, out["len"].as<unsigned>());
}

void test_nan_pressure_omitted() {
    const std::string golden_text = load_golden_file();
    JsonDocument golden_doc;
    TEST_ASSERT_FALSE(deserializeJson(golden_doc, golden_text));
    std::vector<uint8_t> frame = hex_to_bytes(golden_doc["frames"][0]["hex"].as<const char*>());

    // Payload offset 1..4 is f32 pressure in Pa; 0x7FC00000 is quiet NaN.
    write_u32_le(frame.data() + hab::FRAME_HEADER_BYTES + 1, 0x7FC00000U);
    finalize_crc(frame);

    JsonDocument out;
    TEST_ASSERT_TRUE(hab::build_record(frame.data(), frame.size(), -98.5f, 7.25f, out));
    TEST_ASSERT_EQUAL_STRING("telemetry", out["pkt"].as<const char*>());
    TEST_ASSERT_TRUE(out["pressure_hpa"].isNull());
    TEST_ASSERT_FALSE(out["temp_c"].isNull());
}

void test_max_255_byte_unknown_frame_fits_buffer() {
    std::vector<uint8_t> frame(255, 0xAB);
    frame[0] = 1;
    frame[1] = 2;  // experiment data -> unknown in phase 1
    frame[2] = 255;
    write_u16_le(&frame[3], 65535);
    write_u32_le(&frame[5], 4294967295U);
    write_u32_le(&frame[9], 4294967295U);
    finalize_crc(frame);

    JsonDocument out;
    TEST_ASSERT_TRUE(hab::build_record(frame.data(), frame.size(), -120.0f, -15.25f, out));
    TEST_ASSERT_LESS_THAN_UINT(hab::TELEMETRY_RECORD_BUFFER_BYTES, measureJson(out));
}

void test_link_stats_lost_count_and_session_reset() {
    hab::LinkStats stats;

    auto make_decoded = [](hab::FrameKind kind, uint16_t session_id, uint32_t seq) {
        hab::DecodedFrame d;
        d.kind = kind;
        d.header.version = hab::PROTOCOL_VERSION_1;
        d.header.session_id = session_id;
        d.header.seq = seq;
        return d;
    };

    stats.record(make_decoded(hab::FrameKind::Telemetry, 3, 0));
    TEST_ASSERT_EQUAL_UINT32(0, stats.last_seq);
    TEST_ASSERT_EQUAL_UINT32(0, stats.lost);

    stats.record(make_decoded(hab::FrameKind::Position, 3, 1));
    TEST_ASSERT_EQUAL_UINT32(1, stats.last_seq);
    TEST_ASSERT_EQUAL_UINT32(0, stats.lost);

    stats.record(make_decoded(hab::FrameKind::Telemetry, 3, 4));
    TEST_ASSERT_EQUAL_UINT32(4, stats.last_seq);
    TEST_ASSERT_EQUAL_UINT32(2, stats.lost);

    // Repeat or lower sequence in the same session is ignored.
    stats.record(make_decoded(hab::FrameKind::Telemetry, 3, 4));
    stats.record(make_decoded(hab::FrameKind::Telemetry, 3, 2));
    TEST_ASSERT_EQUAL_UINT32(4, stats.last_seq);
    TEST_ASSERT_EQUAL_UINT32(2, stats.lost);

    // New session resets both last_seq and lost.
    stats.record(make_decoded(hab::FrameKind::Unknown, 4, 10));
    TEST_ASSERT_EQUAL_UINT16(4, stats.last_session_id);
    TEST_ASSERT_EQUAL_UINT32(10, stats.last_seq);
    TEST_ASSERT_EQUAL_UINT32(0, stats.lost);

    // Rejected frame increments rejected only.
    hab::DecodedFrame bad;
    bad.kind = hab::FrameKind::Rejected;
    stats.record(bad);
    TEST_ASSERT_EQUAL_UINT32(1, stats.rejected);
    TEST_ASSERT_EQUAL_UINT32(6, stats.received());
    TEST_ASSERT_EQUAL_UINT32(4, stats.telemetry);
    TEST_ASSERT_EQUAL_UINT32(1, stats.position);
    TEST_ASSERT_EQUAL_UINT32(1, stats.unknown);
}

void test_quota_state_machine_thresholds_and_day_rollover() {
    const uint32_t day1_utc = 1796061600U;            // 2026-11-30T18:00:00Z
    const uint32_t day2_utc = day1_utc + 86400U;      // 2026-12-01T18:00:00Z

    hab::QuotaGuard quota;
    quota.load(hab::QuotaGuard::day_from_utc(day1_utc), 6998, day1_utc);
    TEST_ASSERT_EQUAL_UINT32(6998, quota.count);
    TEST_ASSERT_EQUAL(hab::QuotaState::Normal, quota.state());
    TEST_ASSERT_TRUE(quota.allows(hab::FrameKind::Telemetry, false));

    // Publish 1 block (<= 512 bytes) -> 6,999: still Normal.
    hab::QuotaTransition t = quota.record_published(420, day1_utc);
    TEST_ASSERT_EQUAL_UINT32(6999, quota.count);
    TEST_ASSERT_EQUAL(hab::QuotaState::Normal, quota.state());
    TEST_ASSERT_FALSE(t.state_changed);
    TEST_ASSERT_TRUE(quota.allows(hab::FrameKind::Telemetry, false));
    TEST_ASSERT_TRUE(quota.allows(hab::FrameKind::Unknown, false));

    // Publish 1 block -> 7,000: enters PositionOnly.
    t = quota.record_published(380, day1_utc);
    TEST_ASSERT_EQUAL_UINT32(7000, quota.count);
    TEST_ASSERT_EQUAL(hab::QuotaState::PositionOnly, quota.state());
    TEST_ASSERT_TRUE(t.state_changed);
    TEST_ASSERT_EQUAL(hab::QuotaState::Normal, t.previous_state);
    TEST_ASSERT_EQUAL(hab::QuotaState::PositionOnly, t.current_state);
    TEST_ASSERT_FALSE(quota.allows(hab::FrameKind::Telemetry, false));
    TEST_ASSERT_FALSE(quota.allows(hab::FrameKind::Unknown, false));
    TEST_ASSERT_TRUE(quota.allows(hab::FrameKind::Position, false));
    TEST_ASSERT_TRUE(quota.allows(hab::FrameKind::Unknown, true));  // diagnostics allowed

    // Advance to 7,799: still PositionOnly.
    quota.count = 7798;
    t = quota.record_published(512, day1_utc);
    TEST_ASSERT_EQUAL_UINT32(7799, quota.count);
    TEST_ASSERT_EQUAL(hab::QuotaState::PositionOnly, quota.state());
    TEST_ASSERT_FALSE(t.state_changed);
    TEST_ASSERT_TRUE(quota.allows(hab::FrameKind::Position, false));

    // Publish 1 block -> 7,800: enters Stopped.
    t = quota.record_published(100, day1_utc);
    TEST_ASSERT_EQUAL_UINT32(7800, quota.count);
    TEST_ASSERT_EQUAL(hab::QuotaState::Stopped, quota.state());
    TEST_ASSERT_TRUE(t.state_changed);
    TEST_ASSERT_EQUAL(hab::QuotaState::PositionOnly, t.previous_state);
    TEST_ASSERT_EQUAL(hab::QuotaState::Stopped, t.current_state);
    TEST_ASSERT_FALSE(quota.allows(hab::FrameKind::Position, false));
    TEST_ASSERT_FALSE(quota.allows(hab::FrameKind::Unknown, true));

    // Across a day change, count resets to 0 and state returns to Normal.
    TEST_ASSERT_TRUE(quota.sync_day(day2_utc));
    TEST_ASSERT_EQUAL_UINT32(0, quota.count);
    TEST_ASSERT_EQUAL(hab::QuotaState::Normal, quota.state());
    TEST_ASSERT_TRUE(quota.allows(hab::FrameKind::Telemetry, false));

    // A 513-byte record counts as 2 blocks.
    t = quota.record_published(513, day2_utc);
    TEST_ASSERT_EQUAL_UINT32(2, quota.count);

    // Loading stale day resets to 0.
    quota.load(hab::QuotaGuard::day_from_utc(day1_utc), 7500, day2_utc);
    TEST_ASSERT_EQUAL_UINT32(0, quota.count);
    TEST_ASSERT_EQUAL(hab::QuotaState::Normal, quota.state());
}

}  // namespace

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    UNITY_BEGIN();
    RUN_TEST(test_crc16_check_value);
    RUN_TEST(test_golden_frames);
    RUN_TEST(test_single_byte_flips_of_telemetry_fix_rejected);
    RUN_TEST(test_invalid_lengths_rejected);
    RUN_TEST(test_payload_length_mismatch_rejected);
    RUN_TEST(test_unknown_version_two_only_version_fields);
    RUN_TEST(test_type4_wrong_payload_length_is_full_header_unknown);
    RUN_TEST(test_nan_pressure_omitted);
    RUN_TEST(test_max_255_byte_unknown_frame_fits_buffer);
    RUN_TEST(test_link_stats_lost_count_and_session_reset);
    RUN_TEST(test_quota_state_machine_thresholds_and_day_rollover);
    return UNITY_END();
}
