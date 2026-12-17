/**
 * @file WifiManager.cpp
 * @brief Implementación del gestor de WiFi y WebSocket para ESP32
 * @details Este archivo contiene la lógica completa para gestión de conexiones WiFi,
 *          comunicación WebSocket con servidor remoto, envío de datos de sensores en
 *          formato JSON, y dos modos de operación: automático (envío inmediato) y
 *          manual (espera solicitud del servidor). Integrado con RTCMemory para
 *          acceso a datos almacenados y WatchdogManager para monitoreo de salud.
 * @author Daniel Acosta - Santiago Erazo
 * @date 01/10/2025
 * @version 1.0
 */

#include "WifiManager.h"
#include <stdarg.h>
#include <time.h>
#include <esp_attr.h>
#if __has_include("NetworkConfig.h")
#include "NetworkConfig.h"
#else
#include "NetworkConfig.example.h"
#endif
RTC_DATA_ATTR static uint8_t savedBssid[6] = {};
RTC_DATA_ATTR static int32_t savedChannel = 0;
RTC_DATA_ATTR static uint32_t lastNtpSync = 0;

extern MAX31328RTC rtcExterno;
// Añadir variable para modo manual

/**
 * @var manual_download_mode
 * @brief Bandera global para modo de operación manual
 * @details true: Modo manual (espera solicitud del servidor antes de enviar)
 *          false: Modo automático (envía datos inmediatamente al conectar)
 * @note Variable estática de archivo para evitar contaminación de namespace global.
 */
static bool manual_download_mode = true;  

// Variable estática para acceso desde callback

/**
 * @var WiFiManager::_instance
 * @brief Puntero estático a la instancia del WiFiManager para callback WebSocket
 * @details Necesario porque la librería WebSocketsClient requiere callback estático,
 *          pero necesitamos acceder a métodos de instancia. Patrón Singleton.
 */
WiFiManager* WiFiManager::_instance = nullptr;

/**
 * @brief Constructor de WiFiManager
 * @param enableSerial Habilitar salida por Serial (default: true)
 * @note Constructor no inicializa WiFi hardware. Llamar begin() en setup().
 * @note Configura _instance estática para callback WebSocket.
 */
WiFiManager::WiFiManager(bool enableSerial) 
    : _enableSerialOutput(enableSerial), _currentStatus(WIFI_DISCONNECTED),
    _wifiInitialized(false), _websocketConnected(false), _connectionStartTime(0),
    _totalDataSent(0), _lastErrorCode(0), _logCallback(nullptr), 
    _errorCallback(nullptr), _statusCallback(nullptr), _rtcMemory(nullptr),
    _watchdog(nullptr), _calibrationManager(nullptr), _dataTransmissionComplete(false) {
    
    // Configurar instancia estática para callback
    _instance = this;
}

/**
 * @brief Inicializa el WiFiManager con configuración WiFi y WebSocket
 * @param config Estructura con SSID, password, servidor, puertos y timeouts
 * @details Proceso:
 *          1. Guarda configuración en _config
 *          2. Inicializa Serial si está habilitado
 *          3. Imprime parámetros de configuración
 *          4. Configura WiFi en modo Station (WIFI_STA)
 *          5. Configura callback lambda para eventos WebSocket
 *          6. Marca como inicializado
 * @note Debe llamarse una vez en setup() antes de cualquier operación WiFi.
 * @note Modo manual por defecto (ver manual_download_mode).
 */
void WiFiManager::begin(const wifi_config_t &config) {
    _config = config;
    
    if (_enableSerialOutput && !Serial) {
        Serial.begin(115200);
        delay(100);
    }
    
    log("=== WiFi Manager Inicializado (Modo Manual) ===");
    logf("SSID: %s", _config.ssid);
    logf("Servidor: %s:%d", _config.server_ip, _config.server_port);
    logf("Timeout WiFi: %u ms", _config.connect_timeout_ms);
    logf("Timeout WebSocket: %u ms", _config.websocket_timeout_ms);
    log(" Modo descarga: MANUAL (por solicitud)");
    
    // Configurar modo WiFi
    WiFi.mode(WIFI_STA);
    
    // Configurar callback estático para WebSocket
    _webSocket.onEvent([this](WStype_t type, uint8_t* payload, size_t length) {
        this->webSocketEvent(type, payload, length);
    });
    
    _wifiInitialized = true;
    updateStatus(WIFI_DISCONNECTED, "Inicializado correctamente");
}

