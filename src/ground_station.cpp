#include <Arduino.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <atomic>
#include <cstring>
#include "ground_display.h"
#include "hab_frame.h"

#ifndef HELTEC_FEM_RX_MODE_PIN
#define HELTEC_FEM_RX_MODE_PIN 46
#endif
#include <ArduinoJson.h>
#include <RadioLib.h>
#include <SPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <mbedtls/base64.h>
#include <mbedtls/version.h>
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 4
#include <psa/crypto.h>
#else
#include <mbedtls/md.h>
#endif
#include <time.h>

#if __has_include("secrets.h")
#include "secrets.h"
#elif __has_include("ground_station_credentials.h")
#include "ground_station_credentials.h"
#endif

#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
#endif
// Set WIFI_EAP_USERNAME for WPA2-Enterprise (PEAP/MSCHAPv2) networks such as eduroam.
#ifndef WIFI_EAP_USERNAME
#define WIFI_EAP_USERNAME ""
#endif
#ifndef WIFI_EAP_IDENTITY
#define WIFI_EAP_IDENTITY ""
#endif
#ifndef IOTHUB_HOSTNAME
#define IOTHUB_HOSTNAME ""
#endif
#ifndef IOTHUB_DEVICE_ID
#define IOTHUB_DEVICE_ID "ground-station-esp32"
#endif
#ifndef IOTHUB_DEVICE_KEY
#define IOTHUB_DEVICE_KEY ""
#endif

