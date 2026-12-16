/*
 * =========================================================================================
 * Project: Multi-Node Smart Agriculture & Precision Irrigation System (ELC4015)
 * Component: Node 1 - Crop Monitoring & Soil Telemetry Node (Zone A)
 * Microcontroller: ESP32 DevKit
 * Sensors: DHT22 (air temp & humidity), soil moisture (potentiometer stands in for the
 *          DFRobot SEN0193 capacitive probe), LDR light sensor
 * Actuators: Irrigation solenoid valve relay (GPIO 23), status LED (GPIO 2)
 * Protocol: MQTT 3.1.1 over Wi-Fi
 *
 * Safety features:
 *  - Valve defaults to CLOSED on boot and whenever the gateway heartbeat is lost
 *    (dead-man timer, GATEWAY_TIMEOUT_MS) so a dead gateway/network never leaves it open.
 *  - Hard maximum continuous run time (VALVE_MAX_RUN_MS).
 *  - ESP32 task watchdog resets the board if the main loop stalls.
 *  - Failed DHT22 reads are reported as sensor faults instead of fake "normal" values.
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
const char* MQTT_USER     = "";   // set on a private broker (see report, Section 7)
const char* MQTT_PASS     = "";

// MQTT Topics
const char* TOPIC_TELEMETRY = "smartagri_elc4015/zoneA/telemetry";
const char* TOPIC_CONTROL   = "smartagri_elc4015/zoneA/control";
const char* TOPIC_STATUS    = "smartagri_elc4015/zoneA/status";
const char* TOPIC_GW_HEART  = "smartagri_elc4015/gateway/telemetry"; // used as heartbeat

// --- Hardware Pin Definitions ---
#define DHTPIN        15
#define DHTTYPE       DHT22
#define SOIL_PIN      34
#define LDR_PIN       35
#define VALVE_RELAY   23
#define STATUS_LED    2

// --- Timing / safety constants ---
const unsigned long TELEMETRY_INTERVAL  = 4000;       // 4 s
const unsigned long GATEWAY_TIMEOUT_MS  = 20000;      // close valve if gateway silent for 20 s
const unsigned long VALVE_MAX_RUN_MS    = 30UL * 60UL * 1000UL; // 30 min hard limit
const unsigned long MQTT_RETRY_MS       = 3000;
const int           WDT_TIMEOUT_S       = 30;

// --- System Objects ---
WiFiClient espClient;
PubSubClient mqttClient(espClient);
DHT dht(DHTPIN, DHTTYPE);

// --- State Variables ---
bool valveState = false;
unsigned long valveOpenedAt = 0;
unsigned long lastGatewaySeen = 0;
unsigned long lastTelemetryTime = 0;
unsigned long lastMqttAttempt = 0;
unsigned long lastWifiAttempt = 0;

void publishTelemetry(bool force = false);

// --- Valve control (single choke point for every actuation) ---
void setValve(bool open, const char* reason) {
  if (open == valveState) return;
  valveState = open;
  digitalWrite(VALVE_RELAY, open ? HIGH : LOW);
  if (open) valveOpenedAt = millis();
  Serial.printf("[Node1-ZoneA] Valve %s (%s)\n", open ? "OPEN" : "CLOSED", reason);
}

// --- MQTT callback: gateway commands + gateway heartbeat ---
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<256> doc;
  DeserializationError error = deserializeJson(doc, payload, length);
  if (error) {
    Serial.printf("[Node1-ZoneA] JSON parse error: %s\n", error.c_str());
    return;
  }

  if (strcmp(topic, TOPIC_GW_HEART) == 0) {          // any gateway telemetry = heartbeat
    lastGatewaySeen = millis();
    return;
  }

  if (doc.containsKey("valve")) {
    int cmd = doc["valve"] | 0;
    // A command also proves the gateway/control path is alive.
    lastGatewaySeen = millis();
    setValve(cmd == 1, "remote command");
    publishTelemetry(true);
  }
}

// --- Non-blocking connectivity management ---
void maintainWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  if (millis() - lastWifiAttempt < 15000 && lastWifiAttempt != 0) return;
  lastWifiAttempt = millis();
  Serial.printf("[Node1-ZoneA] Connecting to WiFi: %s\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void maintainMQTT() {
  if (WiFi.status() != WL_CONNECTED || mqttClient.connected()) return;
  if (millis() - lastMqttAttempt < MQTT_RETRY_MS && lastMqttAttempt != 0) return;
  lastMqttAttempt = millis();

  String clientId = "ESP32-Agri-ZoneA-" + String((uint32_t)esp_random(), HEX);
  Serial.printf("[Node1-ZoneA] Connecting to MQTT broker %s as %s\n", MQTT_BROKER, clientId.c_str());

  bool ok = (strlen(MQTT_USER) > 0)
      ? mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASS, TOPIC_STATUS, 1, true, "{\"status\":\"offline\",\"node\":\"ZONE_A\"}")
      : mqttClient.connect(clientId.c_str(), TOPIC_STATUS, 1, true, "{\"status\":\"offline\",\"node\":\"ZONE_A\"}");
  if (ok) {
    Serial.println("[Node1-ZoneA] MQTT connected");
    mqttClient.subscribe(TOPIC_CONTROL);
    mqttClient.subscribe(TOPIC_GW_HEART);
    mqttClient.publish(TOPIC_STATUS, "{\"status\":\"online\",\"node\":\"ZONE_A\"}", true);
  } else {
    Serial.printf("[Node1-ZoneA] MQTT failed rc=%d, retrying\n", mqttClient.state());
  }
}

// --- Telemetry ---
void publishTelemetry(bool force) {
  unsigned long now = millis();
  if (!force && (now - lastTelemetryTime < TELEMETRY_INTERVAL)) return;
  if (!mqttClient.connected()) return;
  lastTelemetryTime = now;

  float temp = dht.readTemperature();
  float hum  = dht.readHumidity();
  bool dhtOk = !(isnan(temp) || isnan(hum));

  // 12-bit ADC (0..4095) -> 0..100 %  (potentiometer up = wetter in the simulation)
  int rawSoil = analogRead(SOIL_PIN);
  float soilPct = constrain(rawSoil * 100.0f / 4095.0f, 0.0f, 100.0f);

  int rawLdr = analogRead(LDR_PIN);
  float lightPct = constrain(rawLdr * 100.0f / 4095.0f, 0.0f, 100.0f);
  int estimatedLux = (int)(lightPct / 100.0f * 1200.0f);   // coarse estimate, see report Sec. 2

  StaticJsonDocument<320> doc;
  doc["node_id"] = "ZONE_A";
  if (dhtOk) {
    doc["temperature_c"] = serialized(String(temp, 1));
    doc["humidity_pct"]  = serialized(String(hum, 1));
  } else {
    doc["temperature_c"] = nullptr;      // explicit "no reading"
    doc["humidity_pct"]  = nullptr;
  }
  doc["sensor_fault"]      = dhtOk ? 0 : 1;
  doc["soil_moisture_pct"] = serialized(String(soilPct, 1));
  doc["light_pct"]         = serialized(String(lightPct, 1));
  doc["estimated_lux"]     = estimatedLux;
  doc["valve_state"]       = valveState ? 1 : 0;
  doc["timestamp_ms"]      = now;

  char buffer[320];
  serializeJson(doc, buffer);
  if (mqttClient.publish(TOPIC_TELEMETRY, buffer)) {
    Serial.printf("[Node1-ZoneA] Telemetry: %s\n", buffer);
  } else {
    Serial.println("[Node1-ZoneA] Error: failed to publish telemetry");
  }
}

// --- Fail-safe supervision ---
void superviseSafety() {
  if (!valveState) return;
  unsigned long now = millis();
  if (now - lastGatewaySeen > GATEWAY_TIMEOUT_MS) {
    setValve(false, "FAIL-SAFE: gateway heartbeat lost");
    publishTelemetry(true);
  } else if (now - valveOpenedAt > VALVE_MAX_RUN_MS) {
    setValve(false, "FAIL-SAFE: maximum run time exceeded");
    publishTelemetry(true);
  }
}

// Task watchdog: reset the MCU if loop() stalls for WDT_TIMEOUT_S seconds.
// Works on both arduino-esp32 2.x and 3.x APIs.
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
  Serial.println("  Smart Agriculture - Node 1 (Zone A Crop)   ");
  Serial.println("=============================================");

  pinMode(VALVE_RELAY, OUTPUT);
  digitalWrite(VALVE_RELAY, LOW);        // valve closed at boot
  pinMode(STATUS_LED, OUTPUT);
  pinMode(SOIL_PIN, INPUT);
  pinMode(LDR_PIN, INPUT);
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
  publishTelemetry(false);
  digitalWrite(STATUS_LED, (WiFi.status() == WL_CONNECTED && mqttClient.connected()) ? HIGH : (millis() / 300) % 2);
}
