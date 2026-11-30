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

void drawLinkPage(const GroundStatus& status) {
    display.println("TELEMETRY TITANS 1/2");
    display.printf("LoRa: %s\n", status.radio);
    display.printf("Azure: %s\n", status.cloud);
    display.printf("RX %lu Bad %lu Unk %lu\n",
                   static_cast<unsigned long>(status.received),
                   static_cast<unsigned long>(status.rejected),
                   static_cast<unsigned long>(status.unknown));
    if (status.hasSession) {
        display.printf("Seq %lu Lost %lu\n",
                       static_cast<unsigned long>(status.lastSeq),
                       static_cast<unsigned long>(status.lost));
    } else {
        display.println("Seq -- Lost 0");
    }
    if (status.received > 0) {
        display.printf("RSSI %.0f SNR %.1f\n", status.rssi, status.snr);
    } else {
        display.println("RSSI -- SNR --");
    }

    switch (status.quotaState) {
        case hab::QuotaState::Normal:
            display.printf("IoT %lu/%lu\n",
                           static_cast<unsigned long>(status.quotaCount),
                           static_cast<unsigned long>(status.quotaLimit));
            break;
        case hab::QuotaState::PositionOnly:
            display.println("IoT POS ONLY");
            break;
        case hab::QuotaState::Stopped:
            display.println("IoT QUOTA");
            break;
    }

    display.printf("Drop %lu Held %lu",
                   static_cast<unsigned long>(status.dropped),
                   static_cast<unsigned long>(status.heldBack));
}

void drawPositionPage(const GroundStatus& status) {
    display.println("HAB POSITION     2/2");
    if (!status.hasLastPosition) {
        display.println();
        display.println("no position yet");
        return;
    }

    const hab::PositionPayload& pos = status.lastPosition;
    const hab::PositionState posState = pos.state();
    if (posState == hab::PositionState::None) {
        display.println("NO GPS FIX");
        display.printf("Fix %u  Sats %u\n", pos.fix_type, pos.sats);
        display.printf("Heard %lus ago", static_cast<unsigned long>(status.positionHeardAgoSec));
        return;
    }

    if (posState == hab::PositionState::Current) {
        display.println("STATUS: CURRENT");
    } else if (pos.age_s == hab::POS_AGE_UNKNOWN) {
        display.println("LAST (age ?)");
    } else {
        const unsigned long ageSec =
            static_cast<unsigned long>(pos.age_s) + status.positionHeardAgoSec;
        display.printf("LAST (%lus old)\n", ageSec);
    }

    display.printf("Lat: %.5f\n", static_cast<double>(pos.lat_e7) / 1e7);
    display.printf("Lon: %.5f\n", static_cast<double>(pos.lon_e7) / 1e7);
    display.printf("Alt: %.1f m\n", static_cast<double>(pos.alt_mm) / 1000.0);
    display.printf("Fix %u  Sats %u\n", pos.fix_type, pos.sats);
    display.printf("Heard %lus ago", static_cast<unsigned long>(status.positionHeardAgoSec));
}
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

void showGroundStatus(const GroundStatus& status) {
    display.clearDisplay();
    display.setCursor(0, 0);
    display.setTextSize(1);
    display.setTextWrap(false);
    if (status.page == 1) {
        drawPositionPage(status);
    } else {
        drawLinkPage(status);
    }
    display.display();
}
