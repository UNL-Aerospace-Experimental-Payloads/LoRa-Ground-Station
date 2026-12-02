#pragma once

#include <Arduino.h>
#include "hab_frame.h"

struct GroundStatus {
    const char* radio = "";
    const char* cloud = "";

    uint32_t received = 0;
    uint32_t rejected = 0;
    uint32_t unknown = 0;
    bool hasSession = false;
    uint32_t lastSeq = 0;
    uint32_t lost = 0;
    uint32_t dropped = 0;
    uint32_t heldBack = 0;
    float rssi = 0.0f;
    float snr = 0.0f;

    uint32_t quotaCount = 0;
    uint32_t quotaLimit = hab::DEFAULT_QUOTA_DAILY_LIMIT;
    hab::QuotaState quotaState = hab::QuotaState::Normal;

    bool hasLastPosition = false;
    hab::PositionPayload lastPosition{};
    uint32_t positionHeardAgoSec = 0;

    bool hasTelemetry = false;
    hab::TelemetryLayout1 telemetry{};
    uint32_t telemetryHeardAgoSec = 0;

    uint8_t page = 0;
};

bool beginGroundDisplay();
void showGroundStatus(const GroundStatus& status);
