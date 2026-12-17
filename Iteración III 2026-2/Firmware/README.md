# Firmware — Iteración III 2026-2

**Estado:** implementación de desarrollo, pendiente de compilación en PlatformIO y validación eléctrica, de sensores, comunicación y consumo en hardware. No se incluye microSD.

Universidad Nacional de Colombia, sede Manizales — Ingeniería Electrónica.  
Autores de la iteración: Angelica Dayanna Benavides Ossa y Paola Andrea Ladino Valbuena.  
Base heredada: Daniel Acosta y Santiago Erazo, repositorio [dacostaca/WaterQualityMonitoring](https://github.com/dacostaca/WaterQualityMonitoring), commit `5a030f7e818005e3d78af485c2c47aa968680ee1`. Se mantienen las atribuciones originales.

## Configuración

1. Abrir esta carpeta como proyecto PlatformIO en VS Code (ESP32-S2, Arduino, entorno `esp32-s2-kaluga-1` heredado).
2. Copiar `include/NetworkConfig.example.h` a `include/NetworkConfig.h`, completar SSID, contraseña, host y puerto localmente. El archivo local está excluido de Git. Sin configuración no se activa WiFi.
3. Compilar con `pio run` y verificar el mapa de memoria RTC; no cargar a una placa antes de comprobar los rieles, el divisor de batería y los pines.
4. Realizar calibración de pH y TDS tras migración del ADC, comprobar el sensor digital, sincronizar el RTC y verificar los umbrales de batería en una fuente regulable antes de habilitar operación autónoma.

## Asignación de GPIO

| Señal | GPIO | Función |
|---|---:|---|
| SENS_EN | 4 | Habilitación de rieles de sensores |
| VBAT_ADC | 6 | Divisor 1 MΩ / 330 kΩ |
| Turbidez RX | 5 | UART SEN0554 (TX sensor) |
| Turbidez TX | 21 | UART SEN0554 (RX sensor) |
| DS18B20 | 17 | OneWire |
| TDS | 7 | ADC |
| pH | 1 | ADC |
| RTC SDA/SCL | 8/9 | I2C |

## Cambios respecto del firmware entregado

- Un conjunto de lecturas por despertar, sin bucle activo fijo; temporizador nominal de una hora incluyendo la duración activa. CPU a 80 MHz y watchdog entre operaciones. El DS18B20 se configura a 10 bits, pH toma 40 muestras en una ventana objetivo de 1 s. Se usa la temperatura medida para compensar pH/TDS.
- Se habilita SENS_EN solo durante adquisición, se espera al menos 1,5 s y se dejan los pines de sensores como entradas sin pull-up antes de deshabilitarlo. El RTC externo no se apaga por firmware.
- SEN0554: UART 9600, marco de lectura de índice bruto 0–255, validación de encabezado, longitud, respuesta y terminador con timeout. Se almacena `turbidity_raw`; `turbidity` es null (NTU sin calibración). Los módulos analógicos heredados de turbidez permanecen como referencia, sin inicializar ni aplicar sus coeficientes al SEN0554.
- Medición estimada de VBAT con muestras en mV y relación 1330/330. Umbrales preliminares: bajo 6,6 V se inhibe WiFi y el periodo aumenta a 2 h; bajo 6,4 V se omite adquisición. Una entrada fuera del rango plausible también inhibe adquisición. No sustituye al BMS ni constituye protección de celdas. El tiempo de establecimiento y las tolerancias, saturación del ADC, umbrales y calibración requieren verificación en banco.
- pH/TDS migran a `analogReadMilliVolts()` con filtros existentes; se amplía atenuación de TDS a 11 dB en ESP32-S2. Los coeficientes anteriores pueden no ser válidos tras la migración: recalibrar.
- Lote diario por ciclos de tiempo (no por número de registros válidos). Se identifica explícitamente el dispositivo, se guarda canal y BSSID en RTC con fallback a descubrimiento normal. Se mantiene DHCP: no se configura IP fija sin conocer la red. NTP al perder hora, en primera conexión o cada siete días; RTC en hora civil de Colombia y conversión a epoch UTC. Una hora inválida queda como 0. No se utiliza alarma hardware del RTC.
- Memoria RTC con cola de 160 registros y CRC de metadatos. El registro solo se confirma con respuesta JSON `status: received` y `reading_number` coincidente. Se conserva el pendiente si falla el ACK. Al llenarse se descarta la adquisición nueva para no sobrescribir datos pendientes. El formato RTC cambió: una actualización invalida registros retenidos antiguos; exportarlos antes. La RTC Memory no conserva datos ante pérdida total de alimentación.
- Procesamiento de comandos de calibración pH/TDS, deshabilitado por defecto porque la conexión heredada no está autenticada. Solo habilitar localmente en una red controlada. No se admite calibración remota analógica del SEN0554.
- Se omiten filas incompletas para no representar valores faltantes como ceros reales. Se mantiene registro de errores por watchdog.

## Integración pendiente del servidor

Por decisión del proyecto, no se modifica la interfaz web ni el servidor heredado. Su código solo envía ACK durante una descarga solicitada por el navegador; en modo automático la cola conservará los pendientes y puede repetir registros hasta llenarse. Además, el CSV heredado no incluye `turbidity_raw`. Se requiere persistir ese campo con su unidad explícita de índice (sin NTU), admitir `null` en turbidez, confirmar cada fila en envío automático tras persistirla y deduplicar reintentos. No afirmar transmisión diaria exitosa de extremo a extremo antes de ese cambio.

## Evidencia y pruebas pendientes

Prueba lógica con G++ y dobles de Arduino/CRC: ejecutar desde Linux o WSL `bash tools/host_tests/run.sh`. Verifica relación del divisor, temporización, tramas de turbidez, cola llena, orden FIFO, ACK incorrecto y vuelta circular, integridad CRC. No prueba periféricos reales ni compilación ESP32-S2. La estructura de datos RTC mide 5788 bytes en el host; se requiere validar el mapa del enlazador incluyendo watchdog, calibración y caché WiFi.

Pendientes en hardware: tensión de GPIO6 y consumo de reposo, secuencias eléctricas/rampas de SENS_EN, alimentación parásita al apagar, resolución y precisión tras calibración, trama UART real, operación del RTC, umbrales de batería, compilar y ensayar los ciclos de una hora y el lote diario, verificar respuesta del servidor y comportamiento sin batería o red. Confirmar coherencia del esquemático con las PCB antes de energizar.

Referencias: memoria técnica «Evolución y rediseño del sistema de monitoreo de calidad del agua», secciones 5 y 8; [protocolo SEN0554](https://wiki.dfrobot.com/sen0554/docs/18189); [ADC ESP32-S2](https://docs.espressif.com/projects/esp-idf/en/v4.4.4/esp32s2/api-reference/peripherals/adc.html); [WiFi Arduino-ESP32](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/wifi.html).