// Configurar managers
/**
 * @brief Configura referencias a RTCMemoryManager y WatchdogManager
 * @param rtcMemory Puntero a RTCMemoryManager para acceso a datos almacenados
 * @param watchdog Puntero a WatchdogManager para monitoreo de salud y errores
 * @note Método para inyección de dependencias, facilita testing y desacoplamiento.
 * @warning Los punteros deben apuntar a objetos válidos durante vida útil del WiFiManager.
 */
void WiFiManager::setManagers(RTCMemoryManager* rtcMemory, WatchdogManager* watchdog) {
    //metodo para configurar referencias a otros managers dando acceso a rtc y al watchdog
    _rtcMemory = rtcMemory;
    _watchdog = watchdog;
    log(" Referencias a managers configuradas");
}

void WiFiManager::setCalibrationManager(CalibrationManager* calibManager) {
    _calibrationManager = calibManager;
    log("✓ CalibrationManager configurado");
}

// Conectar WiFi
/**
 * @brief Conecta a red WiFi con timeout configurado
 * @return true si conexión exitosa, false si timeout o error
 * @details Proceso:
 *          1. Verifica inicialización previa con begin()
 *          2. Actualiza estado a WIFI_CONNECTING
 *          3. Inicia conexión con WiFi.begin()
 *          4. Espera conexión en bucle con timeout
 *          5. Alimenta watchdog durante espera
 *          6. Imprime progreso cada 2 segundos
 *          7. Al conectar, imprime IP, RSSI y tiempo de conexión
 * @note Función bloqueante hasta conectar o timeout (connect_timeout_ms).
 * @note Si falla, reporta ERROR_WIFI_FAIL al watchdog como warning.
 */
bool WiFiManager::connectWiFi() {
    if (!_wifiInitialized) {
        //aborta la conexión si no se ha inicializado con begin()
        reportError(WatchdogManager::ERROR_WIFI_FAIL, WatchdogManager::SEVERITY_CRITICAL, 1);
        return false;
    }
    
    updateStatus(WIFI_CONNECTING, "Conectando a WiFi...");
    log(" Conectando a WiFi...");
    
    _connectionStartTime = millis(); //guarda instante de conexión
    
    const auto waitForWiFi = [this](uint32_t timeout) {
        const uint32_t start = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - start < timeout) {
            if (_watchdog) _watchdog->feedWatchdog();
            delay(50);
        }
        return WiFi.status() == WL_CONNECTED;
    };
    uint32_t startTime = millis();
    bool connected = false;
    if (savedChannel > 0 && savedChannel <= 14) {
        WiFi.begin(_config.ssid, _config.password, savedChannel, savedBssid, true);
        connected = waitForWiFi(_config.connect_timeout_ms / 2);
        if (!connected) WiFi.disconnect();
    }
    if (!connected) {
        // Red o AP cambiado: búsqueda y DHCP normales. No reutilizar IP sin concesión.
        WiFi.begin(_config.ssid, _config.password);
        connected = waitForWiFi(_config.connect_timeout_ms);
    }
    if (!connected) {
        savedChannel = 0;
        reportError(WatchdogManager::ERROR_WIFI_FAIL, WatchdogManager::SEVERITY_WARNING, millis()-startTime);
        return false;
    }
    savedChannel = WiFi.channel();
    if (WiFi.BSSID()) memcpy(savedBssid, WiFi.BSSID(), sizeof(savedBssid));
    uint32_t connectionTime = millis() - startTime;
    logf(" WiFi conectado en %u ms", connectionTime);
    logf(" IP: %s", WiFi.localIP().toString().c_str());
    logf(" RSSI: %d dBm", WiFi.RSSI());
    
    updateStatus(WIFI_CONNECTED, "WiFi conectado");

    // Mantener el RTC como fuente de hora; resincronizar como máximo semanalmente.
    if (rtcExterno.isPresent()) {
        const uint32_t now = rtcExterno.getUnixTimestamp();
        if (rtcExterno.hasLostTime() || now < 1609459200u ||
            !lastNtpSync || now < lastNtpSync || now - lastNtpSync >= 604800u) {
            if (_watchdog) _watchdog->feedWatchdog();
            // Convención de la versión heredada: reloj de Colombia (UTC-5).
            if (rtcExterno.syncWithNTP("pool.ntp.org", -5)) {
                lastNtpSync = rtcExterno.getUnixTimestamp();
            }
            if (_watchdog) _watchdog->feedWatchdog();
        }
    }
    return true;
}

