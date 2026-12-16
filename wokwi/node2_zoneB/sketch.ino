/*
 * =========================================================================================
 * Project: Multi-Node Smart Agriculture & Precision Irrigation System (ELC4015)
 * Component: Node 2 - Weather Station & Water Reservoir Node (Zone B)
 * Microcontroller: ESP32 DevKit
 * Sensors: HC-SR04 ultrasonic (water level), rain sensor (digital), DHT22 (weather)
 * Actuators: Main pump relay (GPIO 22), alarm buzzer (GPIO 21), low-water LED (GPIO 2)
 * Protocol: MQTT 3.1.1 over Wi-Fi
 *
 * Safety features (all enforced LOCALLY, independent of the gateway):
 *  - Dry-run protection: pump forced OFF and locked out below CRITICAL_LOW_PCT; lockout is
 *    released only after the level recovers above RECOVER_PCT (hysteresis, no chatter).
 *  - Ultrasonic fault (no echo) is treated as UNSAFE: pump locked out, fault reported.
 *  - Dead-man timer: pump turned OFF if the gateway heartbeat is lost.
 *  - Hard maximum continuous pump run time.
 *  - Safety check runs every SAFETY_PERIOD_MS, not only when telemetry is published.
 *  - ESP32 task watchdog.
 * Wiring note: the HC-SR04 ECHO pin is 5 V. On real hardware put a 1k/2k voltage divider
 * between ECHO and GPIO 18 (ESP32 GPIOs are not 5 V tolerant).
 * =========================================================================================
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <DHT.h>
#include <ArduinoJson.h>
#include <esp_task_wdt.h>

// --- Network & MQTT Configuration ---
const char* WIFI_SSID     = "Wokwi-GUEST";
const char* WIFI_PASSWORD = "";
const char* MQTT_BROKER   = "broker.hivemq.com";
const int   MQTT_PORT     = 1883;
const char* MQTT_USER     = "";
const char* MQTT_PASS     = "";

const char* TOPIC_TELEMETRY = "smartagri_elc4015/zoneB/telemetry";
const char* TOPIC_CONTROL   = "smartagri_elc4015/zoneB/control";
const char* TOPIC_STATUS    = "smartagri_elc4015/zoneB/status";
const char* TOPIC_GW_HEART  = "smartagri_elc4015/gateway/telemetry";

// --- Hardware Pin Definitions ---
#define DHTPIN        4
#define DHTTYPE       DHT22
#define PIN_TRIG      5
#define PIN_ECHO      18
#define PIN_RAIN      19     // digital rain sensor, active LOW
#define PUMP_RELAY    22
#define BUZZER_PIN    21
#define WARNING_LED   2

// --- Tank / thresholds ---
const float TANK_TOTAL_DEPTH_CM = 200.0;
const float CRITICAL_LOW_PCT    = 15.0;   // lockout below this
const float RECOVER_PCT         = 20.0;   // lockout released above this (hysteresis)

// --- Timing ---
const unsigned long TELEMETRY_INTERVAL = 4000;
const unsigned long SAFETY_PERIOD_MS   = 500;
const unsigned long GATEWAY_TIMEOUT_MS = 20000;
const unsigned long PUMP_MAX_RUN_MS    = 30UL * 60UL * 1000UL;
const unsigned long MQTT_RETRY_MS      = 3000;
const int           WDT_TIMEOUT_S      = 30;

WiFiClient espClient;
PubSubClient mqttClient(espClient);
DHT dht(DHTPIN, DHTTYPE);

// --- State ---
bool  pumpState       = false;
bool  alarmActive     = false;   // low-water lockout OR ultrasonic fault
bool  sensorFault     = false;
bool  buzzerMuted     = false;   // operator acknowledged the alarm
float levelPct        = -1.0;    // -1 = unknown
float waterDepthCm    = 0.0;
unsigned long pumpStartedAt   = 0;
unsigned long lastGatewaySeen = 0;
unsigned long lastTelemetryTime = 0, lastSafetyRun = 0, lastMqttAttempt = 0, lastWifiAttempt = 0;

void publishTelemetry(bool force = false);

// --- Pump control: single choke point ---
void setPump(bool on, const char* reason) {
  if (on && (alarmActive || sensorFault)) {
    Serial.println("[Node2-ZoneB] REJECTED: pump start blocked by low-water/sensor lockout");
    return;
  }
  if (on == pumpState) return;
  pumpState = on;
  digitalWrite(PUMP_RELAY, on ? HIGH : LOW);
  if (on) pumpStartedAt = millis();
  Serial.printf("[Node2-ZoneB] Pump %s (%s)\n", on ? "ON" : "OFF", reason);
}

// --- Ultrasonic measurement. Returns false when there is no valid echo. ---
bool measureWaterLevel() {
  digitalWrite(PIN_TRIG, LOW);  delayMicroseconds(2);
  digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);

  long duration = pulseIn(PIN_ECHO, HIGH, 30000);  // 30 ms timeout (~5 m)
  if (duration == 0) return false;

  float airGapCm = duration * 0.0343f / 2.0f;      // speed of sound 343 m/s
  waterDepthCm = constrain(TANK_TOTAL_DEPTH_CM - airGapCm, 0.0f, TANK_TOTAL_DEPTH_CM);
  levelPct = waterDepthCm / TANK_TOTAL_DEPTH_CM * 100.0f;
  return true;
}

// --- Local safety supervisor (runs every SAFETY_PERIOD_MS) ---
void superviseSafety() {
  unsigned long now = millis();
  if (now - lastSafetyRun < SAFETY_PERIOD_MS) return;
  lastSafetyRun = now;

  bool ok = measureWaterLevel();
  sensorFault = !ok;
  if (!ok) levelPct = -1.0;

  bool wasAlarm = alarmActive;
  if (sensorFault) {
    alarmActive = true;                              // fail-safe: unknown level = unsafe
  } else if (levelPct < CRITICAL_LOW_PCT) {
    alarmActive = true;
  } else if (levelPct >= RECOVER_PCT) {
    alarmActive = false;                             // hysteresis release
  }

  if (alarmActive && !wasAlarm) {
    Serial.println(sensorFault ? "[Node2-ZoneB] ALARM: ultrasonic sensor fault - pump locked out"
                               : "[Node2-ZoneB] ALARM: reservoir critically low (<15%) - pump locked out");
    buzzerMuted = false;
    if (pumpState) setPump(false, "FAIL-SAFE: low water / sensor fault");
    publishTelemetry(true);
  } else if (!alarmActive && wasAlarm) {
    Serial.println("[Node2-ZoneB] Water level recovered - lockout released");
    noTone(BUZZER_PIN);
    publishTelemetry(true);
  }
  digitalWrite(WARNING_LED, alarmActive ? HIGH : LOW);

  if (pumpState) {
    if (now - lastGatewaySeen > GATEWAY_TIMEOUT_MS) {
      setPump(false, "FAIL-SAFE: gateway heartbeat lost");
      publishTelemetry(true);
    } else if (now - pumpStartedAt > PUMP_MAX_RUN_MS) {
      setPump(false, "FAIL-SAFE: maximum run time exceeded");
      publishTelemetry(true);
    }
  }
}

// Non-blocking pulsing alarm: 300 ms beep every 1 s while the alarm is active and not muted.
void serviceBuzzer() {
  static unsigned long lastBeep = 0;
  if (!alarmActive || buzzerMuted) return;
  unsigned long now = millis();
  if (now - lastBeep >= 1000) {
    lastBeep = now;
    tone(BUZZER_PIN, 1200, 300);
  }
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<256> doc;
  if (deserializeJson(doc, payload, length)) return;

  if (strcmp(topic, TOPIC_GW_HEART) == 0) { lastGatewaySeen = millis(); return; }

  if (doc.containsKey("pump")) {
    lastGatewaySeen = millis();
    setPump((doc["pump"] | 0) == 1, "remote command");
    publishTelemetry(true);
  }
  if (doc.containsKey("alarm_reset")) {   // operator acknowledge: mutes the buzzer only,
    buzzerMuted = true;                    // the lockout stays until the level really recovers
    noTone(BUZZER_PIN);
  }
}

void maintainWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  if (millis() - lastWifiAttempt < 15000 && lastWifiAttempt != 0) return;
  lastWifiAttempt = millis();
  Serial.printf("[Node2-ZoneB] Connecting to WiFi: %s\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void maintainMQTT() {
  if (WiFi.status() != WL_CONNECTED || mqttClient.connected()) return;
  if (millis() - lastMqttAttempt < MQTT_RETRY_MS && lastMqttAttempt != 0) return;
  lastMqttAttempt = millis();

  String clientId = "ESP32-Agri-ZoneB-" + String((uint32_t)esp_random(), HEX);
  const char* lwt = "{\"status\":\"offline\",\"node\":\"ZONE_B\"}";
  bool ok = (strlen(MQTT_USER) > 0)
      ? mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASS, TOPIC_STATUS, 1, true, lwt)
      : mqttClient.connect(clientId.c_str(), TOPIC_STATUS, 1, true, lwt);
  if (ok) {
    Serial.println("[Node2-ZoneB] MQTT connected");
    mqttClient.subscribe(TOPIC_CONTROL);
    mqttClient.subscribe(TOPIC_GW_HEART);
    mqttClient.publish(TOPIC_STATUS, "{\"status\":\"online\",\"node\":\"ZONE_B\"}", true);
  } else {
    Serial.printf("[Node2-ZoneB] MQTT failed rc=%d, retrying\n", mqttClient.state());
  }
}

void publishTelemetry(bool force) {
  unsigned long now = millis();
  if (!force && (now - lastTelemetryTime < TELEMETRY_INTERVAL)) return;
  if (!mqttClient.connected()) return;
  lastTelemetryTime = now;

  float temp = dht.readTemperature();
  float hum  = dht.readHumidity();
  bool dhtOk = !(isnan(temp) || isnan(hum));
  bool rainDetected = (digitalRead(PIN_RAIN) == LOW);

  StaticJsonDocument<384> doc;
  doc["node_id"] = "ZONE_B";
  if (dhtOk) {
    doc["temperature_c"] = serialized(String(temp, 1));
    doc["humidity_pct"]  = serialized(String(hum, 1));
  } else {
    doc["temperature_c"] = nullptr;
    doc["humidity_pct"]  = nullptr;
  }
  if (sensorFault) {
    doc["reservoir_level_pct"] = nullptr;
    doc["water_depth_cm"]      = nullptr;
  } else {
    doc["reservoir_level_pct"] = serialized(String(levelPct, 1));
    doc["water_depth_cm"]      = serialized(String(waterDepthCm, 1));
  }
  doc["sensor_fault"]  = sensorFault ? 1 : 0;
  doc["rain_detected"] = rainDetected ? 1 : 0;
  doc["pump_state"]    = pumpState ? 1 : 0;
  doc["alarm_active"]  = alarmActive ? 1 : 0;
  doc["timestamp_ms"]  = now;

  char buffer[384];
  serializeJson(doc, buffer);
  if (mqttClient.publish(TOPIC_TELEMETRY, buffer)) {
    Serial.printf("[Node2-ZoneB] Telemetry: %s\n", buffer);
  } else {
    Serial.println("[Node2-ZoneB] Error: failed to publish telemetry");
  }
}

void startWatchdog() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t cfg = {WDT_TIMEOUT_S * 1000, 0, true};
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(NULL);
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=============================================");
  Serial.println("  Smart Agriculture - Node 2 (Zone B Weather) ");
  Serial.println("=============================================");

  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_RAIN, INPUT_PULLUP);
  pinMode(PUMP_RELAY, OUTPUT);   digitalWrite(PUMP_RELAY, LOW);   // pump off at boot
  pinMode(BUZZER_PIN, OUTPUT);   digitalWrite(BUZZER_PIN, LOW);
  pinMode(WARNING_LED, OUTPUT);  digitalWrite(WARNING_LED, LOW);
  dht.begin();

  WiFi.mode(WIFI_STA);
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(512);
  startWatchdog();
}

void loop() {
  esp_task_wdt_reset();
  maintainWiFi();
  maintainMQTT();
  mqttClient.loop();
  superviseSafety();
  serviceBuzzer();
  publishTelemetry(false);
}
