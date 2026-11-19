#pragma once

#include <Arduino.h>

bool beginGroundDisplay();
void showGroundStatus(const char* radio, const char* cloud, uint32_t received,
                      uint32_t rejected, uint32_t dropped, float rssi, float snr);