// Conectar WebSocket
/**
 * @brief Conecta WebSocket al servidor configurado con timeout
 * @return true si conexión exitosa, false si timeout o error
 * @details Proceso:
 *          1. Verifica conexión WiFi activa
 *          2. Actualiza estado a WEBSOCKET_CONNECTING
 *          3. Configura WebSocket con begin() y setReconnectInterval()
 *          4. Espera conexión en bucle con timeout
 *          5. Procesa eventos con _webSocket.loop()
 *          6. Alimenta watchdog durante espera
 *          7. Imprime progreso cada 1 segundo
 * @note Función bloqueante hasta conectar o timeout (websocket_timeout_ms).
 * @note La conexión real se detecta mediante callback webSocketEvent().
 * @note Si falla, reporta ERROR_WIFI_FAIL al watchdog como warning.
 */
bool WiFiManager::connectWebSocket() {
    if (!isWiFiConnected()) {
        //verificca conexión wifi activa
        log(" WiFi no conectado");
        return false;
    }
    
    updateStatus(WEBSOCKET_CONNECTING, "Conectando WebSocket...");
    log(" Conectando WebSocket...");
    
    // Configurar y conectar WebSocket
    _webSocket.begin(_config.server_ip, _config.server_port, "/");
    _webSocket.setReconnectInterval(1000);
    
    // Esperar conexión con timeout
    uint32_t startTime = millis();
    _dataTransmissionComplete = false;
    
    while (!_websocketConnected) {
        //permanece en bucle hasta conectar o timeout usando la bandera _websocketConnected
        //si supera el máximo de espera, aborta y marca error wifi
        //reporta al watchdog
        uint32_t elapsed = millis() - startTime;
        
        if (elapsed > _config.websocket_timeout_ms) {
            logf(" Timeout conectando WebSocket (%u ms)", elapsed);
            updateStatus(WEBSOCKET_ERROR, "Timeout WebSocket");
            reportError(WatchdogManager::ERROR_WIFI_FAIL, WatchdogManager::SEVERITY_WARNING, elapsed);
            return false;
        }
        
        // Procesar eventos WebSocket
        _webSocket.loop();
        
        // Alimentar watchdog
        if (_watchdog) {
            _watchdog->feedWatchdog();
        }
        
        delay(50);
        
        // Log de progreso cada 1 segundo
        if (elapsed % 1000 < 50) {
            logf("⏳ Conectando WebSocket... %u ms", elapsed);
        }
    }
    //luego calcula el tiempo total hasta la conexión
    uint32_t connectionTime = millis() - startTime;
    logf(" WebSocket conectado en %u ms", connectionTime);
    
    updateStatus(WEBSOCKET_CONNECTED, "WebSocket conectado");
    
    return true;
}

// función para esperar solicitud de datos
/**
 * @brief Espera solicitud de descarga de datos del servidor (modo manual)
 * @param timeout_ms Tiempo máximo de espera en milisegundos (default: 60000 = 1 min)
 * @return true si se recibió solicitud "request_all_data", false si timeout
 * @details Proceso:
 *          1. Verifica conexión WebSocket activa
 *          2. Actualiza estado y loguea espera
 *          3. Bucle procesando eventos WebSocket con loop()
 *          4. Busca "request_all_data" en _lastServerResponse
 *          5. Alimenta watchdog durante espera
 *          6. Muestra status cada 5 segundos
 * @note Función bloqueante hasta recibir solicitud o timeout.
 * @note Limpia _lastServerResponse al recibir solicitud.
 * @note Esencial para modo manual (esperar comando del servidor).
 */
bool WiFiManager::waitForDataRequest(uint32_t timeout_ms) {
    if (!isWebSocketConnected()) {
        //confirma conexión websocket activa
        log(" WebSocket no conectado");
        return false;
    }
    
    log(" Esperando solicitud de descarga del servidor...");
    updateStatus(WEBSOCKET_CONNECTED, "Esperando solicitud");
    
    uint32_t startTime = millis();
    bool requestReceived = false;
    
    while (!requestReceived && (millis() - startTime < timeout_ms)) {
        // Procesar eventos WebSocket
        //permanece en bucle hasta recibir solicitud del servidor o timeout
        _webSocket.loop();
        
        // Verificar si recibimos solicitud
        if (_lastServerResponse.indexOf("request_all_data") != -1) {
            log(" ¡Solicitud de datos recibida!");
            requestReceived = true;
            _lastServerResponse = ""; 
            break;
        }
        
        // Alimentar watchdog
        if (_watchdog) {
            _watchdog->feedWatchdog();
        }
        
        delay(100);
        
        // Status cada 5 segundos
        if ((millis() - startTime) % 5000 < 100) {
            logf("⏳ Esperando solicitud... %u s", (millis() - startTime) / 1000);
        }
    }
    
    if (!requestReceived) {
        log(" Timeout esperando solicitud de datos");
        return false;
    }
    
    return true;
}

