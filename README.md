# Multi-Node Smart Agriculture & Precision Irrigation System (IoT Project)

**Course:** ELC4015 – Selected Topics in Communications: Internet of Things (IoT)  
**Instructor:** Prof. Mahmoud El-Hadidi  
**Academic Year:** Fall Semester 2026 / 2027  
**Selected Topic:** **Topic 7 – Smart Agriculture System** (with Multi-Node Wireless Network & Autonomous Edge Gateway)

---

## 🌟 Project Overview

This project implements a complete, end-to-end **Distributed Multi-Node Smart Agriculture & Precision Irrigation System**. It features:
- **Node 1 (Field Crop Zone A):** ESP32 + DHT22 (Temp & Humidity) + Analog Capacitive Soil Moisture Sensor (Potentiometer) + LDR (Sunlight) + Solenoid Drip Irrigation Valve Relay.
- **Node 2 (Reservoir & Weather Station Zone B):** ESP32 + HC-SR04 Ultrasonic Water Depth Sensor + Digital Rain Sensor + DHT22 + Main Water Pump Relay + Low-Water Buzzer/LED Alarm.
- **Node 3 (Central Edge Gateway Hub):** ESP32 + 16x2 I2C LCD Display + Tri-Color Status LEDs + Emergency Pushbutton. It runs an autonomous edge rule engine coordinating pump and valve actuations based on multi-node conditions.
- **Cloud & Supervisory Dashboard:** Python Flask application + live MQTT bridge to `broker.hivemq.com` + modern responsive HTML5/Chart.js web dashboard with real-time graphs, event logs, and remote override switches.

---

## 📁 Repository Structure

```text
├── wokwi/
│   ├── node1_zoneA/             # Node 1: Zone A Crop Sensor Node
│   │   ├── sketch.ino           # ESP32 Arduino C++ firmware
│   │   ├── diagram.json         # Wokwi circuit diagram & wiring
│   │   └── libraries.txt        # Arduino library dependencies
│   ├── node2_zoneB/             # Node 2: Zone B Reservoir & Weather Node
│   │   ├── sketch.ino           # ESP32 Arduino C++ firmware
│   │   ├── diagram.json         # Wokwi circuit diagram & wiring
│   │   └── libraries.txt        # Arduino library dependencies
│   └── node3_gateway/           # Node 3: Central Edge Gateway Hub
│       ├── sketch.ino           # ESP32 Arduino C++ firmware with rule engine
│       ├── diagram.json         # Wokwi circuit diagram (16x2 LCD + LEDs + Button)
│       └── libraries.txt        # Arduino library dependencies
│
├── backend/
│   ├── app.py                   # Flask Web Server & MQTT Cloud Bridge
│   ├── virtual_multi_node_sim.py# Standalone Python Multi-Node Network Simulator
│   └── templates/
│       └── index.html           # Live interactive web dashboard (Chart.js)
│
├── docs/
│   ├── Technical_Report.md      # Full comprehensive Markdown technical report
│   ├── IoT_Smart_Agriculture_Final_Report.docx # Formatted Microsoft Word Report
│   └── generate_report_docx.py  # Automation script for docx generation
│
└── README.md                    # Project guide & quickstart manual
```

---

## 🚀 Quickstart: Running the System

### Option 1: Running the Complete System on Your PC (1-Click)

You can run the live Cloud Dashboard and Virtual Multi-Node Simulator immediately on your laptop without any hardware:

1. **Start the Cloud Dashboard Server:**
   Open a terminal in the project directory:
   ```bash
   python backend/app.py
   ```
   Open your browser at: **[http://localhost:5000](http://localhost:5000)**

2. **Start the Virtual Multi-Node Simulator:**
   Open a second terminal window:
   ```bash
   python backend/virtual_multi_node_sim.py
   ```
   *Watch all 3 nodes connect to the live HiveMQ broker, transmit telemetry, and observe the web dashboard charts and relays react in real time!*

---

### Option 2: Running in Wokwi Simulator

Each node can be simulated inside the free browser-based [Wokwi ESP32 Simulator](https://wokwi.com):

1. Open [https://wokwi.com/projects/new/esp32](https://wokwi.com/projects/new/esp32).
2. For each node (**Node 1**, **Node 2**, **Node 3**):
   - Replace the `sketch.ino` tab with the code from `wokwi/nodeX_.../sketch.ino`.
   - Click the `diagram.json` tab in Wokwi and replace its contents with `wokwi/nodeX_.../diagram.json`.
   - In the **Library Manager** tab in Wokwi, add:
     - `PubSubClient`
     - `ArduinoJson`
     - `DHT sensor library`
     - `LiquidCrystal I2C` (for Node 3)
   - Click the **Start Simulation (Play)** button.
3. Because all nodes connect to `Wokwi-GUEST` virtual Wi-Fi and communicate over the public `broker.hivemq.com:1883` broker on topic prefix `smartagri_elc4015/#`, **they communicate with each other in real-time across tabs** and sync with the Cloud Dashboard!

---

## 📊 Live Interactive Dashboard Features

- **Real-Time KPI Cards:** Instant readouts of Zone A Soil Moisture (%), Water Reservoir Level (%), Ambient Temperature (°C), Humidity (%RH), Sunlight (Lux), and Battery Voltage.
- **Dynamic Charts (Chart.js):**
  - Line graph of Soil Moisture vs. Reservoir Depth over time.
  - Line graph of Temperature & Humidity trends.
- **Multi-Node Grid:** Online/Offline indicators, raw sensor values, and individual node statuses.
- **Actuator Control Center:** Manual toggles for Solenoid Valve A and Main Water Pump.
- **Emergency Kill-Switch:** One-click global emergency halt triggering safety shutoffs across all field nodes.
- **Event Audit Log:** Real-time log table detailing all threshold crossings and autonomous edge decisions.

---

## 📑 Formal Technical Report

The formal technical report fulfills every single requirement from the course specification:
- View Markdown Report: [docs/Technical_Report.md](docs/Technical_Report.md)
- Download Microsoft Word Report: [docs/IoT_Smart_Agriculture_Final_Report.docx](docs/IoT_Smart_Agriculture_Final_Report.docx)