namespace {

constexpr float LORA_FREQUENCY_MHZ = 915.0;
constexpr float LORA_BANDWIDTH_KHZ = 500.0;   // was 125.0; SWR05.16 fixes the HAB at 500 kHz
constexpr uint8_t LORA_SPREADING_FACTOR = 9;
constexpr uint8_t LORA_CODING_RATE = 5;       // was 7
constexpr uint8_t LORA_SYNC_WORD = 0x12;
constexpr uint8_t FEM_POWER_PIN = 7;
constexpr uint8_t FEM_ENABLE_PIN = 2;
constexpr uint32_t TRUSTED_EPOCH_MINIMUM = 1700000000U;
constexpr uint32_t ERROR_LOG_INTERVAL_MS = 30000;
constexpr uint32_t RADIO_RETRY_INTERVAL_MS = 2000;
constexpr uint32_t DISPLAY_REFRESH_INTERVAL_MS = 1000;
constexpr uint32_t DISPLAY_PAGE_INTERVAL_MS = 3000;
constexpr uint32_t TELEMETRY_SUMMARY_INTERVAL_MS = 10000;
constexpr uint8_t MAX_PACKET_BYTES = 255;
constexpr size_t MQTT_BUFFER_BYTES = 768;
constexpr size_t TELEMETRY_BUFFER_BYTES = hab::TELEMETRY_RECORD_BUFFER_BYTES;
constexpr size_t QUEUE_CAPACITY = 8;
constexpr uint32_t SAS_LIFETIME_SECONDS = 3600;
constexpr uint32_t SAS_REFRESH_SECONDS = 3000;
constexpr uint32_t QUOTA_DAILY_LIMIT = 8000;
constexpr uint32_t QUOTA_POSITION_ONLY = 7000;
constexpr uint32_t QUOTA_STOP = 7800;
constexpr uint32_t QUOTA_PERSIST_INTERVAL_BLOCKS = 20;
constexpr const char* QUOTA_PREFS_NAMESPACE = "quota";

// Heltec WiFi LoRa 32 V4 integrated SX1262 pinout.
SX1262 radio = new Module(8, 14, 12, 13);
WiFiClientSecure tlsClient;
PubSubClient mqttClient(tlsClient);

volatile bool packetReceived = false;
uint32_t lastMqttAttempt = 0;
uint32_t sasIssuedAt = 0;

struct QueuedTelemetry {
    char json[TELEMETRY_BUFFER_BYTES];
    uint32_t enqueuedAtMs;
    hab::FrameKind kind;
    bool diagnostic;
    bool bypassQuota;
};

enum class CloudStatus : uint8_t { Unconfigured, WiFi, Time, Connecting, Online, Retry };
enum class ErrorCode : uint8_t { WatchdogReset, Radio, InvalidPacket, QueueFull, WiFi, Azure, Count };

QueueHandle_t telemetryQueue = nullptr;
QueueHandle_t diagnosticQueue = nullptr;
std::atomic<CloudStatus> cloudStatus{CloudStatus::Unconfigured};
uint32_t lastErrorMs[static_cast<size_t>(ErrorCode::Count)] = {};
bool errorLogged[static_cast<size_t>(ErrorCode::Count)] = {};
bool displayReady = false;
bool radioReady = false;
bool radioInitialized = false;
bool watchdogReady = false;
uint32_t lastRadioAttempt = 0;
hab::LinkStats linkStats;
hab::DecodedFrame latestTelemetry{};
uint32_t lastTelemetryMs = 0;
float telemetryRssi = 0;
float telemetrySnr = 0;
uint32_t telemetrySampleCount = 0;
uint32_t summaryWindowStartedMs = 0;
bool hasLastPosition = false;
hab::PositionPayload lastPosition{};
uint32_t lastPositionMs = 0;
uint32_t dropped = 0;
float lastRssi = 0;
float lastSnr = 0;

hab::QuotaGuard quotaGuard{};
uint32_t savedQuotaDay = 0;
uint32_t savedQuotaCount = 0;
uint32_t lastPersistedQuotaDay = 0;
uint32_t lastPersistedQuotaCount = 0;
bool quotaTimeSynced = false;
std::atomic<uint32_t> quotaCountView{0};
std::atomic<hab::QuotaState> quotaStateView{hab::QuotaState::Normal};
std::atomic<uint32_t> heldBackCount{0};

const char AZURE_ROOT_CA[] PROGMEM = R"PEM(
-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIFqDCCA5CgAwIBAgIQHtOXCV/YtLNHcB6qvn9FszANBgkqhkiG9w0BAQwFADBl
MQswCQYDVQQGEwJVUzEeMBwGA1UEChMVTWljcm9zb2Z0IENvcnBvcmF0aW9uMTYw
NAYDVQQDEy1NaWNyb3NvZnQgUlNBIFJvb3QgQ2VydGlmaWNhdGUgQXV0aG9yaXR5
IDIwMTcwHhcNMTkxMjE4MjI1MTIyWhcNNDIwNzE4MjMwMDIzWjBlMQswCQYDVQQG
EwJVUzEeMBwGA1UEChMVTWljcm9zb2Z0IENvcnBvcmF0aW9uMTYwNAYDVQQDEy1N
aWNyb3NvZnQgUlNBIFJvb3QgQ2VydGlmaWNhdGUgQXV0aG9yaXR5IDIwMTcwggIi
MA0GCSqGSIb3DQEBAQUAA4ICDwAwggIKAoICAQDKW76UM4wplZEWCpW9R2LBifOZ
Nt9GkMml7Xhqb0eRaPgnZ1AzHaGm++DlQ6OEAlcBXZxIQIJTELy/xztokLaCLeX0
ZdDMbRnMlfl7rEqUrQ7eS0MdhweSE5CAg2Q1OQT85elss7YfUJQ4ZVBcF0a5toW1
HLUX6NZFndiyJrDKxHBKrmCk3bPZ7Pw71VdyvD/IybLeS2v4I2wDwAW9lcfNcztm
gGTjGqwu+UcF8ga2m3P1eDNbx6H7JyqhtJqRjJHTOoI+dkC0zVJhUXAoP8XFWvLJ
jEm7FFtNyP9nTUwSlq31/niol4fX/V4ggNyhSyL71Imtus5Hl0dVe49FyGcohJUc
aDDv70ngNXtk55iwlNpNhTs+VcQor1fznhPbRiefHqJeRIOkpcrVE7NLP8TjwuaG
YaRSMLl6IE9vDzhTyzMMEyuP1pq9KsgtsRx9S1HKR9FIJ3Jdh+vVReZIZZ2vUpC6
W6IYZVcSn2i51BVrlMRpIpj0M+Dt+VGOQVDJNE92kKz8OMHY4Xu54+OU4UZpyw4K
UGsTuqwPN1q3ErWQgR5WrlcihtnJ0tHXUeOrO8ZV/R4O03QK0dqq6mm4lyiPSMQH
+FJDOvTKVTUssKZqwJz58oHhEmrARdlns87/I6KJClTUFLkqqNfs+avNJVgyeY+Q
W5g5xAgGwax/Dj0ApQIDAQABo1QwUjAOBgNVHQ8BAf8EBAMCAYYwDwYDVR0TAQH/
BAUwAwEB/zAdBgNVHQ4EFgQUCctZf4aycI8awznjwNnpv7tNsiMwEAYJKwYBBAGC
NxUBBAMCAQAwDQYJKoZIhvcNAQEMBQADggIBAKyvPl3CEZaJjqPnktaXFbgToqZC
LgLNFgVZJ8og6Lq46BrsTaiXVq5lQ7GPAJtSzVXNUzltYkyLDVt8LkS/gxCP81OC
gMNPOsduET/m4xaRhPtthH80dK2Jp86519efhGSSvpWhrQlTM93uCupKUY5vVau6
tZRGrox/2KJQJWVggEbbMwSubLWYdFQl3JPk+ONVFT24bcMKpBLBaYVu32TxU5nh
SnUgnZUP5NbcA/FZGOhHibJXWpS2qdgXKxdJ5XbLwVaZOjex/2kskZGT4d9Mozd2
TaGf+G0eHdP67Pv0RR0Tbc/3WeUiJ3IrhvNXuzDtJE3cfVa7o7P4NHmJweDyAmH3
pvwPuxwXC65B2Xy9J6P9LjrRk5Sxcx0ki69bIImtt2dmefU6xqaWM/5TkshGsRGR
xpl/j8nWZjEgQRCHLQzWwa80mMpkg/sTV9HB8Dx6jKXB/ZUhoHHBk2dxEuqPiApp
GWSZI1b7rCoucL5mxAyE7+WL85MB+GqQk2dLsmijtWKP6T+MejteD+eMuMZ87zf9
dOLITzNy4ZQ5bb0Sr74MTnB8G2+NszKTc0QWbej09+CVgI+WXTik9KveCjCHk9hN
AHFiRSdLOkKEW39lt2c0Ui2cFmuqqNh7o0JMcccMyj6D5KbvtwEwXlGjefVwaaZB
RA+GsCyRxj3qrg+E
-----END CERTIFICATE-----
)PEM";

