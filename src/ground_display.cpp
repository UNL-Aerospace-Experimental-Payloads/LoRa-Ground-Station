#include "ground_display.h"

#include <Wire.h>
#include <Adafruit_SSD1306.h>
#include <cmath>

namespace {
Adafruit_SSD1306 display(128, 64, &Wire, -1);
constexpr uint8_t OLED_ADDRESS = 0x3C;
constexpr uint8_t OLED_SDA = 17;
constexpr uint8_t OLED_SCL = 18;
constexpr uint8_t OLED_RST = 21;
constexpr uint8_t VEXT_CTRL = 36;
constexpr uint32_t TELEMETRY_STALE_SEC = 6;
constexpr uint32_t POSITION_STALE_SEC = 30;

void drawLinkPage(const GroundStatus& status) {
    display.println("TELEMETRY TITANS 1/3");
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
    display.println("HAB POSITION     2/3");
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
        display.println(status.positionHeardAgoSec >= POSITION_STALE_SEC ? "STATUS: STALE FIX"
                                                                        : "STATUS: CURRENT");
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

void drawAxes(const float (&values)[3], double scale, int decimals) {
    for (float value : values) {
        if (std::isfinite(value)) {
            display.printf("%7.*f", decimals, static_cast<double>(value) * scale);
        } else {
            display.print("     --");
        }
    }
    display.println();
}

void drawSensorsPage(const GroundStatus& status) {
    display.println("HAB SENSORS      3/3");
    if (!status.hasTelemetry) {
        display.println("NO DATA");
        return;
    }

    const hab::TelemetryLayout1& telemetry = status.telemetry;
    display.printf("%s %lus ago\n",
                   status.telemetryHeardAgoSec >= TELEMETRY_STALE_SEC ? "STALE" : "Heard",
                   static_cast<unsigned long>(status.telemetryHeardAgoSec));
    display.printf("Temp %.2f C\n", telemetry.temp_c_x100 / 100.0);
    if (std::isfinite(telemetry.pressure_pa) && telemetry.pressure_pa > 0) {
        display.printf("Pres %.1f hPa\n", telemetry.pressure_pa / 100.0);
    } else {
        display.println("Pres -- hPa");
    }
    display.println("Accel XYZ m/s2");
    drawAxes(telemetry.accel_mps2, 1.0, 1);
    display.println("Mag XYZ uT");
    drawAxes(telemetry.mag_t, 1e6, 1);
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
    } else if (status.page == 2) {
        drawSensorsPage(status);
    } else {
        drawLinkPage(status);
    }
    display.display();
}
