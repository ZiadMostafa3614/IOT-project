/*
 * =========================================================================================
 * Project: Multi-Node Smart Agriculture & Precision Irrigation System
 * Component: Node 1 - Crop Monitoring & Soil Telemetry Node (Zone A)
 * Microcontroller: ESP32 DevKit V1
 * Sensors: DHT22 (Air Temp & Humidity), Analog Soil Moisture (Potentiometer), Light Sensor (LDR)
 * Actuators: Irrigation Solenoid Valve Relay (GPIO 23), Status Indicator LED (GPIO 2)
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
const char* TOPIC_TELEMETRY = "smartagri_elc4015/zoneA/telemetry";
const char* TOPIC_CONTROL   = "smartagri_elc4015/zoneA/control";
const char* TOPIC_STATUS    = "smartagri_elc4015/zoneA/status";

// --- Hardware Pin Definitions ---
#define DHTPIN        15    // DHT22 Data pin
#define DHTTYPE       DHT22 // DHT 22 (AM2302)
#define SOIL_PIN      34    // ADC pin for Soil Moisture (Potentiometer)
#define LDR_PIN       35    // ADC pin for Light Sensor (LDR)
#define VALVE_RELAY   23    // Irrigation Solenoid Valve Relay
#define STATUS_LED    2     // Built-in status LED

// --- System Objects ---
WiFiClient espClient;
PubSubClient mqttClient(espClient);
DHT dht(DHTPIN, DHTTYPE);

// --- State Variables ---
bool valveState = false;
unsigned long lastTelemetryTime = 0;
const unsigned long TELEMETRY_INTERVAL = 4000; // 4 seconds telemetry interval

// Forward declaration
void publishTelemetry(bool forcePublish = false);

// --- WiFi Connection ---
void connectWiFi() {
  Serial.print("[Node1-ZoneA] Connecting to WiFi: ");
  Serial.println(WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {
    digitalWrite(STATUS_LED, !digitalRead(STATUS_LED));
    delay(300);
    Serial.print(".");
  }

  digitalWrite(STATUS_LED, HIGH);
  Serial.println("\n[Node1-ZoneA] WiFi Connected!");
  Serial.print("[Node1-ZoneA] IP Address: ");
  Serial.println(WiFi.localIP());
}

// --- MQTT Message Callback ---
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  Serial.print("[Node1-ZoneA] MQTT Command received on topic [");
  Serial.print(topic);
  Serial.print("]: ");
  Serial.println(message);

  // Parse JSON command
  StaticJsonDocument<256> doc;
  DeserializationError error = deserializeJson(doc, message);
  if (error) {
    Serial.print("[Node1-ZoneA] JSON parse error: ");
    Serial.println(error.c_str());
    return;
  }

  // Handle Valve Control
  if (doc.containsKey("valve")) {
    int cmd = doc["valve"];
    valveState = (cmd == 1);
    digitalWrite(VALVE_RELAY, valveState ? HIGH : LOW);
    Serial.print("[Node1-ZoneA] Irrigation Valve state updated to: ");
    Serial.println(valveState ? "OPEN (Active)" : "CLOSED (Idle)");

    // Publish state confirmation
    publishTelemetry(true);
  }
}

// --- MQTT Reconnect ---
void connectMQTT() {
  while (!mqttClient.connected()) {
    String clientId = "ESP32-Agri-ZoneA-" + String(random(0xffff), HEX);
    Serial.print("[Node1-ZoneA] Connecting to MQTT Broker: ");
    Serial.print(MQTT_BROKER);
    Serial.print(" as ");
    Serial.println(clientId);

    if (mqttClient.connect(clientId.c_str(), TOPIC_STATUS, 1, true, "{\"status\":\"offline\"}")) {
      Serial.println("[Node1-ZoneA] MQTT Connected successfully!");
      mqttClient.subscribe(TOPIC_CONTROL);
      Serial.print("[Node1-ZoneA] Subscribed to topic: ");
      Serial.println(TOPIC_CONTROL);

      // Publish Online Announcement
      mqttClient.publish(TOPIC_STATUS, "{\"status\":\"online\",\"node\":\"ZONE_A\"}", true);
    } else {
      Serial.print("[Node1-ZoneA] MQTT connection failed, rc=");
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
  if (isnan(temp)) temp = 25.0; // Fallback defaults if sensor warm-up
  if (isnan(hum))  hum  = 60.0;

  // 2. Read Analog Soil Moisture (Simulated with Potentiometer 0-4095)
  // Turning knob right (higher ADC) = wetter soil (0-100%)
  int rawSoil = analogRead(SOIL_PIN);
  float soilMoisturePct = map(rawSoil, 0, 4095, 0, 100);
  soilMoisturePct = constrain(soilMoisturePct, 0.0, 100.0);

  // 3. Read Analog Light Sensor LDR
  int rawLdr = analogRead(LDR_PIN);
  float lightPct = map(rawLdr, 0, 4095, 0, 100);
  lightPct = constrain(lightPct, 0.0, 100.0);
  float estimatedLux = (lightPct / 100.0) * 1200.0; // Estimated lux

  // Construct JSON Document
  StaticJsonDocument<320> doc;
  doc["node_id"]          = "ZONE_A";
  doc["temperature_c"]    = serialized(String(temp, 1));
  doc["humidity_pct"]     = serialized(String(hum, 1));
  doc["soil_moisture_pct"]= serialized(String(soilMoisturePct, 1));
  doc["light_pct"]        = serialized(String(lightPct, 1));
  doc["estimated_lux"]    = (int)estimatedLux;
  doc["valve_state"]      = valveState ? 1 : 0;
  doc["battery_volts"]    = 3.95;
  doc["timestamp_ms"]     = now;

  char buffer[320];
  size_t len = serializeJson(doc, buffer);

  bool success = mqttClient.publish(TOPIC_TELEMETRY, buffer);
  if (success) {
    Serial.print("[Node1-ZoneA] Telemetry Published: ");
    Serial.println(buffer);
  } else {
    Serial.println("[Node1-ZoneA] Error: Failed to publish telemetry!");
  }
}

// --- Arduino Setup ---
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=============================================");
  Serial.println("  Smart Agriculture - Node 1 (Zone A Crop)   ");
  Serial.println("=============================================");

  // Pin Configurations
  pinMode(VALVE_RELAY, OUTPUT);
  digitalWrite(VALVE_RELAY, LOW); // Default Valve Closed
  pinMode(STATUS_LED, OUTPUT);
  digitalWrite(STATUS_LED, LOW);
  pinMode(SOIL_PIN, INPUT);
  pinMode(LDR_PIN, INPUT);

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

  // Publish routine telemetry
  publishTelemetry(false);
}