void IRAM_ATTR onLoRaPacket() {
    packetReceived = true;
}

String urlEncode(const String& value) {
    String encoded;
    encoded.reserve(value.length() * 3);
    const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < value.length(); ++i) {
        const uint8_t c = static_cast<uint8_t>(value[i]);
        const bool unreserved = (c >= 'a' && c <= 'z') ||
                                (c >= 'A' && c <= 'Z') ||
                                (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 0x0F];
        }
    }
    return encoded;
}

bool hmacSha256(const uint8_t* key, size_t keyLength, const uint8_t* input,
                size_t inputLength, uint8_t digest[32]) {
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 4
    if (psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
    psa_set_key_bits(&attributes, keyLength * 8);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attributes, PSA_ALG_HMAC(PSA_ALG_SHA_256));

    psa_key_id_t keyId = PSA_KEY_ID_NULL;
    if (psa_import_key(&attributes, key, keyLength, &keyId) != PSA_SUCCESS) {
        psa_reset_key_attributes(&attributes);
        return false;
    }
    psa_reset_key_attributes(&attributes);

    size_t digestLength = 0;
    const psa_status_t status = psa_mac_compute(
        keyId, PSA_ALG_HMAC(PSA_ALG_SHA_256),
        input, inputLength, digest, 32, &digestLength);
    psa_destroy_key(keyId);
    return status == PSA_SUCCESS && digestLength == 32;
#else
    const mbedtls_md_info_t* mdInfo = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!mdInfo) {
        return false;
    }
    return mbedtls_md_hmac(mdInfo, key, keyLength, input, inputLength, digest) == 0;
#endif
}

bool createSasToken(String& token) {
    const uint32_t now = static_cast<uint32_t>(time(nullptr));
    if (now < TRUSTED_EPOCH_MINIMUM) {
        Serial.println("Waiting for NTP time before creating Azure SAS token.");
        return false;
    }

    uint8_t key[64];
    size_t keyLength = 0;
    const int decodeResult = mbedtls_base64_decode(
        key, sizeof(key), &keyLength,
        reinterpret_cast<const unsigned char*>(IOTHUB_DEVICE_KEY),
        strlen(IOTHUB_DEVICE_KEY));
    if (decodeResult != 0 || keyLength == 0) {
        Serial.println("Invalid IoT Hub device key: expected a base64 device key.");
        return false;
    }

    const uint32_t expiry = now + SAS_LIFETIME_SECONDS;
    String resourceUri = String(IOTHUB_HOSTNAME) + "/devices/" + IOTHUB_DEVICE_ID;
    resourceUri.toLowerCase();
    const String encodedUri = urlEncode(resourceUri);
    const String stringToSign = encodedUri + "\n" + String(expiry);

    uint8_t digest[32];
    const bool signedOk = hmacSha256(
        key, keyLength,
        reinterpret_cast<const uint8_t*>(stringToSign.c_str()),
        stringToSign.length(), digest);
    memset(key, 0, sizeof(key));
    if (!signedOk) {
        Serial.println("Could not sign Azure SAS token.");
        return false;
    }

    unsigned char signature[49] = {};
    size_t signatureLength = 0;
    const int encodeResult = mbedtls_base64_encode(
        signature, sizeof(signature), &signatureLength, digest, sizeof(digest));
    if (encodeResult != 0) {
        Serial.println("Could not encode Azure SAS signature.");
        return false;
    }

    token = "SharedAccessSignature sr=" + encodedUri +
            "&sig=" + urlEncode(String(reinterpret_cast<char*>(signature)).substring(0, signatureLength)) +
            "&se=" + String(expiry);
    sasIssuedAt = now;
    return true;
}

