/**
 * Sistema de monitoreo de calidad del agua — Iteración III 2026-2.
 * Base: Daniel Acosta y Santiago Erazo (2025).
 * Rediseño: Angelica Dayanna Benavides Ossa y Paola Andrea Ladino Valbuena.
 * Firmware para ESP32-S2 y hardware dividido; sin microSD.
 */
#include <Arduino.h>
#include <esp_attr.h>
#include <initializer_list>
#include <time.h>
#include <stdlib.h>
#include <math.h>
#include <WiFi.h>
#include "WatchDogManager.h"
#include "RTCMemory.h"
#include "DeepSleepManager.h"
#include "Temperatura.h"
#include "TDS.h"
#include "WifiManager.h"
#include "RTC.h"
#include "pH.h"
#include "CalibrationManager.h"
#include "CyclePolicy.h"
#if __has_include("NetworkConfig.h")
#include "NetworkConfig.h"
#else
#include "NetworkConfig.example.h"
#endif

namespace {
constexpr uint8_t SENS_EN = 4;
constexpr uint8_t BATTERY_ADC = 6;
constexpr uint8_t TURBIDITY_RX = 5;
constexpr uint8_t TURBIDITY_TX = 21;
constexpr uint8_t TEMPERATURE_PIN = 17;
constexpr uint8_t TDS_PIN = 7;
constexpr uint8_t PH_PIN = 1;
constexpr uint8_t RTC_SDA = 8;
constexpr uint8_t RTC_SCL = 9;
constexpr uint32_t SENSOR_WARMUP_MS = 1500;
RTC_DATA_ATTR uint32_t secondsSinceWiFi = 0;

void releaseSensorPins() {
    Serial1.end();
    for (uint8_t pin : {TEMPERATURE_PIN, TDS_PIN, PH_PIN, TURBIDITY_RX, TURBIDITY_TX}) {
        pinMode(pin, INPUT); // Sin pull-up interno hacia los dominios apagados.
    }
    digitalWrite(SENS_EN, LOW);
}

float readBattery() {
    analogReadResolution(12);
    analogSetPinAttenuation(BATTERY_ADC, ADC_11db);
    // El divisor de alta impedancia requiere el capacitor del esquemático.
    // 100 ms da margen de establecimiento nominal; verificar con la PCB real.
    delay(100);
    (void)analogReadMilliVolts(BATTERY_ADC);
    uint32_t sum = 0;
    for (unsigned i = 0; i < 16; ++i) {
        sum += analogReadMilliVolts(BATTERY_ADC);
        delay(2);
    }
    return CyclePolicy::batteryVolts(sum / 16.0f);
}
bool readTurbidity(uint8_t& raw) {
    while (Serial1.available()) Serial1.read();
    const uint8_t request[] = {0x18, 0x05, 0x00, 0x01, 0x0D};
    Serial1.write(request, sizeof(request));
    uint8_t frame[5] = {};
    size_t count = 0;
    const uint32_t start = millis();
    while (millis() - start < 1500) {
        if (!Serial1.available()) { delay(1); continue; }
        const uint8_t byte = static_cast<uint8_t>(Serial1.read());
        if (count == 0 && byte != 0x18) continue;
        frame[count++] = byte;
        if (count == sizeof(frame)) {
            if (CyclePolicy::decodeTurbidity(frame, raw)) return true;
            count = 0;
        }
    }
    return false;
}
}

WatchdogManager watchdog(true);
RTCMemoryManager rtcMemory(true);
DeepSleepManager deepSleep(CyclePolicy::NORMAL_SECONDS, 1, true);
WiFiManager wifiManager(true);
MAX31328RTC rtcExterno;
CalibrationManager calibManager(true);

const WiFiManager::wifi_config_t WIFI_CONFIG = {
    .ssid = WATER_WIFI_SSID,
    .password = WATER_WIFI_PASSWORD,
    .server_ip = WATER_SERVER_HOST,
    .server_port = WATER_SERVER_PORT,
    .connect_timeout_ms = 15000,
    .websocket_timeout_ms = 10000,
    .max_retry_attempts = 2
};

