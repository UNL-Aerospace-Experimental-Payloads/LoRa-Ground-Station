#include <Arduino.h>
#include <ArduinoJson.h>
#include <RadioLib.h>
#include <SPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <mbedtls/base64.h>
#include <mbedtls/md.h>
#include <time.h>

#ifndef WIFI_SSID
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#endif

#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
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
constexpr float LORA_BANDWIDTH_KHZ = 125.0;
constexpr uint8_t LORA_SPREADING_FACTOR = 9;
constexpr uint8_t LORA_CODING_RATE = 7;
constexpr uint8_t LORA_SYNC_WORD = 0x12;
constexpr uint8_t MAX_PACKET_BYTES = 255;
constexpr size_t MQTT_BUFFER_BYTES = 768;
constexpr size_t TELEMETRY_BUFFER_BYTES = 512;
constexpr size_t QUEUE_CAPACITY = 8;
constexpr uint32_t SAS_LIFETIME_SECONDS = 3600;
constexpr uint32_t SAS_REFRESH_SECONDS = 3000;

// Heltec WiFi LoRa 32 V4 integrated SX1262 pinout.
SX1262 radio = new Module(8, 14, 12, 13);
WiFiClientSecure tlsClient;
PubSubClient mqttClient(tlsClient);

volatile bool packetReceived = false;
uint32_t lastMqttAttempt = 0;
uint32_t sasIssuedAt = 0;

struct QueuedTelemetry {
    char json[TELEMETRY_BUFFER_BYTES];
};

QueuedTelemetry telemetryQueue[QUEUE_CAPACITY];
size_t queueHead = 0;
size_t queueSize = 0;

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

bool createSasToken(String& token) {
    const uint32_t now = static_cast<uint32_t>(time(nullptr));
    if (now < 1700000000U) {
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
    const mbedtls_md_info_t* mdInfo = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    const int hmacResult = mbedtls_md_hmac(
        mdInfo, key, keyLength,
        reinterpret_cast<const unsigned char*>(stringToSign.c_str()),
        stringToSign.length(), digest);
    memset(key, 0, sizeof(key));
    if (hmacResult != 0) {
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

bool enqueueTelemetry(const char* json) {
    if (queueSize == QUEUE_CAPACITY) {
        Serial.println("Telemetry queue full; dropping packet.");
        return false;
    }
    const size_t tail = (queueHead + queueSize) % QUEUE_CAPACITY;
    strlcpy(telemetryQueue[tail].json, json, sizeof(telemetryQueue[tail].json));
    ++queueSize;
    return true;
}

void flushTelemetryQueue() {
    while (mqttClient.connected() && queueSize > 0) {
        if (!mqttClient.publish(
                (String("devices/") + IOTHUB_DEVICE_ID +
                 "/messages/events/$.ct=application%2Fjson&$.ce=utf-8").c_str(),
                telemetryQueue[queueHead].json)) {
            Serial.println("Azure publish failed; retaining telemetry for retry.");
            return;
        }
        Serial.print("Forwarded telemetry: ");
        Serial.println(telemetryQueue[queueHead].json);
        queueHead = (queueHead + 1) % QUEUE_CAPACITY;
        --queueSize;
    }
}

void receivePacket() {
    packetReceived = false;
    char payload[MAX_PACKET_BYTES + 1] = {};
    const size_t packetLength = radio.getPacketLength();
    int state = RADIOLIB_ERR_NONE;
    if (packetLength == 0 || packetLength > MAX_PACKET_BYTES) {
        Serial.println("Rejected empty or oversized LoRa packet.");
    } else {
        state = radio.readData(
            reinterpret_cast<uint8_t*>(payload), packetLength);
        if (state != RADIOLIB_ERR_NONE) {
            Serial.printf("LoRa read failed: %d\n", state);
        } else {
            payload[packetLength] = '\0';
            JsonDocument doc;
            const DeserializationError error = deserializeJson(doc, payload, packetLength);
            if (error || !doc.is<JsonObject>()) {
                Serial.println("Rejected LoRa packet: expected a JSON object.");
            } else {
                doc["source"] = "hab";
                doc["rssi"] = radio.getRSSI();
                doc["snr"] = radio.getSNR();
                char telemetry[TELEMETRY_BUFFER_BYTES];
                const size_t jsonLength = serializeJson(doc, telemetry, sizeof(telemetry));
                if (jsonLength == 0 || jsonLength >= sizeof(telemetry)) {
                    Serial.println("Rejected LoRa packet: JSON exceeds forwarding buffer.");
                } else {
                    enqueueTelemetry(telemetry);
                }
            }
        }
    }

    const int restartState = radio.startReceive();
    if (restartState != RADIOLIB_ERR_NONE) {
        Serial.printf("Could not restart LoRa receive: %d\n", restartState);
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

    if (WiFi.status() != WL_CONNECTED ||
        millis() - lastMqttAttempt < 5000 ||
        !IOTHUB_HOSTNAME[0] || !IOTHUB_DEVICE_KEY[0]) {
        return;
    }
    lastMqttAttempt = millis();

    String sasToken;
    if (!createSasToken(sasToken)) {
        return;
    }

    const String username = String(IOTHUB_HOSTNAME) + "/" +
                            IOTHUB_DEVICE_ID + "/?api-version=2021-04-12";
    Serial.println("Connecting to Azure IoT Hub...");
    if (!mqttClient.connect(IOTHUB_DEVICE_ID, username.c_str(), sasToken.c_str())) {
        Serial.printf("Azure MQTT connection failed, state=%d\n", mqttClient.state());
        return;
    }
    Serial.println("Connected to Azure IoT Hub.");
    flushTelemetryQueue();
}

}  // namespace

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\nTelemetry Titans LoRa receiver starting.");

    if (!WIFI_SSID[0] || !IOTHUB_HOSTNAME[0] || !IOTHUB_DEVICE_KEY[0]) {
        Serial.println("Configure .env or include/secrets.h to enable Wi-Fi and Azure forwarding.");
    } else {
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        configTime(0, 0, "pool.ntp.org", "time.nist.gov");
    }

    SPI.begin(9, 11, 10, 8);
    int state = radio.begin(
        LORA_FREQUENCY_MHZ, LORA_BANDWIDTH_KHZ, LORA_SPREADING_FACTOR,
        LORA_CODING_RATE, LORA_SYNC_WORD, 14, 8, 1.8);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("LoRa radio initialization failed: %d\n", state);
        while (true) {
            delay(1000);
        }
    }
    state = radio.setDio2AsRfSwitch(true);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("Could not configure DIO2 as RF switch: %d\n", state);
    }
    state = radio.setCRC(2);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("Could not enable LoRa packet CRC: %d\n", state);
        while (true) {
            delay(1000);
        }
    }
    radio.setDio1Action(onLoRaPacket);
    state = radio.startReceive();
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("Could not start LoRa receiver: %d\n", state);
        while (true) {
            delay(1000);
        }
    }

    tlsClient.setCACert(AZURE_ROOT_CA);
    mqttClient.setServer(IOTHUB_HOSTNAME, 8883);
    mqttClient.setBufferSize(MQTT_BUFFER_BYTES);
    mqttClient.setKeepAlive(60);
    mqttClient.setSocketTimeout(5);
    Serial.println("Listening on 915 MHz LoRa.");
}

void loop() {
    if (packetReceived) {
        receivePacket();
    }

    if (WiFi.status() == WL_CONNECTED) {
        connectToAzureWhenReady();
        mqttClient.loop();
        flushTelemetryQueue();
    }
    delay(2);
}