bool enqueue(const JsonDocument& doc, hab::FrameKind kind = hab::FrameKind::Unknown,
             bool diagnostic = false, bool bypassQuota = false) {
    QueuedTelemetry record = {};
    QueueHandle_t queue = diagnostic ? diagnosticQueue : telemetryQueue;
    if (doc.overflowed() || measureJson(doc) >= sizeof(record.json) || !queue) {
        return false;
    }
    serializeJson(doc, record.json, sizeof(record.json));
    record.enqueuedAtMs = millis();
    record.kind = kind;
    record.diagnostic = diagnostic;
    record.bypassQuota = bypassQuota;
    return xQueueSend(queue, &record, 0) == pdPASS;
}

void loadQuotaFromPrefs() {
    Preferences prefs;
    if (prefs.begin(QUOTA_PREFS_NAMESPACE, true)) {
        savedQuotaDay = prefs.getUInt("day", 0);
        savedQuotaCount = prefs.getUInt("count", 0);
        prefs.end();
        Serial.printf("Loaded saved quota state: day=%lu count=%lu\n",
                      static_cast<unsigned long>(savedQuotaDay),
                      static_cast<unsigned long>(savedQuotaCount));
    }
}

void saveQuotaToPrefs(uint32_t day, uint32_t count) {
    Preferences prefs;
    if (!prefs.begin(QUOTA_PREFS_NAMESPACE, false)) {
        Serial.println("Failed to open quota preferences for writing.");
        return;
    }
    prefs.putUInt("day", day);
    prefs.putUInt("count", count);
    prefs.end();
    lastPersistedQuotaDay = day;
    lastPersistedQuotaCount = count;
}

void updateQuotaViews() {
    quotaCountView.store(quotaGuard.count);
    quotaStateView.store(quotaGuard.state());
}

void syncQuotaWithClock(uint32_t nowUtc) {
    if (nowUtc < TRUSTED_EPOCH_MINIMUM) {
        return;
    }
    if (!quotaTimeSynced) {
        quotaGuard.load(savedQuotaDay, savedQuotaCount, nowUtc);
        quotaTimeSynced = true;
        lastPersistedQuotaDay = quotaGuard.day;
        lastPersistedQuotaCount = quotaGuard.count;
        if (savedQuotaDay != quotaGuard.day && (savedQuotaDay != 0 || savedQuotaCount != 0)) {
            saveQuotaToPrefs(quotaGuard.day, quotaGuard.count);
        }
        updateQuotaViews();
        Serial.printf("Active daily quota: day=%lu count=%lu/%lu\n",
                      static_cast<unsigned long>(quotaGuard.day),
                      static_cast<unsigned long>(quotaGuard.count),
                      static_cast<unsigned long>(QUOTA_DAILY_LIMIT));
        return;
    }
    if (quotaGuard.sync_day(nowUtc)) {
        saveQuotaToPrefs(quotaGuard.day, quotaGuard.count);
        updateQuotaViews();
        Serial.printf("UTC day changed; daily quota reset to 0/%lu.\n",
                      static_cast<unsigned long>(QUOTA_DAILY_LIMIT));
    }
}

bool enqueueDiagnostic(const char* errorCode, long detail, uint32_t uptimeMs, bool bypassQuota) {
    Serial.printf("[%lu ms] %s (%ld)\n", static_cast<unsigned long>(uptimeMs), errorCode, detail);
    JsonDocument doc;
    doc["source"] = "ground";
    doc["event"] = "error";
    doc["error_code"] = errorCode;
    doc["detail"] = detail;
    doc["uptime_ms"] = uptimeMs;
    return enqueue(doc, hab::FrameKind::Unknown, true, bypassQuota);
}

void emitQuotaDiagnostic(const char* errorCode, uint32_t count) {
    if (!enqueueDiagnostic(errorCode, static_cast<long>(count), millis(), true)) {
        Serial.println("Quota diagnostic could not be queued.");
    }
}

