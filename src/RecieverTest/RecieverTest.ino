#include <RadioLib.h>
#include <hal/Arduino/ArduinoHal.h>

class RadioSoftwareSpi : public ArduinoHal {
 public:
  int16_t spiBegin() override {
    ::pinMode(clockPin, OUTPUT);
    ::digitalWrite(clockPin, LOW);
    ::pinMode(mosiPin, OUTPUT);
    ::pinMode(misoPin, INPUT);
    return RADIOLIB_ERR_NONE;
  }

  void spiBeginTransaction() override {}
  void spiEndTransaction() override {}
  int16_t spiEnd() override { return RADIOLIB_ERR_NONE; }

  int16_t spiTransfer(uint8_t* out, size_t count, uint8_t* in) override {
    for (size_t i = 0; i < count; ++i) {
      uint8_t received = 0;
      for (uint8_t mask = 0x80; mask != 0; mask >>= 1) {
        ::digitalWrite(mosiPin, (out[i] & mask) ? HIGH : LOW);
        ::delayMicroseconds(1);
        ::digitalWrite(clockPin, HIGH);
        ::delayMicroseconds(1);
        received = (received << 1) | (::digitalRead(misoPin) == HIGH);
        ::digitalWrite(clockPin, LOW);
      }
      in[i] = received;
    }
    return RADIOLIB_ERR_NONE;
  }

 private:
  static constexpr int clockPin = 24;
  static constexpr int mosiPin = 11;
  static constexpr int misoPin = 12;
};

RadioSoftwareSpi radioSpi;
SX1276 radio = new Module(&radioSpi, 10, 25, 9, RADIOLIB_NC);
bool ready = false;

void setup() {
  Serial.begin(115200);
  const unsigned long start = millis();
while (!Serial && millis() - start < 15000) {
  delay(10);
}
Serial.println("Teensy sketch started");
  ConfigLoRa_t config{};
config.frequency = 915000000;  // 915 MHz
config.bandwidth = 125000;     // 125 kHz
config.spreadingFactor = 9;
config.codingRate = 7;        // 4/7
config.syncWord = 0x12;
config.power = 5;             // dBm
config.preambleLength = 8;

int16_t state = radio.begin(config);
  if (state == RADIOLIB_ERR_NONE) {
    state = radio.setCRC(true);
  }
  ready = state == RADIOLIB_ERR_NONE;
  Serial.printf("Radio setup status: %d\n", state);
}

void loop() {
  static unsigned seq = 1;
  if (!ready || seq > 10) {
    delay(1000);
    return;
  }

  char packet[128];
  snprintf(packet, sizeof(packet),
           "{\"session_id\":\"gs-bench-01\",\"seq\":%u,"
           "\"lat\":40.82,\"lon\":-96.70,\"alt_m\":1200.5}",
           seq);

  const int16_t state = radio.transmit(packet);
  Serial.printf("TX seq=%u status=%d\n", seq, state);
  ++seq;
  delay(2000);
}