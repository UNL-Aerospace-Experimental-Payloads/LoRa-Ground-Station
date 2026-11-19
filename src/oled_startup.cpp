/*==========================================================
 Purpose: Display team name on the Heltec V4 OLED
 File: oled_startup.cpp
 Author: Telemetry Titans
 Copyright (c) 2026 Telemetry Titans - CSCE 438 IoT
==========================================================*/

#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

/*---------------- CONFIGURATION ----------------*/

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDRESS 0x3C

#define OLED_SDA 17
#define OLED_SCL 18
#define OLED_RST 21
#define VEXT_CTRL 36

#define LED_PIN 35 // White user LED

Adafruit_SSD1306 display(
    SCREEN_WIDTH,
    SCREEN_HEIGHT,
    &Wire,
    -1
);

/*---------------- FUNCTIONS ----------------*/

void setup() {
    Serial.begin(115200);
    pinMode(LED_PIN, OUTPUT);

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
        return;
    }
    Wire.beginTransmission(OLED_ADDRESS);
    if (Wire.endTransmission() != 0) {
        Serial.println("OLED did not respond at address 0x3C");
        return;
    }

    // Reset and I2C setup were performed above.
    if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS, false, false)) {
        Serial.println("OLED buffer allocation failed");
        return;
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

    Serial.println("Telemetry Titans OLED ready");
}

void loop() {
  digitalWrite(LED_PIN, HIGH);
  Serial.println("LED on");
  delay(500);
  digitalWrite(LED_PIN, LOW);
  Serial.println("LED off");
  delay(500);
}