void logError(ErrorCode code, const char* name, int detail = 0) {
    const uint32_t now = millis();
    const size_t index = static_cast<size_t>(code);
    if (errorLogged[index] && now - lastErrorMs[index] < ERROR_LOG_INTERVAL_MS) {
        return;
    }

    lastErrorMs[index] = now;
    errorLogged[index] = true;
    if (!enqueueDiagnostic(name, static_cast<long>(detail), now, false)) {
        Serial.println("Diagnostic could not be queued.");
    }
}

bool publishQueuedRecord(QueueHandle_t queue) {
    if (!queue) {
        return true;
    }

    const uint32_t nowUtc = static_cast<uint32_t>(time(nullptr));
    syncQuotaWithClock(nowUtc);

    QueuedTelemetry record;
    while (xQueuePeek(queue, &record, 0) == pdPASS) {
        if (quotaTimeSynced && !record.bypassQuota &&
            !quotaGuard.allows(record.kind, record.diagnostic)) {
            xQueueReceive(queue, &record, 0);
            const uint32_t held = ++heldBackCount;
            Serial.printf("Quota held back (#%lu): %s\n",
                          static_cast<unsigned long>(held), record.json);
            continue;
        }

        if (record.diagnostic) {
            // Estimate the event's UTC time from the synchronized clock and queue age.
            const time_t eventTime = time(nullptr) - (millis() - record.enqueuedAtMs) / 1000;
            tm utc;
            char timestamp[21];
            if (eventTime >= TRUSTED_EPOCH_MINIMUM && gmtime_r(&eventTime, &utc) &&
                strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &utc)) {
                JsonDocument doc;
                if (!deserializeJson(doc, record.json)) {
                    doc["ts"] = timestamp;
                    serializeJson(doc, record.json, sizeof(record.json));
                }
            }
        }

        const String topic = String("devices/") + IOTHUB_DEVICE_ID +
                             "/messages/events/$.ct=application%2Fjson&$.ce=utf-8";
        const size_t bodyBytes = strlen(record.json);
        if (!mqttClient.publish(topic.c_str(), record.json)) {
            return false;
        }

        xQueueReceive(queue, &record, 0);
        Serial.printf("Sent to Azure MQTT: %s\n", record.json);

        if (nowUtc >= TRUSTED_EPOCH_MINIMUM) {
            const hab::QuotaTransition transition = quotaGuard.record_published(bodyBytes, nowUtc);
            updateQuotaViews();
            if (transition.state_changed || transition.day_reset ||
                quotaGuard.day != lastPersistedQuotaDay ||
                quotaGuard.count - lastPersistedQuotaCount >= QUOTA_PERSIST_INTERVAL_BLOCKS) {
                saveQuotaToPrefs(quotaGuard.day, quotaGuard.count);
            }
            if (transition.state_changed) {
                if (transition.current_state == hab::QuotaState::PositionOnly) {
                    emitQuotaDiagnostic("QUOTA_POSITION_ONLY", quotaGuard.count);
                } else if (transition.current_state == hab::QuotaState::Stopped) {
                    emitQuotaDiagnostic("QUOTA_STOPPED", quotaGuard.count);
                }
            }
        }
        return true;
    }

    return true;
}

void queueHabRecord(JsonDocument& record, hab::FrameKind kind) {
    if (cloudStatus.load() == CloudStatus::Unconfigured) {
        return;
    }
    if (!enqueue(record, kind)) {
        ++dropped;
        logError(ErrorCode::QueueFull, "TELEMETRY_NOT_QUEUED");
    }
}

void queueTelemetrySummaryWhenDue(uint32_t now) {
    if (now - summaryWindowStartedMs < TELEMETRY_SUMMARY_INTERVAL_MS) {
        return;
    }
    summaryWindowStartedMs += ((now - summaryWindowStartedMs) / TELEMETRY_SUMMARY_INTERVAL_MS) *
                              TELEMETRY_SUMMARY_INTERVAL_MS;
    if (!telemetrySampleCount) {
        return;
    }

    JsonDocument summary;
    hab::build_compact_record(latestTelemetry, telemetryRssi, telemetrySnr, summary);
    summary["sample_count"] = telemetrySampleCount;
    queueHabRecord(summary, hab::FrameKind::Telemetry);
    telemetrySampleCount = 0;
}