// Enviar datos con notificación de inicio/fin
/**
 * @brief Envía todos los datos almacenados en RTC Memory al servidor
 * @param maxReadings Número máximo de lecturas a enviar (default: 120)
 * @return true si envío exitoso (total o parcial), false si error crítico
 * @details Proceso completo:
 *          1. Verifica WebSocket conectado y RTCMemory configurada
 *          2. Notifica inicio de envío con mensaje JSON "sending_data"
 *          3. Obtiene lecturas recientes desde RTCMemory
 *          4. Si no hay datos, notifica "data_complete" con total:0
 *          5. Envía cada lectura individualmente con sendReading()
 *          6. Alimenta watchdog durante envío
 *          7. Muestra progreso cada 10 lecturas
 *          8. Verifica timeout general (websocket_timeout_ms × 3)
 *          9. Notifica fin con "data_complete" y total enviado
 *          10. Marca datos como enviados en RTCMemory
 * @note Buffer local de 120 lecturas. Modificar para mayor capacidad si necesario.
 * @note Éxito parcial: Si se envió al menos 1 lectura, retorna true y marca enviados.
 * @warning Función bloqueante. Puede tardar varios minutos con muchas lecturas.
 */
bool WiFiManager::sendStoredData(int maxReadings) {
    if (!isWebSocketConnected() || !_rtcMemory || maxReadings <= 0) return false;
    updateStatus(DATA_SENDING, "Enviando pendientes");
    String startMsg = "{\"action\":\"sending_data\"}";
    if (!_webSocket.sendTXT(startMsg)) return false;
    const uint32_t start = millis();
    int successCount = 0;
    // Un registro por vez, orden FIFO. Nunca avanzar sin ACK exacto.
    while (_rtcMemory->getPendingCount() && successCount < maxReadings &&
           millis() - start < _config.websocket_timeout_ms * 3u) {
        RTCMemoryManager::SensorReading reading{};
        if (!_rtcMemory->getOldestPending(reading) || !sendReading(reading)) break;
        if (!_rtcMemory->confirmPending(reading.reading_number)) break;
        ++successCount;
        if (_watchdog) _watchdog->feedWatchdog();
    }
    String endMsg = "{\"action\":\"data_complete\",\"total\":" + String(successCount) + "}";
    _webSocket.sendTXT(endMsg);
    _totalDataSent += successCount;
    bool allSent = _rtcMemory->getPendingCount() == 0;
    updateStatus(allSent ? DATA_SENT : DATA_ERROR, allSent ? "Lote confirmado" : "Pendientes conservados");
    return allSent;
}

bool WiFiManager::sendReading(const RTCMemoryManager::SensorReading &reading) {
    if (!isWebSocketConnected()) return false;
    String jsonData = createDataJSON(reading);
    if (jsonData.length() == 0) return false;
    _expectedReading = reading.reading_number;
    _dataTransmissionComplete = false;
    if (!_webSocket.sendTXT(jsonData)) {
        _expectedReading = 0;
        return false;
    }
    const uint32_t start = millis();
    while (isWebSocketConnected() && !_dataTransmissionComplete && millis() - start < 3000u) {
        _webSocket.loop();
        if (_watchdog) _watchdog->feedWatchdog();
        delay(10);
    }
    _expectedReading = 0;
    return _dataTransmissionComplete;
}
// Crear JSON para envío

/**
 * @brief Crea mensaje JSON con datos de lectura y metadata del sistema
 * @param reading Estructura SensorReading a serializar
 * @return String con JSON formateado
 * @details Campos incluidos en JSON:
 *          - device_id: Identificador del dispositivo
 *          - timestamp: millis() de la lectura
 *          - rtc_timestamp: Timestamp Unix del RTC
 *          - rtc_datetime/date/time: Fecha/hora formateada (si RTC válido)
 *          - reading_number: Número secuencial de lectura
 *          - sequence: Número de secuencia de RTCMemory
 *          - temperature, ph, turbidity, tds, ec: Datos de sensores
 *          - sensor_status, valid: Estado de sensores
 *          - health_score: Salud del sistema (watchdog)
 *          - rssi: Intensidad señal WiFi
 *          - free_heap: Memoria libre
 * @note Buffer StaticJsonDocument<400> (400 bytes). Aumentar si JSON más grande.
 * @note Si rtc_timestamp inválido (<2021), muestra "No disponible".
 */
