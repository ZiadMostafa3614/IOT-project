/*
 * =========================================================================================
 * Project: Multi-Node Smart Agriculture & Precision Irrigation System
 * Component: Node 3 - Central Edge Gateway & Master Controller Unit
 * Microcontroller: ESP32 DevKit V1
 * Peripherals: 16x2 I2C LCD Display, RGB Status LEDs, Manual Emergency Button
 * Protocol: MQTT over WiFi (Wokwi-GUEST or standard WiFi)
 * Purpose: Aggregates multi-node telemetry, executes local edge automation
 * rules, controls distributed actuators, displays real-time statistics, bridges
 * to cloud.
 * =========================================================================================
 */

#include <ArduinoJson.h>
#include <LiquidCrystal_I2C.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <Wire.h>

// --- Network & MQTT Configuration ---
const char *WIFI_SSID = "Wokwi-GUEST";
const char *WIFI_PASSWORD = "";
const char *MQTT_BROKER = "broker.hivemq.com";
const int MQTT_PORT = 1883;

// Topics Subscribed
const char *TOPIC_ZONE_A_TELEM = "smartagri_elc4015/zoneA/telemetry";
const char *TOPIC_ZONE_B_TELEM = "smartagri_elc4015/zoneB/telemetry";
const char *TOPIC_OVERRIDE = "smartagri_elc4015/gateway/override";

// Topics Published
const char *TOPIC_ZONE_A_CMD = "smartagri_elc4015/zoneA/control";
const char *TOPIC_ZONE_B_CMD = "smartagri_elc4015/zoneB/control";
const char *TOPIC_GATEWAY_STAT = "smartagri_elc4015/gateway/telemetry";

// --- Hardware Pin Definitions ---
#define LED_GREEN 19  // Status: Normal Monitoring
#define LED_YELLOW 18 // Status: Active Irrigation (Pump/Valve running)
#define LED_RED 5     // Status: Alert / Lockout / Rain
#define BTN_EMERG 15  // Emergency Stop / Manual Toggle Button

// --- System Objects ---
WiFiClient espClient;
PubSubClient mqttClient(espClient);
LiquidCrystal_I2C lcd(0x27, 16, 2); // 16 cols x 2 rows, I2C address 0x27

// --- Multi-Node Cached Telemetry ---
struct ZoneAData {
  float temp = 0.0;
  float hum = 0.0;
  float soilMoisture = 50.0;
  float lightPct = 0.0;
  int valveState = 0;
  bool isOnline = false;
  unsigned long lastSeen = 0;
} zoneA;

struct ZoneBData {
  float temp = 0.0;
  float hum = 0.0;
  float reservoirLevel = 80.0;
  float waterDepthCm = 160.0;
  int rainDetected = 0;
  int pumpState = 0;
  int alarmActive = 0;
  bool isOnline = false;
  unsigned long lastSeen = 0;
} zoneB;

// System Automation State
bool emergencyStop = false;
bool autoMode = true;
unsigned long lastDisplayCycle = 0;
int displayPage = 0;
unsigned long lastDecisionRun = 0;
unsigned long lastGatewayPub = 0;

// Button Debounce
int lastButtonState = HIGH;
unsigned long lastDebounceTime = 0;