void receivePacket() {
    packetReceived = false;
    uint8_t payload[MAX_PACKET_BYTES];
    const size_t length = radio.getPacketLength();
    const int state = (length && length <= sizeof(payload))
        ? radio.readData(payload, length)
        : RADIOLIB_ERR_NONE;
    const float rssi = radio.getRSSI();
    const float snr = radio.getSNR();

    const int restartState = radio.startReceive();
    if (restartState != RADIOLIB_ERR_NONE) {
        radioReady = false;
        lastRadioAttempt = millis();
        logError(ErrorCode::Radio, "LORA_RESTART_FAILED", restartState);
    }

    hab::DecodedFrame decoded;
    if (state != RADIOLIB_ERR_NONE || !length || length > sizeof(payload) ||
        !hab::decode_frame(payload, length, decoded)) {
        ++linkStats.rejected;
        logError(ErrorCode::InvalidPacket, "LORA_PACKET_REJECTED", state);
        return;
    }

    linkStats.record(decoded);
    lastRssi = rssi;
    lastSnr = snr;
    if (decoded.kind == hab::FrameKind::Position) {
        hasLastPosition = true;
        lastPosition = decoded.position;
        lastPositionMs = millis();
    }
    if (decoded.kind == hab::FrameKind::Telemetry) {
        if (decoded.header.vehicle_id != latestTelemetry.header.vehicle_id ||
            decoded.header.session_id != latestTelemetry.header.session_id) {
            telemetrySampleCount = 0;
        }
        latestTelemetry = decoded;
        lastTelemetryMs = millis();
        telemetryRssi = rssi;
        telemetrySnr = snr;
        ++telemetrySampleCount;
    }

    JsonDocument record;
    hab::build_compact_record(decoded, rssi, snr, record);
    Serial.print("Received HAB frame: ");
    serializeJson(record, Serial);
    Serial.println();
#ifdef HAB_LOG_RAW_FRAMES
    Serial.printf("HAB frame base64: %s\n", hab::base64_encode(payload, length).c_str());
#endif
    if (decoded.kind == hab::FrameKind::Telemetry) {
        const hab::TelemetryLayout1& t = decoded.telemetry;
        Serial.printf("  IMU accel (m/s^2): [%.3f, %.3f, %.3f]  mag (T): [%.6e, %.6e, %.6e]\n",
                      t.accel_mps2[0], t.accel_mps2[1], t.accel_mps2[2],
                      t.mag_t[0], t.mag_t[1], t.mag_t[2]);
    }
    if (decoded.header.version == hab::PROTOCOL_VERSION_1) {
        Serial.printf("  Link: session=%u seq=%lu lost=%lu rx=%lu (T:%lu P:%lu U:%lu) bad=%lu\n",
                      linkStats.last_session_id,
                      static_cast<unsigned long>(linkStats.last_seq),
                      static_cast<unsigned long>(linkStats.lost),
                      static_cast<unsigned long>(linkStats.received()),
                      static_cast<unsigned long>(linkStats.telemetry),
                      static_cast<unsigned long>(linkStats.position),
                      static_cast<unsigned long>(linkStats.unknown),
                      static_cast<unsigned long>(linkStats.rejected));
    }

    if (decoded.kind != hab::FrameKind::Telemetry) {
        queueHabRecord(record, decoded.kind);
    }
}

void connectToAzureWhenReady() {
    if (mqttClient.connected()) {
        const uint32_t now = static_cast<uint32_t>(time(nullptr));
        if (now - sasIssuedAt >= SAS_REFRESH_SECONDS) {
            mqttClient.disconnect();
        } else {
            return;
        }
    }

    if (time(nullptr) < TRUSTED_EPOCH_MINIMUM) {
        cloudStatus = CloudStatus::Time;
        return;
    }
    if (millis() - lastMqttAttempt < 5000) {
        return;
    }
    lastMqttAttempt = millis();

    String sasToken;
    if (!createSasToken(sasToken)) {
        cloudStatus = CloudStatus::Retry;
        logError(ErrorCode::Azure, "AZURE_SAS_FAILED");
        return;
    }

    const String username = String(IOTHUB_HOSTNAME) + "/" +
                            IOTHUB_DEVICE_ID + "/?api-version=2021-04-12";
    cloudStatus = CloudStatus::Connecting;
    Serial.println("Connecting to Azure IoT Hub...");
    if (!mqttClient.connect(IOTHUB_DEVICE_ID, username.c_str(), sasToken.c_str())) {
        cloudStatus = CloudStatus::Retry;
        logError(ErrorCode::Azure, "AZURE_CONNECT_FAILED", mqttClient.state());
        return;
    }
    cloudStatus = CloudStatus::Online;
    Serial.println("Connected to Azure IoT Hub.");
}