void setup() {
    // Mantener ambos interruptores de alimentación en OFF desde el arranque.
    pinMode(SENS_EN, OUTPUT);
    digitalWrite(SENS_EN, LOW);
    setCpuFrequencyMhz(80);
    // El RTC guarda hora civil de Colombia; mktime devuelve epoch UTC.
    setenv("TZ", "COT5", 1);
    tzset();
    Serial.begin(115200);
    WiFi.mode(WIFI_OFF);
    watchdog.begin();
    deepSleep.begin();
    rtcMemory.begin();
    if (!rtcMemory.validateIntegrity()) rtcMemory.initialize();
    calibManager.begin();
    watchdog.feedWatchdog();

    const float battery = readBattery();
    Serial.printf("VBAT estimada: %.3f V\n", battery);
    // Fail-safe ante ADC abierto/desconectado o resultado fuera del rango plausible.
    const bool batteryValid = isfinite(battery) && battery >= 2.0f && battery <= 9.0f;
    const bool canMeasure = batteryValid && battery >= CyclePolicy::STOP_BATTERY;
    const bool canTransmit = batteryValid && battery >= CyclePolicy::LOW_BATTERY;
    const uint32_t period = canTransmit ? CyclePolicy::NORMAL_SECONDS : CyclePolicy::LOW_SECONDS;
    const bool rtcAvailable = canMeasure && rtcExterno.begin(RTC_SDA, RTC_SCL);
    watchdog.feedWatchdog();

    if (canMeasure) {
        digitalWrite(SENS_EN, HIGH);
        const uint32_t railStart = millis();
        // UART se habilita únicamente con adaptadores de nivel alimentados.
        Serial1.begin(9600, SERIAL_8N1, TURBIDITY_RX, TURBIDITY_TX);
        const auto errorLogger = [](int code, int severity, uint32_t context) {
            watchdog.logError(static_cast<WatchdogManager::error_code_t>(code),
                              static_cast<WatchdogManager::error_severity_t>(severity), context);
        };
        TemperatureSensor::setErrorLogger(errorLogger);
        TDSSensor::setErrorLogger(errorLogger);
        pHSensor::setErrorLogger(errorLogger);
        const bool tempReady = TemperatureSensor::initialize(TEMPERATURE_PIN);
        const bool tdsReady = TDSSensor::initialize(TDS_PIN);
        const bool phReady = pHSensor::initialize(PH_PIN);
        calibManager.applyToSensors();
        while (millis() - railStart < SENSOR_WARMUP_MS) {
            watchdog.feedWatchdog();
            delay(10);
        }

        TemperatureReading temp{};
        TDSReading tds{};
        pHReading ph{};
        uint8_t raw = 0;
        if (tempReady) temp = TemperatureSensor::takeReadingWithTimeout();
        watchdog.feedWatchdog();
        // No inventar temperatura para compensar los dos sensores.
        if (temp.valid && tdsReady) tds = TDSSensor::takeReadingWithTimeout(temp.temperature);
        watchdog.feedWatchdog();
        if (temp.valid && phReady) ph = pHSensor::takeReadingWithTimeout(temp.temperature);
        watchdog.feedWatchdog();
        const bool turbidityValid = readTurbidity(raw);
        releaseSensorPins();

        if (temp.valid && tds.valid && ph.valid && turbidityValid) {
            auto reading = rtcMemory.createFullReading(temp.temperature, ph.ph_value, raw,
                tds.tds_value, tds.ec_value, 0);
            // hora desconocida = 0, jamás millis() como fecha Unix.
            reading.rtc_timestamp = rtcAvailable && !rtcExterno.hasLostTime()
                ? rtcExterno.getUnixTimestamp() : 0;
            if (reading.rtc_timestamp < 1609459200u) reading.rtc_timestamp = 0;
            if (rtcMemory.storeReading(reading)) {
                watchdog.recordSuccess();
                Serial.printf("Registro guardado; turbidity_raw=%u (sin NTU)\n", raw);
            } else {
                watchdog.logError(WatchdogManager::ERROR_RTC_WRITE_FAIL,
                                  WatchdogManager::SEVERITY_WARNING, 0);
            }
        } else {
            watchdog.logError(WatchdogManager::ERROR_SENSOR_INVALID_READING,
                              WatchdogManager::SEVERITY_WARNING, 0);
            watchdog.recordFailure();
            Serial.println("Adquisición incompleta; no se registra una fila falsa.");
        }
    } else {
        Serial.println("Medición omitida: batería baja o sin lectura fiable.");
        releaseSensorPins();
    }

    const bool configured = WIFI_CONFIG.ssid[0] && WIFI_CONFIG.server_ip[0];
    const bool clockInvalid = rtcAvailable &&
        (rtcExterno.hasLostTime() || rtcExterno.getUnixTimestamp() < 1609459200u);
    // Intento diario, contado por tiempo de ciclos (no por lecturas válidas).
    // Si no hay hora al arrancar, se permite un intento inicial para sincronizar.
    if (canTransmit && configured &&
        (secondsSinceWiFi >= CyclePolicy::DAY_SECONDS ||
         (clockInvalid && secondsSinceWiFi == 0))) {
        wifiManager.begin(WIFI_CONFIG);
        wifiManager.setManagers(&rtcMemory, &watchdog);
        wifiManager.setCalibrationManager(&calibManager);
        wifiManager.setManualMode(false);
        wifiManager.transmitData(160);
        secondsSinceWiFi = 0;
    }
    watchdog.feedWatchdog();
    // Saturación para conservar el intento pendiente durante periodos de batería baja.
    secondsSinceWiFi = secondsSinceWiFi >= CyclePolicy::DAY_SECONDS - period
        ? CyclePolicy::DAY_SECONDS : secondsSinceWiFi + period;
    WiFi.mode(WIFI_OFF);
    Serial.flush();
    deepSleep.goToSleepFor(CyclePolicy::sleepSeconds(period, millis()), false);
}
void loop() {
    // No debe retornar de deep sleep.
    delay(1000);
    ESP.restart();
}