// --- WiFi Connection ---
void connectWiFi() {
  Serial.print("[Gateway] Connecting to WiFi: ");
  Serial.println(WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {
    delay(300);
    Serial.print(".");
  }

  Serial.println("\n[Gateway] WiFi Connected! IP: " +
                 WiFi.localIP().toString());
}

// --- Status LED Helper ---
void setStatusLEDs(bool green, bool yellow, bool red) {
  digitalWrite(LED_GREEN, green ? HIGH : LOW);
  digitalWrite(LED_YELLOW, yellow ? HIGH : LOW);
  digitalWrite(LED_RED, red ? HIGH : LOW);
}

// --- Send Actuator Command ---
void sendZoneAValveCommand(int state) {
  if (zoneA.valveState == state)
    return; // avoid duplicate commands
  zoneA.valveState = state;
  StaticJsonDocument<128> doc;
  doc["valve"] = state;
  char buf[128];
  serializeJson(doc, buf);
  mqttClient.publish(TOPIC_ZONE_A_CMD, buf);
  Serial.printf("[Gateway -> Zone A] Command sent: Valve %s\n",
                state ? "OPEN" : "CLOSED");
}

void sendZoneBPumpCommand(int state) {
  if (zoneB.pumpState == state)
    return;
  zoneB.pumpState = state;
  StaticJsonDocument<128> doc;
  doc["pump"] = state;
  char buf[128];
  serializeJson(doc, buf);
  mqttClient.publish(TOPIC_ZONE_B_CMD, buf);
  Serial.printf("[Gateway -> Zone B] Command sent: Pump %s\n",
                state ? "ON" : "OFF");
}

// --- Edge Automation Engine ---
void executeEdgeDecisions() {
  unsigned long now = millis();
  if (now - lastDecisionRun < 1500)
    return; // Run every 1.5 seconds
  lastDecisionRun = now;

  // Rule 0: Emergency Stop Overrides Everything
  if (emergencyStop) {
    sendZoneAValveCommand(0);
    sendZoneBPumpCommand(0);
    setStatusLEDs(false, false, true); // Red LED
    return;
  }

  // Rule 1: Water Reservoir Critical Low Level (< 15%)
  if (zoneB.reservoirLevel < 15.0) {
    Serial.println("[Gateway-Logic] SAFETY LOCKOUT: Reservoir level < 15%. "
                   "Shutting down irrigation!");
    sendZoneAValveCommand(0);
    sendZoneBPumpCommand(0);
    setStatusLEDs(false, false, true); // Red LED Alert
    return;
  }

  // Rule 2: Rain Detected Interlock
  if (zoneB.rainDetected == 1) {
    Serial.println("[Gateway-Logic] RAIN INHIBIT: Rain detected by Zone B "
                   "weather station. Skipping irrigation.");
    sendZoneAValveCommand(0);
    sendZoneBPumpCommand(0);
    setStatusLEDs(false, false,
                  true); // Red LED Alert: Irrigation blocked due to rain
    return;
  }

  // Rule 3: Autonomous Soil Moisture Driven Precision Irrigation
  if (zoneA.soilMoisture < 35.0) {
    // Soil is parched: activate Valve A and Main Pump
    Serial.printf("[Gateway-Logic] IRRIGATION TRIGGERED: Zone A Moisture = "
                  "%.1f%% (< 35%%)\n",
                  zoneA.soilMoisture);
    sendZoneAValveCommand(1);
    sendZoneBPumpCommand(1);
    setStatusLEDs(false, true, false); // Yellow: Irrigating
  } else if (zoneA.soilMoisture >= 65.0) {
    // Soil target reached: stop irrigation
    if (zoneA.valveState == 1 || zoneB.pumpState == 1) {
      Serial.printf("[Gateway-Logic] IRRIGATION SATISFIED: Zone A Moisture = "
                    "%.1f%% (>= 65%%)\n",
                    zoneA.soilMoisture);
      sendZoneAValveCommand(0);
      sendZoneBPumpCommand(0);
    }
    setStatusLEDs(true, false, false); // Green: Normal
  } else {
    // Normal steady state
    if (zoneA.valveState == 1) {
      setStatusLEDs(false, true, false);
    } else {
      setStatusLEDs(true, false, false);
    }
  }
}

// --- MQTT Message Callback ---
void mqttCallback(char *topic, byte *payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++)
    message += (char)payload[i];

  StaticJsonDocument<512> doc;
  DeserializationError err = deserializeJson(doc, message);
  if (err)
    return;

  // Zone A Telemetry
  if (String(topic) == TOPIC_ZONE_A_TELEM) {
    zoneA.temp = doc["temperature_c"];
    zoneA.hum = doc["humidity_pct"];
    zoneA.soilMoisture = doc["soil_moisture_pct"];
    zoneA.lightPct = doc["light_pct"];
    zoneA.valveState = doc["valve_state"];
    zoneA.isOnline = true;
    zoneA.lastSeen = millis();
    Serial.printf(
        "[Gateway <- ZoneA] Moist: %.1f%% | Temp: %.1fC | Valve: %d\n",
        zoneA.soilMoisture, zoneA.temp, zoneA.valveState);
  }

  // Zone B Telemetry
  else if (String(topic) == TOPIC_ZONE_B_TELEM) {
    zoneB.temp = doc["temperature_c"];
    zoneB.hum = doc["humidity_pct"];
    zoneB.reservoirLevel = doc["reservoir_level_pct"];
    zoneB.waterDepthCm = doc["water_depth_cm"];
    zoneB.rainDetected = doc["rain_detected"];
    zoneB.pumpState = doc["pump_state"];
    zoneB.alarmActive = doc["alarm_active"];
    zoneB.isOnline = true;
    zoneB.lastSeen = millis();
    Serial.printf(
        "[Gateway <- ZoneB] Reservoir: %.1f%% | Rain: %d | Pump: %d\n",
        zoneB.reservoirLevel, zoneB.rainDetected, zoneB.pumpState);
  }

  // Cloud Dashboard Emergency Override
  else if (String(topic) == TOPIC_OVERRIDE) {
    if (doc.containsKey("emergency_stop")) {
      emergencyStop = (doc["emergency_stop"] == 1);
      Serial.printf("[Gateway <- Cloud] Emergency Stop set to: %d\n",
                    emergencyStop);
    }
  }
}

// --- MQTT Reconnect ---
void connectMQTT() {
  while (!mqttClient.connected()) {
    String clientId = "ESP32-Agri-Gateway-" + String(random(0xffff), HEX);
    Serial.print("[Gateway] Connecting to MQTT Broker: ");
    Serial.println(MQTT_BROKER);

    if (mqttClient.connect(clientId.c_str())) {
      Serial.println("[Gateway] MQTT Connected!");
      mqttClient.subscribe(TOPIC_ZONE_A_TELEM);
      mqttClient.subscribe(TOPIC_ZONE_B_TELEM);
      mqttClient.subscribe(TOPIC_OVERRIDE);
      Serial.println(
          "[Gateway] Subscribed to Zone A, Zone B, and Override topics.");
    } else {
      Serial.print("[Gateway] MQTT fail rc=");
      Serial.print(mqttClient.state());
      Serial.println(" -> retry in 3s...");
      delay(3000);
    }
  }
}

