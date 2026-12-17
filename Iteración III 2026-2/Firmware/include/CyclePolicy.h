#pragma once
#include <stdint.h>
namespace CyclePolicy {
constexpr uint32_t NORMAL_SECONDS = 3600;
constexpr uint32_t LOW_SECONDS = 7200;
constexpr uint32_t DAY_SECONDS = 86400;
constexpr float LOW_BATTERY = 6.6f;
constexpr float STOP_BATTERY = 6.4f;
constexpr float BATTERY_RATIO = 1330.0f / 330.0f;
inline float batteryVolts(float adcMillivolts) {
    return adcMillivolts * 0.001f * BATTERY_RATIO;
}
inline uint32_t sleepSeconds(uint32_t periodSeconds, uint32_t elapsedMs) {
    const uint32_t elapsedSeconds = (elapsedMs + 999u) / 1000u;
    return elapsedSeconds < periodSeconds ? periodSeconds - elapsedSeconds : 1u;
}
inline bool decodeTurbidity(const uint8_t* frame, uint8_t& raw) {
    // DFRobot SEN0554: orden de lectura de índice 0–255, marco de cinco bytes.
    if (frame[0] != 0x18 || frame[1] != 0x05 ||
        (frame[2] != 0x00 && frame[2] != 0xAA) || frame[4] != 0x0D) return false;
    raw = frame[3];
    return true;
}
}
