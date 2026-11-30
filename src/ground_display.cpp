#include "ground_display.h"

#include <Wire.h>
#include <Adafruit_SSD1306.h>

namespace {
Adafruit_SSD1306 display(128, 64, &Wire, -1);
constexpr uint8_t OLED_ADDRESS = 0x3C;
constexpr uint8_t OLED_SDA = 17;
constexpr uint8_t OLED_SCL = 18;
constexpr uint8_t OLED_RST = 21;
constexpr uint8_t VEXT_CTRL = 36;
}

bool beginGroundDisplay() {
    // Enable external peripheral power
    pinMode(VEXT_CTRL, OUTPUT);
    digitalWrite(VEXT_CTRL, LOW);
    delay(100);

    // Reset OLED
    pinMode(OLED_RST, OUTPUT);
    digitalWrite(OLED_RST, LOW);
    delay(20);
    digitalWrite(OLED_RST, HIGH);
    delay(100);

    // Use the Heltec's I2C pins and check that the OLED responds.
    if (!Wire.begin(OLED_SDA, OLED_SCL)) {
        Serial.println("OLED I2C initialization failed");
        return false;
    }
    Wire.beginTransmission(OLED_ADDRESS);
    if (Wire.endTransmission() != 0) {
        Serial.println("OLED did not respond at address 0x3C");
        return false;
    }

    // Reset and I2C setup were performed above.
    if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS, false, false)) {
        Serial.println("OLED buffer allocation failed");
        return false;
    }

    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);

    // Team name
    display.setTextSize(2);
    display.setCursor(10, 5);
    display.println("TELEMETRY");

    display.setCursor(28, 25);
    display.println("TITANS");

    // Separator
    display.drawLine(5, 47, 123, 47,
                     SSD1306_WHITE);

    // Project identifier
    display.setTextSize(1);
    display.setCursor(10, 53);
    display.println("HAB GROUND STATION");

    // Push buffer to OLED
    display.display();

    return true;
}

void showGroundStatus(const char* radio, const char* cloud, uint32_t received,
                      uint32_t rejected, uint32_t dropped, float rssi, float snr) {
    display.clearDisplay();
    display.setCursor(0, 0);
    display.setTextWrap(false);
    display.println("TELEMETRY TITANS");
    display.printf("LoRa: %s\n", radio);
    display.printf("Azure: %s\n", cloud);
    display.printf("RX %lu  Bad %lu\n", static_cast<unsigned long>(received),
                   static_cast<unsigned long>(rejected));
    display.printf("Queue drops: %lu\n", static_cast<unsigned long>(dropped));
    if (received) {
        display.printf("RSSI %.0f dBm\nSNR %.1f dB", rssi, snr);
    }
    display.display();
}