String WiFiManager::createDataJSON(const RTCMemoryManager::SensorReading &reading)
{
    StaticJsonDocument<768> doc;
    
    // Información del dispositivo
    doc["device_id"] = "ESP32_WaterMonitor";
    doc["timestamp"] = reading.timestamp;
    doc["rtc_timestamp"] = reading.rtc_timestamp;
    doc["reading_number"] = reading.reading_number;
    doc["sequence"] = _rtcMemory ? _rtcMemory->getSequenceNumber() : 0;
    
    if (reading.rtc_timestamp > 1609459200) {
        time_t local_time = reading.rtc_timestamp;
        struct tm* timeinfo = localtime(&local_time);
        
        char datetime_buffer[20];
        char date_buffer[11];
        char time_buffer[9];
        
        // Formatear fecha/hora completa
        snprintf(datetime_buffer, sizeof(datetime_buffer), "%04d-%02d-%02d %02d:%02d:%02d",
                timeinfo->tm_year + 1900, timeinfo->tm_mon + 1, timeinfo->tm_mday,
                timeinfo->tm_hour, timeinfo->tm_min, timeinfo->tm_sec);
        
        // Formatear solo fecha
        snprintf(date_buffer, sizeof(date_buffer), "%04d-%02d-%02d",
                timeinfo->tm_year + 1900, timeinfo->tm_mon + 1, timeinfo->tm_mday);
        
        // Formatear solo hora
        snprintf(time_buffer, sizeof(time_buffer), "%02d:%02d:%02d",
                timeinfo->tm_hour, timeinfo->tm_min, timeinfo->tm_sec);
        
        doc["rtc_datetime"] = String(datetime_buffer);
        doc["rtc_date"] = String(date_buffer);
        doc["rtc_time"] = String(time_buffer);
    } else
    {
        // Fallback: RTC o NTP no disponible -> dejar en "No disponible" o convertir timestamp relativo
        if (reading.rtc_timestamp != 0)
        {
            // Si tienes un timestamp relativo (por ejemplo, segundos desde boot), podrías intentar convertir, pero
            // preferimos no mentir y dejar "No disponible" para evitar confusiones.
            doc["rtc_datetime"] = "No disponible";
            doc["rtc_date"] = "No disponible";
            doc["rtc_time"] = "No disponible";
        }
        else
        {
            doc["rtc_datetime"] = "No disponible";
            doc["rtc_date"] = "No disponible";
            doc["rtc_time"] = "No disponible";
        }
    }
    
    // Datos de sensores
    doc["temperature"] = reading.temperature;
    doc["ph"] = reading.ph;
    doc["turbidity"] = nullptr; // NTU no calibradas
    doc["turbidity_raw"] = reading.turbidity_raw;
    doc["tds"] = reading.tds;
    doc["ec"] = reading.ec; 
    doc["sensor_status"] = reading.sensor_status;
    doc["valid"] = reading.valid;
    
    // Información del sistema
    doc["health_score"] = _watchdog ? _watchdog->getHealthScore() : 100;
    doc["rssi"] = WiFi.RSSI();
    doc["free_heap"] = ESP.getFreeHeap();
    
    String output;
    if (doc.overflowed()) return String();
    serializeJson(doc, output);
    
    return output;
}

/**
 * @brief Desconecta WiFi, WebSocket y apaga radio WiFi (modo bajo consumo)
 * @details Secuencia de desconexión:
 *          1. Cierra WebSocket si está conectado
 *          2. Desconecta WiFi si está conectado
 *          3. Apaga radio WiFi con WiFi.mode(WIFI_OFF)
 *          4. Actualiza estado a WIFI_DISCONNECTED
 * @note Importante para ahorro de energía antes de deep sleep.
 * @note WiFi.mode(WIFI_OFF) reduce consumo significativamente.
 */
void WiFiManager::disconnect() {
    log("🔌 Desconectando WiFi...");
    
    // Cerrar WebSocket
    if (_websocketConnected) {
        _webSocket.disconnect();
        _websocketConnected = false;
    }
    
    // Desconectar WiFi
    if (WiFi.isConnected()) {
        WiFi.disconnect();
    }
    
    // Modo bajo consumo
    WiFi.mode(WIFI_OFF);
    
    updateStatus(WIFI_DISCONNECTED, "Desconectado");
    log(" WiFi desconectado completamente");
}

// Proceso manual de transmisión
/**
 * @brief Proceso completo de transmisión en modo manual
 * @param maxReadings Número máximo de lecturas a enviar (default: 120)
 * @param waitTimeout Timeout esperando solicitud del servidor en ms (default: 60000 = 1 min)
 * @return true si proceso exitoso (incluso si no había datos), false si error crítico
 * @details Secuencia completa:
 *          1. Conecta WiFi con connectWiFi()
 *          2. Conecta WebSocket con connectWebSocket()
 *          3. Espera solicitud del servidor con waitForDataRequest()
 *          4. Si hay solicitud, envía datos con sendStoredData()
 *          5. Si no hay solicitud, considera éxito (conexión OK)
 *          6. Siempre desconecta al final con disconnect()
 *          7. Registra éxito/fallo en watchdog
 * @note Diseñado para ciclos de deep sleep donde servidor controla cuándo descargar.
 * @note Éxito si conecta aunque no haya solicitud (permite verificar conectividad).
 */