// Logs Wi-Fi association events to Serial. Runs on the Wi-Fi event task, so it only
// prints (no queues). The disconnect reason shows why a connection failed, e.g.
// 2/15/202 = auth failure, 201 = AP not found, 204 = handshake timeout.
void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
    switch (event) {
        case ARDUINO_EVENT_WIFI_STA_CONNECTED:
            Serial.printf("WiFi associated (channel %u)\n", info.wifi_sta_connected.channel);
            break;
        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            Serial.printf("WiFi got IP %s\n", WiFi.localIP().toString().c_str());
            break;
        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
            Serial.printf("WiFi disconnected, reason=%u\n", info.wifi_sta_disconnected.reason);
            break;
        default:
            break;
    }
}

void cloudTask(void*) {
    WiFi.onEvent(onWiFiEvent);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    if (WIFI_EAP_USERNAME[0]) {
        // No CA certificate is supplied, so the RADIUS server certificate is not validated.
        WiFi.begin(WIFI_SSID, WPA2_AUTH_PEAP,
                   WIFI_EAP_IDENTITY[0] ? WIFI_EAP_IDENTITY : WIFI_EAP_USERNAME,
                   WIFI_EAP_USERNAME, WIFI_PASSWORD);
    } else {
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
    configTime(0, 0, "pool.ntp.org", "time.nist.gov");

    tlsClient.setCACert(AZURE_ROOT_CA);
    tlsClient.setHandshakeTimeout(8);
    mqttClient.setServer(IOTHUB_HOSTNAME, 8883);
    mqttClient.setBufferSize(MQTT_BUFFER_BYTES);
    mqttClient.setKeepAlive(60);
    mqttClient.setSocketTimeout(5);

    const uint32_t startedAt = millis();
    for (;;) {
        if (WiFi.status() == WL_CONNECTED) {
            connectToAzureWhenReady();
            syncQuotaWithClock(static_cast<uint32_t>(time(nullptr)));
            if (mqttClient.connected() &&
                (!mqttClient.loop() || !publishQueuedRecord(telemetryQueue) ||
                 !publishQueuedRecord(diagnosticQueue))) {
                logError(ErrorCode::Azure, "AZURE_MQTT_IO_FAILED", mqttClient.state());
                tlsClient.stop();
                cloudStatus = CloudStatus::Retry;
            }
        } else {
            if (cloudStatus != CloudStatus::WiFi) {
                tlsClient.stop();
                cloudStatus = CloudStatus::WiFi;
            }
            if (millis() - startedAt >= 15000) {
                logError(ErrorCode::WiFi, "WIFI_DISCONNECTED", WiFi.status());
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

int startRadio() {
    if (!radioInitialized) {
        int state = radio.begin(
            LORA_FREQUENCY_MHZ, LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR,
            LORA_CODING_RATE, LORA_SYNC_WORD, 14, 8, 1.8);
        if (state != RADIOLIB_ERR_NONE) {
            return state;
        }
        state = radio.setDio2AsRfSwitch(true);
        if (state != RADIOLIB_ERR_NONE) {
            return state;
        }
        state = radio.setCRC(2);
        if (state != RADIOLIB_ERR_NONE) {
            return state;
        }
        radio.setDio1Action(onLoRaPacket);
        radioInitialized = true;
    }
    packetReceived = false;
    return radio.startReceive();
}

const char* cloudStatusText() {
    switch (cloudStatus.load()) {
        case CloudStatus::Unconfigured: return "offline mode";
        case CloudStatus::WiFi: return "Wi-Fi wait";
        case CloudStatus::Time: return "NTP wait";
        case CloudStatus::Connecting: return "connecting";
        case CloudStatus::Online: return "online";
        case CloudStatus::Retry: return "retrying";
    }
    return "unknown";
}

}  // namespace

void setup() {
    Serial.begin(115200);
    displayReady = beginGroundDisplay();
    Serial.println("\nTelemetry Titans LoRa receiver starting.");

    quotaGuard.daily_limit = QUOTA_DAILY_LIMIT;
    quotaGuard.position_only_threshold = QUOTA_POSITION_ONLY;
    quotaGuard.stop_threshold = QUOTA_STOP;
    loadQuotaFromPrefs();

    telemetryQueue = xQueueCreate(QUEUE_CAPACITY, sizeof(QueuedTelemetry));
    diagnosticQueue = xQueueCreate(QUEUE_CAPACITY, sizeof(QueuedTelemetry));
    if (!telemetryQueue) {
        Serial.println("Unable to allocate forwarding queue.");
    }

    const esp_reset_reason_t resetReason = esp_reset_reason();
    if (resetReason == ESP_RST_TASK_WDT || resetReason == ESP_RST_INT_WDT ||
        resetReason == ESP_RST_WDT) {
        logError(ErrorCode::WatchdogReset, "WATCHDOG_RESET", resetReason);
    }

    // Power the Heltec V4 front-end module and select receive/LNA mode.
    pinMode(FEM_POWER_PIN, OUTPUT);
    pinMode(FEM_ENABLE_PIN, OUTPUT);
    pinMode(HELTEC_FEM_RX_MODE_PIN, OUTPUT);
    digitalWrite(HELTEC_FEM_RX_MODE_PIN, LOW);
    digitalWrite(FEM_POWER_PIN, HIGH);
    digitalWrite(FEM_ENABLE_PIN, HIGH);

    SPI.begin(9, 11, 10, 8);
    if (WIFI_SSID[0] && IOTHUB_HOSTNAME[0] && IOTHUB_DEVICE_KEY[0] && telemetryQueue) {
        cloudStatus = CloudStatus::WiFi;
        if (xTaskCreate(cloudTask, "Azure", 12288, nullptr, 1, nullptr) != pdPASS) {
            cloudStatus = CloudStatus::Unconfigured;
            logError(ErrorCode::Azure, "AZURE_TASK_START_FAILED");
        }
    } else {
        Serial.println("Offline mode. Configure .env or include/secrets.h to enable Azure forwarding.");
    }

    // The task watchdog uses the Arduino/ESP-IDF timeout and panic configuration.
    const esp_err_t watchdogState = esp_task_wdt_add(nullptr);
    watchdogReady = watchdogState == ESP_OK || esp_task_wdt_status(nullptr) == ESP_OK;
    if (!watchdogReady) {
        Serial.printf("Task watchdog registration failed: %d\n", watchdogState);
    }

    lastRadioAttempt = millis() - RADIO_RETRY_INTERVAL_MS;
}

void loop() {
    if (watchdogReady) {
        esp_task_wdt_reset();
    }

    const uint32_t radioCheckMs = millis();
    if (!radioReady && radioCheckMs - lastRadioAttempt >= RADIO_RETRY_INTERVAL_MS) {
        lastRadioAttempt = radioCheckMs;
        const int state = startRadio();
        radioReady = state == RADIOLIB_ERR_NONE;
        if (radioReady) {
            Serial.println("Listening on 915 MHz LoRa.");
        } else {
            logError(ErrorCode::Radio, "LORA_START_FAILED", state);
        }
    }
    queueTelemetrySummaryWhenDue(millis());
    if (radioReady && packetReceived) {
        receivePacket();
    }

    const uint32_t now = millis();
    static uint32_t lastDisplayUpdate = 0;
    static uint32_t lastPageSwitch = 0;
    static uint8_t displayPage = 0;
    if (now - lastPageSwitch >= DISPLAY_PAGE_INTERVAL_MS) {
        lastPageSwitch = now;
        displayPage = (displayPage + 1) % 3;
    }
    if (displayReady && now - lastDisplayUpdate >= DISPLAY_REFRESH_INTERVAL_MS) {
        lastDisplayUpdate = now;
        GroundStatus status;
        status.radio = radioReady ? "915 MHz RX" : "radio error";
        status.cloud = cloudStatusText();
        status.received = linkStats.received();
        status.rejected = linkStats.rejected;
        status.unknown = linkStats.unknown;
        status.hasSession = linkStats.has_session;
        status.lastSeq = linkStats.last_seq;
        status.lost = linkStats.lost;
        status.dropped = dropped;
        status.heldBack = heldBackCount.load();
        status.rssi = lastRssi;
        status.snr = lastSnr;
        status.quotaCount = quotaCountView.load();
        status.quotaLimit = QUOTA_DAILY_LIMIT;
        status.quotaState = quotaStateView.load();
        status.hasLastPosition = hasLastPosition;
        status.lastPosition = lastPosition;
        status.positionHeardAgoSec = hasLastPosition ? (now - lastPositionMs) / 1000U : 0U;
        status.hasTelemetry = latestTelemetry.kind == hab::FrameKind::Telemetry;
        status.telemetry = latestTelemetry.telemetry;
        status.telemetryHeardAgoSec = status.hasTelemetry ? (now - lastTelemetryMs) / 1000U : 0U;
        status.page = displayPage;
        showGroundStatus(status);
    }
    delay(2);
}
