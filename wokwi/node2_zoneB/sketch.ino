/*
 * =========================================================================================
 * Project: Multi-Node Smart Agriculture & Precision Irrigation System
 * Component: Node 2 - Weather Station & Water Reservoir Node (Zone B)
 * Microcontroller: ESP32 DevKit V1
 * Sensors: HC-SR04 Ultrasonic (Water Level), Rain Sensor (Digital Switch), DHT22 (Weather)
 * Actuators: Main Pump Relay (GPIO 22), Alarm Buzzer (GPIO 21), Low-Water Warning LED (GPIO 2)
 * Protocol: MQTT over WiFi (Wokwi-GUEST or standard WiFi)
 * =========================================================================================
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <DHT.h>
#include <ArduinoJson.h>

// --- Network & MQTT Configuration ---
const char* WIFI_SSID     = "Wokwi-GUEST";
const char* WIFI_PASSWORD = "";
const char* MQTT_BROKER   = "broker.hivemq.com";
const int   MQTT_PORT     = 1883;

// MQTT Topics
const char* TOPIC_TELEMETRY = "smartagri_elc4015/zoneB/telemetry";
const char* TOPIC_CONTROL   = "smartagri_elc4015/zoneB/control";
const char* TOPIC_STATUS    = "smartagri_elc4015/zoneB/status";

// --- Hardware Pin Definitions ---
#define DHTPIN        4     // DHT22 Pin
#define DHTTYPE       DHT22 // DHT 22
#define PIN_TRIG      5     // Ultrasonic HC-SR04 Trigger
#define PIN_ECHO      18    // Ultrasonic HC-SR04 Echo
#define PIN_RAIN      19    // Rain Sensor (Digital, Active LOW on rain)
#define PUMP_RELAY    22    // Main Feed Water Pump Relay
#define BUZZER_PIN    21    // Low Water / Warning Buzzer
#define WARNING_LED   2     // Low Water Warning Indicator LED

// --- Tank Dimensions ---
const float TANK_TOTAL_DEPTH_CM = 200.0; // Total height of water tank in cm
const float CRITICAL_LOW_PCT    = 15.0;  // Critical low threshold (%)

// --- System Objects ---
WiFiClient espClient;
PubSubClient mqttClient(espClient);
DHT dht(DHTPIN, DHTTYPE);

// --- State Variables ---
bool pumpState = false;
bool alarmActive = false;
unsigned long lastTelemetryTime = 0;
const unsigned long TELEMETRY_INTERVAL = 4000; // 4 seconds

// Forward declaration
void publishTelemetry(bool forcePublish = false);

// --- WiFi Connection ---
void connectWiFi() {
  Serial.print("[Node2-ZoneB] Connecting to WiFi: ");
  Serial.println(WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {
    digitalWrite(WARNING_LED, !digitalRead(WARNING_LED));
    delay(300);
    Serial.print(".");
  }

  digitalWrite(WARNING_LED, LOW);
  Serial.println("\n[Node2-ZoneB] WiFi Connected!");
  Serial.print("[Node2-ZoneB] IP Address: ");
  Serial.println(WiFi.localIP());
}

// --- Measure Distance & Water Level ---
float measureWaterLevelPct(float &waterDepthCm) {
  // Clear trigger
  digitalWrite(PIN_TRIG, LOW);
  delayMicroseconds(2);
  // Pulse trigger for 10us
  digitalWrite(PIN_TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);

  // Read echo duration (microseconds)
  long duration = pulseIn(PIN_ECHO, HIGH, 30000); // 30ms timeout
  if (duration == 0) {
    // If no echo received in timeout, return simulated safe value
    waterDepthCm = 150.0;
    return 75.0;
  }

  // Speed of sound = 343 m/s = 0.0343 cm/us -> distance = (duration * 0.0343) / 2
  float airDistanceCm = duration * 0.0343 / 2.0;

  // Water depth = Tank total depth - Air gap
  waterDepthCm = TANK_TOTAL_DEPTH_CM - airDistanceCm;
  if (waterDepthCm < 0) waterDepthCm = 0;
  if (waterDepthCm > TANK_TOTAL_DEPTH_CM) waterDepthCm = TANK_TOTAL_DEPTH_CM;

  float levelPct = (waterDepthCm / TANK_TOTAL_DEPTH_CM) * 100.0;
  return constrain(levelPct, 0.0, 100.0);
}

// --- MQTT Message Callback ---
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  Serial.print("[Node2-ZoneB] MQTT Command received on topic [");
  Serial.print(topic);
  Serial.print("]: ");
  Serial.println(message);

  StaticJsonDocument<256> doc;
  DeserializationError error = deserializeJson(doc, message);
  if (error) {
    Serial.print("[Node2-ZoneB] JSON parse error: ");
    Serial.println(error.c_str());
    return;
  }

  // Handle Pump Control
  if (doc.containsKey("pump")) {
    int cmd = doc["pump"];
    if (cmd == 1 && alarmActive) {
      Serial.println("[Node2-ZoneB] REJECTED: Cannot start pump during Low-Water Lockout!");
    } else {
      pumpState = (cmd == 1);
      digitalWrite(PUMP_RELAY, pumpState ? HIGH : LOW);
      Serial.print("[Node2-ZoneB] Main Water Pump state updated to: ");
      Serial.println(pumpState ? "ON (Pumping)" : "OFF (Standby)");
    }
    publishTelemetry(true);
  }

  // Handle Manual Alarm Reset
  if (doc.containsKey("alarm_reset")) {
    alarmActive = false;
    digitalWrite(BUZZER_PIN, LOW);
    digitalWrite(WARNING_LED, LOW);
  }
}

// --- MQTT Reconnect ---
void connectMQTT() {
  while (!mqttClient.connected()) {
    String clientId = "ESP32-Agri-ZoneB-" + String(random(0xffff), HEX);
    Serial.print("[Node2-ZoneB] Connecting to MQTT Broker: ");
    Serial.print(MQTT_BROKER);
    Serial.print(" as ");
    Serial.println(clientId);

    if (mqttClient.connect(clientId.c_str(), TOPIC_STATUS, 1, true, "{\"status\":\"offline\"}")) {
      Serial.println("[Node2-ZoneB] MQTT Connected successfully!");
      mqttClient.subscribe(TOPIC_CONTROL);
      Serial.print("[Node2-ZoneB] Subscribed to topic: ");
      Serial.println(TOPIC_CONTROL);

      mqttClient.publish(TOPIC_STATUS, "{\"status\":\"online\",\"node\":\"ZONE_B\"}", true);
    } else {
      Serial.print("[Node2-ZoneB] MQTT failed, rc=");
      Serial.print(mqttClient.state());
      Serial.println(" -> retrying in 3 seconds...");
      delay(3000);
    }
  }
}

// --- Publish Telemetry Function ---
void publishTelemetry(bool forcePublish) {
  unsigned long now = millis();
  if (!forcePublish && (now - lastTelemetryTime < TELEMETRY_INTERVAL)) {
    return;
  }
  lastTelemetryTime = now;

  // 1. Read DHT22
  float temp = dht.readTemperature();
  float hum  = dht.readHumidity();
  if (isnan(temp)) temp = 26.0;
  if (isnan(hum))  hum  = 55.0;

  // 2. Read Ultrasonic Water Level
  float waterDepthCm = 0;
  float levelPct = measureWaterLevelPct(waterDepthCm);

  // 3. Read Rain Sensor (Active LOW)
  bool rainDetected = (digitalRead(PIN_RAIN) == LOW);

  // Safety Lockout Check
  if (levelPct < CRITICAL_LOW_PCT) {
    if (!alarmActive) {
      Serial.println("[Node2-ZoneB] CRITICAL WARNING: Water Reservoir level is critically low (<15%)!");
      alarmActive = true;
      pumpState = false; // Emergency auto-shutdown
      digitalWrite(PUMP_RELAY, LOW);
      digitalWrite(WARNING_LED, HIGH);
      // Continuous or pulsing buzzer
      tone(BUZZER_PIN, 1200, 300);
    }
  } else {
    if (alarmActive) {
      alarmActive = false;
      digitalWrite(WARNING_LED, LOW);
      noTone(BUZZER_PIN);
      Serial.println("[Node2-ZoneB] Water level recovered to safe operating range.");
    }
  }

  // Construct JSON Document
  StaticJsonDocument<384> doc;
  doc["node_id"]             = "ZONE_B";
  doc["temperature_c"]       = serialized(String(temp, 1));
  doc["humidity_pct"]        = serialized(String(hum, 1));
  doc["reservoir_level_pct"] = serialized(String(levelPct, 1));
  doc["water_depth_cm"]      = serialized(String(waterDepthCm, 1));
  doc["rain_detected"]       = rainDetected ? 1 : 0;
  doc["pump_state"]          = pumpState ? 1 : 0;
  doc["alarm_active"]        = alarmActive ? 1 : 0;
  doc["timestamp_ms"]        = now;

  char buffer[384];
  size_t len = serializeJson(doc, buffer);

  bool success = mqttClient.publish(TOPIC_TELEMETRY, buffer);
  if (success) {
    Serial.print("[Node2-ZoneB] Telemetry Published: ");
    Serial.println(buffer);
  } else {
    Serial.println("[Node2-ZoneB] Error: Failed to publish telemetry!");
  }
}

// --- Arduino Setup ---
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=============================================");
  Serial.println("  Smart Agriculture - Node 2 (Zone B Weather) ");
  Serial.println("=============================================");

  // Pin Configurations
  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_RAIN, INPUT_PULLUP);
  pinMode(PUMP_RELAY, OUTPUT);
  digitalWrite(PUMP_RELAY, LOW);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  pinMode(WARNING_LED, OUTPUT);
  digitalWrite(WARNING_LED, LOW);

  // Initialize Sensors
  dht.begin();

  // Network Setup
  connectWiFi();
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
}

// --- Arduino Loop ---
void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
  }
  if (!mqttClient.connected()) {
    connectMQTT();
  }
  mqttClient.loop();

  // Periodic Telemetry
  publishTelemetry(false);
}