bool WiFiManager::transmitDataManual(int maxReadings, uint32_t waitTimeout) {
    log("\n === INICIANDO TRANSMISIÓN MANUAL ===");
    
    uint32_t processStartTime = millis();
    bool success = false;
    
    do {
        // Conectar WiFi
        if (!connectWiFi()) {
            log(" Falló conexión WiFi");
            break;
        }
        
        // Conectar WebSocket
        if (!connectWebSocket()) {
            log(" Falló conexión WebSocket");
            break;
        }
        
        // Esperar solicitud de descarga
        if (!waitForDataRequest(waitTimeout)) {
            log(" No se recibió solicitud de descarga");
            //  no había solicitud
            success = true; // Conexión exitosa aunque no se enviaron datos
            break;
        }
        
        // Enviar datos
        if (!sendStoredData(maxReadings)) {
            log(" Falló envío de datos");
            break;
        }
        
        success = true;
        
    } while (false);
    
    // Siempre desconectar al final
    disconnect();
    
    uint32_t totalTime = millis() - processStartTime;
    
    if (success) {
        logf(" Proceso completado en %u ms", totalTime);
        if (_watchdog) {
            _watchdog->recordSuccess();
        }
    } else {
        logf(" Proceso falló en %u ms", totalTime);
        if (_watchdog) {
            _watchdog->recordFailure();
        }
    }
    
    log("=== FIN TRANSMISIÓN MANUAL ===\n");
    
    return success;
}

// Proceso automático original 
/**
 * @brief Proceso completo de transmisión en modo automático (envío inmediato)
 * @param maxReadings Número máximo de lecturas a enviar (default: 10)
 * @return true si proceso exitoso, false si error
 * @details Secuencia completa:
 *          1. Desactiva temporalmente modo manual
 *          2. Conecta WiFi con connectWiFi()
 *          3. Conecta WebSocket con connectWebSocket()
 *          4. Envía datos inmediatamente con sendStoredData()
 *          5. Siempre desconecta al final con disconnect()
 *          6. Restaura modo manual anterior
 *          7. Registra éxito/fallo en watchdog
 * @note NO espera solicitud del servidor, envía inmediatamente al conectar.
 * @note Útil para envío urgente o testing sin servidor configurado.
 */
bool WiFiManager::transmitData(int maxReadings) {
    // Desactivar modo manual temporalmente
    bool previousMode = manual_download_mode;
    manual_download_mode = false;
    
    log("\n === INICIANDO TRANSMISIÓN AUTOMÁTICA ===");
    
    uint32_t processStartTime = millis();
    bool success = false;
    
    do {
        // Conectar WiFi
        if (!connectWiFi()) {
            log(" Falló conexión WiFi");
            break;
        }
        
        // Conectar WebSocket
        if (!connectWebSocket()) {
            log(" Falló conexión WebSocket");
            break;
        }
        
        // Enviar datos inmediatamente
        if (!sendStoredData(maxReadings)) {
            log(" Falló envío de datos");
            break;
        }
        
        success = true;
        
    } while (false);
    
    // Siempre desconectar al final
    disconnect();
    
    uint32_t totalTime = millis() - processStartTime;
    
    if (success) {
        logf("Transmisión exitosa en %u ms", totalTime);
        if (_watchdog) {
            _watchdog->recordSuccess();
        }
    } else {
        logf(" Transmisión falló en %u ms", totalTime);
        if (_watchdog) {
            _watchdog->recordFailure();
        }
    }
    
    log("=== FIN TRANSMISIÓN AUTOMÁTICA ===\n");
    
    // Restaurar modo
    manual_download_mode = previousMode;
    
    return success;
}

// Event handler del WebSocket
/**
 * @brief Callback para eventos del WebSocket (conectar, desconectar, recibir mensaje, error)
 * @param type Tipo de evento WebSocket (ver WStype_t)
 * @param payload Datos del evento (mensaje, URL, etc.)
 * @param length Longitud de payload en bytes
 * @details Maneja eventos:
 *          - WStype_DISCONNECTED: Marca _websocketConnected=false, actualiza estado a error
 *          - WStype_CONNECTED: Marca _websocketConnected=true, actualiza estado a conectado
 *          - WStype_TEXT: Procesa mensaje del servidor, detecta "request_all_data" y "success"
 *          - WStype_ERROR: Loguea error, actualiza estado, reporta a watchdog
 * @note En modo manual, filtra mensajes para mostrar solo importantes (reduce spam logs).
 * @note Callback llamado automáticamente por _webSocket.loop().
 */