// --- LCD Screen Update Function ---
void updateLCDDisplay() {
  unsigned long now = millis();
  if (now - lastDisplayCycle < 2500)
    return; // Cycle screen every 2.5 seconds
  lastDisplayCycle = now;

  lcd.clear();

  if (emergencyStop) {
    lcd.setCursor(0, 0);
    lcd.print("! EMERGENCY STOP !");
    lcd.setCursor(0, 1);
    lcd.print("SYSTEM HALTED   ");
    return;
  }

  displayPage = (displayPage + 1) % 3;

  if (displayPage == 0) {
    // Screen 1: Zone A Crop & Soil Telemetry
    lcd.setCursor(0, 0);
    char l1[17];
    snprintf(l1, sizeof(l1), "ZnA Moist:%4.1f%%", zoneA.soilMoisture);
    lcd.print(l1);

    lcd.setCursor(0, 1);
    char l2[17];
    snprintf(l2, sizeof(l2), "T:%2.0fC Vlv:%s", zoneA.temp,
             zoneA.valveState ? "ON" : "OFF");
    lcd.print(l2);
  } else if (displayPage == 1) {
    // Screen 2: Zone B Water Tank & Rain
    lcd.setCursor(0, 0);
    char l1[17];
    snprintf(l1, sizeof(l1), "Tank Lvl:%4.1f%%", zoneB.reservoirLevel);
    lcd.print(l1);

    lcd.setCursor(0, 1);
    char l2[17];
    snprintf(l2, sizeof(l2), "Rain:%s Pmp:%s",
             zoneB.rainDetected ? "YES" : "NO ",
             zoneB.pumpState ? "ON" : "OFF");
    lcd.print(l2);
  } else {
    // Screen 3: Gateway System Health
    lcd.setCursor(0, 0);
    lcd.print("EDGE GATEWAY HUB");
    lcd.setCursor(0, 1);
    if (zoneB.reservoirLevel < 15.0) {
      lcd.print("ALARM: LOW WATER");
    } else if (zoneB.rainDetected) {
      lcd.print("STATUS: RAIN STOP");
    } else if (zoneA.valveState && zoneB.pumpState) {
      lcd.print("IRRIGATION RUNNING");
    } else {
      lcd.print("SYSTEM: READY OK");
    }
  }
}

// --- Publish Gateway Diagnostics ---
void publishGatewayTelemetry() {
  unsigned long now = millis();
  if (now - lastGatewayPub < 5000)
    return; // every 5 seconds
  lastGatewayPub = now;

  StaticJsonDocument<384> doc;
  doc["gateway_id"] = "GATEWAY_CENTRAL";
  doc["emergency_stop"] = emergencyStop ? 1 : 0;
  doc["zoneA_online"] = (now - zoneA.lastSeen < 12000) ? 1 : 0;
  doc["zoneB_online"] = (now - zoneB.lastSeen < 12000) ? 1 : 0;
  doc["active_irrigation"] = (zoneA.valveState && zoneB.pumpState) ? 1 : 0;
  doc["uptime_sec"] = (int)(now / 1000);

  char buffer[384];
  serializeJson(doc, buffer);
  mqttClient.publish(TOPIC_GATEWAY_STAT, buffer);
}

// --- Check Manual Emergency Button ---
void handleEmergencyButton() {
  int reading = digitalRead(BTN_EMERG);
  if (reading != lastButtonState) {
    lastDebounceTime = millis();
  }

  if ((millis() - lastDebounceTime) > 50) {
    static int buttonState = HIGH;
    if (reading != buttonState) {
      buttonState = reading;
      if (buttonState == LOW) { // Button Pressed
        emergencyStop = !emergencyStop;
        Serial.printf(
            "[Gateway] Physical Emergency Button toggled! Stop = %s\n",
            emergencyStop ? "ACTIVE" : "CLEARED");
      }
    }
  }
  lastButtonState = reading;
}

// --- Arduino Setup ---
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=============================================");
  Serial.println("  Smart Agriculture - Node 3 (Edge Gateway)  ");
  Serial.println("=============================================");

  // Pin Configurations
  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_RED, OUTPUT);
  pinMode(BTN_EMERG, INPUT_PULLUP);

  setStatusLEDs(false, false, true); // Red during boot

  // Initialize LCD
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("IoT Agri Gateway");
  lcd.setCursor(0, 1);
  lcd.print("Booting Network...");

  // Setup Network
  connectWiFi();

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("WiFi Connected!");
  lcd.setCursor(0, 1);
  lcd.print(WiFi.localIP().toString());
  delay(1000);

  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);

  setStatusLEDs(true, false, false); // Green: Ready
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

  // Edge Controller Tasks
  handleEmergencyButton();
  executeEdgeDecisions();
  updateLCDDisplay();
  publishGatewayTelemetry();
}