void WiFiManager::webSocketEvent(WStype_t type, uint8_t* payload, size_t length) {
    switch(type) {
        case WStype_DISCONNECTED:
            log(" WebSocket desconectado");
            _websocketConnected = false;
            updateStatus(WEBSOCKET_ERROR, "WebSocket desconectado");
            break;
            
        case WStype_CONNECTED:
            logf(" WebSocket conectado a: %s", payload);
            _websocketConnected = true;
            updateStatus(WEBSOCKET_CONNECTED, "WebSocket conectado");
            _webSocket.sendTXT("{\"type\":\"esp32\",\"device_id\":\"ESP32_WaterMonitor\"}");
            break;
            
        case WStype_TEXT: {
            _lastServerResponse = String();
            _lastServerResponse.reserve(length);
            for (size_t i = 0; i < length; ++i) _lastServerResponse += static_cast<char>(payload[i]);
            StaticJsonDocument<768> doc;
            if (deserializeJson(doc, payload, length)) break;
            if (doc["status"] == "received" && _expectedReading != 0 &&
                doc["reading_number"].is<uint32_t>() &&
                doc["reading_number"].as<uint32_t>() == _expectedReading) {
                _dataTransmissionComplete = true;
            }
            if (_calibrationManager && doc["action"] == "get_calibration") {
                String response = _calibrationManager->getCalibrationJSON();
                _webSocket.sendTXT(response);
            }
            if (_calibrationManager && doc["action"] == "calibrate") {
                // El firmware nuevo nunca aplica coeficientes del turbidímetro analógico.
                const bool legacyTurbidity = doc.containsKey("turb_coeff_a") ||
                    doc.containsKey("turb_coeff_b") || doc.containsKey("turb_coeff_c") ||
                    doc.containsKey("turb_coeff_d") || doc.containsKey("restore_defaults");
                const bool ph = doc.containsKey("ph_offset") || doc.containsKey("ph_slope");
                const bool tds = doc.containsKey("tds_kvalue") || doc.containsKey("tds_voffset");
                bool ok = false;
                if (WATER_ALLOW_REMOTE_CALIBRATION && !legacyTurbidity && (ph != tds)) {
                    ok = _calibrationManager->processCalibrationCommand(_lastServerResponse)
                         == CalibrationManager::CALIB_SUCCESS;
                }
                String response = ok ? "{\"action\":\"calibrate\",\"status\":\"success\"}"
                    : "{\"action\":\"calibrate\",\"status\":\"error\"}";
                _webSocket.sendTXT(response);
            }
            break;
        }
        case WStype_ERROR:
            logf(" Error WebSocket: %s", payload);
            updateStatus(WEBSOCKET_ERROR, "Error WebSocket");
            reportError(WatchdogManager::ERROR_WIFI_FAIL, WatchdogManager::SEVERITY_WARNING, 0);
            break;
            
        default:
            break;
    }
}

// Configurar modo de operación
/**
 * @brief Configura modo de operación (manual o automático)
 * @param manual true para modo manual (espera solicitud), false para automático
 * @note Afecta comportamiento de transmitDataManual() vs transmitData().
 */
void WiFiManager::setManualMode(bool manual) {
    manual_download_mode = manual;
    logf(" Modo descarga: %s", manual ? "MANUAL" : "AUTOMÁTICO");
}

// Obtener modo actual
/**
 * @brief Obtiene modo actual de operación
 * @return true si está en modo manual, false si automático
 */
bool WiFiManager::isManualMode() {
    return manual_download_mode;
}

// Getters y utilidades (sin cambios)
/**
 * @brief Verifica si WiFi está conectado actualmente
 * @return true si WiFi.isConnected() retorna true
 */
bool WiFiManager::isWiFiConnected() {
    return WiFi.isConnected();
}

/**
 * @brief Verifica si WebSocket está conectado actualmente
 * @return true si _websocketConnected es true (actualizado por callback)
 */
bool WiFiManager::isWebSocketConnected() {
    return _websocketConnected;
}

/**
 * @brief Obtiene estado actual de conexión
 * @return Enum wifi_status_t con estado actual
 */
WiFiManager::wifi_status_t WiFiManager::getStatus() {
    return _currentStatus;
}

/**
 * @brief Obtiene descripción textual del estado actual
 * @return String con descripción legible del estado
 */
String WiFiManager::getStatusString() {
    switch(_currentStatus) {
        case WIFI_DISCONNECTED: return "Desconectado";
        case WIFI_CONNECTING: return "Conectando WiFi";
        case WIFI_CONNECTED: return "WiFi Conectado";
        case WIFI_ERROR: return "Error WiFi";
        case WEBSOCKET_CONNECTING: return "Conectando WebSocket";
        case WEBSOCKET_CONNECTED: return "WebSocket Conectado";
        case WEBSOCKET_ERROR: return "Error WebSocket";
        case DATA_SENDING: return "Enviando Datos";
        case DATA_SENT: return "Datos Enviados";
        case DATA_ERROR: return "Error Enviando";
        default: return "Estado Desconocido";
    }
}

/**
 * @brief Obtiene información detallada de conexión WiFi
 * @return String con IP, RSSI y SSID si conectado, "WiFi desconectado" si no
 */
String WiFiManager::getConnectionInfo() {
    if (isWiFiConnected()) {
        String info = "IP: " + WiFi.localIP().toString();
        info += " | RSSI: " + String(WiFi.RSSI()) + " dBm";
        info += " | SSID: " + String(_config.ssid);
        return info;
    }
    return "WiFi desconectado";
}

/**
 * @brief Obtiene estadísticas completas de transmisión
 * @return String formateado con estado, modo, datos enviados, errores y conexión
 */
String WiFiManager::getTransmissionStats() {
    String stats = "=== Estadísticas WiFi ===\n";
    stats += "Estado: " + getStatusString() + "\n";
    stats += "Modo: " + String(manual_download_mode ? "MANUAL" : "AUTOMÁTICO") + "\n";
    stats += "Datos enviados: " + String(_totalDataSent) + " lecturas\n";
    stats += "Último error: " + String(_lastErrorCode) + "\n";
    stats += "Conexión: " + getConnectionInfo() + "\n";
    stats += "========================";
    return stats;
}

// Configurar callbacks
/**
 * @brief Configura callback personalizado para logging
 * @param callback Función con firma: void(const char* message)
 */
void WiFiManager::setLogCallback(LogCallback callback) {
    _logCallback = callback;
}

/**
 * @brief Configura callback para notificación de errores
 * @param callback Función con firma: void(error_code_t, error_severity_t, uint32_t)
 */
void WiFiManager::setErrorCallback(ErrorCallback callback) {
    _errorCallback = callback;
}

/**
 * @brief Configura callback para cambios de estado
 * @param callback Función con firma: void(wifi_status_t, const char*)
 */
void WiFiManager::setStatusCallback(StatusCallback callback) {
    _statusCallback = callback;
}

/**
 * @brief Habilita o deshabilita salida por Serial
 * @param enable true para habilitar, false para modo silencioso
 */
void WiFiManager::enableSerial(bool enable) {
    _enableSerialOutput = enable;
}

// Métodos privados

/**
 * @brief Actualiza estado interno y notifica mediante callback si configurado
 * @param status Nuevo estado wifi_status_t
 * @param message Mensaje descriptivo opcional
 * @note Siempre loguea cambio de estado con formato "Estado: X - Mensaje".
 */
void WiFiManager::updateStatus(wifi_status_t status, const char* message) {
    _currentStatus = status;
    
    if (_statusCallback) {
        _statusCallback(status, message);
    }
    
    if (message) {
        logf("📊 Estado: %s - %s", getStatusString().c_str(), message);
    }
}

/**
 * @brief Reporta error al watchdog y mediante callback si configurados
 * @param code Código de error watchdog
 * @param severity Severidad del error
 * @param context Información contextual
 * @note Guarda código en _lastErrorCode para estadísticas.
 */
void WiFiManager::reportError(WatchdogManager::error_code_t code, WatchdogManager::error_severity_t severity, uint32_t context) {
    _lastErrorCode = code;
    
    if (_errorCallback) {
        _errorCallback(code, severity, context);
    }
    
    if (_watchdog) {
        _watchdog->logError(code, severity, context);
    }
}

/**
 * @brief Envía mensaje de log mediante callback o Serial
 * @param message Cadena de texto a imprimir
 */
void WiFiManager::log(const char* message) {
    if (_logCallback) {
        _logCallback(message);
    } else if (_enableSerialOutput && Serial) {
        Serial.println(message);
    }
}

/**
 * @brief Envía mensaje de log con formato estilo printf
 * @param format Cadena de formato printf
 * @param ... Argumentos variables para format
 * @note Buffer interno de 256 caracteres. Mensajes más largos se truncan.
 */
void WiFiManager::logf(const char* format, ...) {
    char buffer[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    
    log(buffer);
}