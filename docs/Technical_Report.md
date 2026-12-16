# Multi-Node Smart Agriculture & Precision Irrigation System
## Comprehensive Technical Project Report

**Course:** ELC4015 – Selected Topics in Communications: Internet of Things (IoT)  
**Instructor:** Prof. Mahmoud El-Hadidi  
**Academic Year:** Fall Semester 2026 / 2027  
**Department:** Electronics and Electrical Communications Engineering  
**Project Topic Selected:** Topic 7 – Smart Agriculture System (Multi-Node Network Architecture)

---

## Executive Summary

Global agricultural sustainability and food security face unprecedented challenges driven by escalating water scarcity, climate volatility, and rapid population growth. Traditional irrigation techniques rely heavily on uniform scheduling or manual intervention, often resulting in massive water wastage (up to 50% through runoff and evaporation), over-irrigation-induced soil degradation, and high operational labor costs. 

To resolve these challenges, this project presents the end-to-end design, implementation, and simulation of a **Distributed Multi-Node Smart Agriculture & Precision Irrigation System**. The architecture integrates a low-power, multi-node edge sensor network, an intelligent local edge gateway controller, and a cloud-based real-time telemetry and supervisory control dashboard.

The system is partitioned into three physical/logical nodes:
1. **Node 1 (Field Crop Zone A):** An ESP32-based autonomous sensor node monitoring volumetric soil moisture, ambient temperature, relative humidity, and incident sunlight. It directly actuates a local low-voltage drip irrigation solenoid valve.
2. **Node 2 (Water Reservoir & Weather Station Zone B):** An ESP32-based environmental monitoring node utilizing an HC-SR04 ultrasonic transducer for non-contact water level tracking in the primary irrigation storage tank, a digital precipitation/rain detector, and atmospheric sensors. It manages the main feed water pump and features local acoustic/visual alarm annunciators for low-water lockout prevention.
3. **Node 3 (Central Edge Gateway & Master Controller):** An intelligent edge node equipped with an I2C 16x2 LCD display, visual tri-color status indicators, and an emergency override mechanism. The gateway runs a real-time autonomous rule engine that cross-references soil moisture deficits against local weather conditions and water availability before orchestrating distributed pump/valve actuations over the publish-subscribe message broker.
4. **Cloud & MMI Supervisory Layer:** A responsive web application built with Flask, WebSockets/REST, and Chart.js communicating via MQTT over TCP/IP, providing farmers and agronomists with live telemetry graphs, historical analytics, automated fault alarms, and manual actuator overrides from any internet-connected device.

The complete system has been fully designed, programmed, and validated using both **Wokwi Simulation Tool** (with virtual ESP32 hardware, realistic sensor wirings, and live cloud MQTT bridging via `Wokwi-GUEST`) and a concurrent Python multi-node telemetry emulator. All hardware schematics, payload byte structures, protocol justifications, datasheets, firmware listings, cybersecurity measures, and simulation procedures are documented in detail within this report.

---

## Table of Contents
1. Functions to be Performed by the Selected IoT Application
2. Type of Data to be Collected
3. Information to be Presented to the End-User
4. Schematic Diagram for the Overall System
   - 4.1 Physical System Layout & Deployed Components
   - 4.2 Sensor & Actuator Placements
   - 4.3 Gateway Topology & Locations
   - 4.4 Communication Techniques & Justifications
   - 4.5 Software Protocols & Component Placement
   - 4.6 Backend Server & Storage Architecture
   - 4.7 Man-Machine Interface (MMI) Architecture
5. Brand / Model / Datasheet for Deployed Components
6. Software Modules Developed for Data Supervision, Query, and Delivery
7. Security Services for Safe Operation
8. Simulation Details & Validation
   - 8.1 Simulation Software & Environment Setup
   - 8.2 Component Interconnections & Schematics (diagram.json)
   - 8.3 Simulation Parameters
   - 8.4 Simulation Execution & Verification
   - 8.5 End-User Web Dashboard Results
9. References

---

## 1. Functions to be Performed by the Selected IoT Application

The Multi-Node Smart Agriculture System executes the following primary and secondary autonomous functions:

1. **Continuous Multi-Zone Microclimate & Soil Telemetry Acquisition:**
   - Accurately measures volumetric soil water content in crop root zones to detect crop water stress before irreversible wilting occurs.
   - Monitors ambient air temperature, relative humidity, and solar radiation to compute vapor pressure deficits and potential evapotranspiration rates.
   - Tracks irrigation water reservoir storage capacity in real time to prevent dry-run damage to hydraulic pumps.
   - Detects real-time precipitation events to prevent redundant irrigation during natural rainfall.

2. **Autonomous Precision Irrigation Control:**
   - Executes closed-loop precision drip irrigation based on dynamic thresholds (e.g., auto-triggering irrigation when soil moisture falls below 35% and shutting off once moisture reaches 65%).
   - Implements multi-node cross-interlocking: the edge gateway verifies that the water reservoir is sufficiently filled (>15%) and that no rain is currently falling before commanding the main pump and zone solenoid valve to open.

3. **Emergency Interlocking & Pump Protection:**
   - Hardware/software level low-water lockout: instantly halts all pumping operations when reservoir level drops below 15% to eliminate air suction and motor burnout.
   - Local acoustic and visual alarms trigger immediately at the reservoir node to alert on-site farm staff.

4. **Multi-Node Wireless Connectivity & Edge Coordination:**
   - Field nodes transmit periodic JSON-formatted telemetry to the central gateway and cloud over standard MQTT message buses.
   - The central gateway maintains an on-site 16x2 alphanumeric LCD display showing cyclical zone statistics and network health, operating autonomously even during temporary cloud internet disconnections.

5. **Remote Cloud Supervision & Manual Override:**
   - Delivers real-time data streaming to a centralized web-based dashboard accessible via smartphones, tablets, or computers.
   - Grants operators manual remote override capability to open/close valves or trigger a global emergency kill-switch.

---

## 2. Type of Data to be Collected

The following table specifies all telemetry and status parameters collected across the multi-node network, including data types, engineering units, raw byte sizes, and sampling frequencies:

| Parameter Name | Sensing Source | Data Type | Engineering Units | Payload Size (Bytes) | Sampling & Reporting Frequency | Measurement Range |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Soil Moisture Content** | Capacitive Soil Sensor (ADC1_CH6) | Float (1 decimal) | Percent (%) | 4 Bytes (raw float) / 5 Bytes (JSON string) | Every 4 seconds | 0.0% – 100.0% |
| **Ambient Air Temperature** | DHT22 / AM2302 (Digital 1-Wire) | Float (1 decimal) | Degrees Celsius (°C) | 4 Bytes / 4 Bytes (JSON string) | Every 4 seconds | -40.0°C to +80.0°C (±0.5°C) |
| **Relative Air Humidity** | DHT22 / AM2302 (Digital 1-Wire) | Float (1 decimal) | Percent (%RH) | 4 Bytes / 4 Bytes (JSON string) | Every 4 seconds | 0.0% to 100.0% (±2%RH) |
| **Solar Light Intensity** | Photoresistor LDR (ADC1_CH7) | Unsigned Integer | Lux (lx) | 2 Bytes / 4 Bytes (JSON string) | Every 4 seconds | 0 to 1,200 Lux |
| **Zone A Valve State** | Solenoid Relay Output Monitor | Integer / Boolean | Discrete Flag (0/1) | 1 Byte / 1 Byte (JSON string) | On-change & every 4s | 0 = Closed, 1 = Open |
| **Node 1 Battery Voltage** | Internal ADC / Battery Divider | Float (2 decimals) | Volts (V) | 4 Bytes / 4 Bytes (JSON string) | Every 60 seconds | 3.00 V – 4.20 V |
| **Reservoir Water Level** | HC-SR04 Ultrasonic Sensor | Float (1 decimal) | Percent (%) | 4 Bytes / 5 Bytes (JSON string) | Every 4 seconds | 0.0% – 100.0% |
| **Reservoir Water Depth** | HC-SR04 Echo Timing calculation | Float (1 decimal) | Centimeters (cm) | 4 Bytes / 5 Bytes (JSON string) | Every 4 seconds | 0.0 cm – 200.0 cm |
| **Precipitation / Rain Flag** | Resistive Rain Sensor (Digital comparator) | Integer / Boolean | Binary Flag (0/1) | 1 Byte / 1 Byte (JSON string) | Instant on-change & 4s | 0 = Dry, 1 = Rain Active |
| **Main Feed Pump State** | Power Relay Output Monitor | Integer / Boolean | Discrete Flag (0/1) | 1 Byte / 1 Byte (JSON string) | On-change & every 4s | 0 = OFF, 1 = PUMPING |
| **Low-Water Alarm State** | Software Threshold Comparator | Integer / Boolean | Binary Flag (0/1) | 1 Byte / 1 Byte (JSON string) | Instant on-change & 4s | 0 = OK, 1 = ALARM ACTIVE |
| **Gateway Uptime** | ESP32 `millis()` timer | Unsigned Long | Seconds (s) | 4 Bytes / 6 Bytes (JSON string) | Every 5 seconds | 0 to 4,294,967 seconds |
| **Emergency Stop Status** | Hardware/Software E-Stop Flag | Integer / Boolean | Binary Flag (0/1) | 1 Byte / 1 Byte (JSON string) | On-change & every 5s | 0 = Normal, 1 = HALTED |

### Data Volume & Bandwidth Analysis:
- **Node 1 Telemetry Payload:** ~180 Bytes per JSON packet. At a 4-second transmission interval, bandwidth consumption is ~45 Bytes/sec (~3.8 MB/day).
- **Node 2 Telemetry Payload:** ~200 Bytes per JSON packet. Bandwidth consumption is ~50 Bytes/sec (~4.3 MB/day).
- **Gateway Telemetry Payload:** ~140 Bytes per JSON packet every 5 seconds (~2.4 MB/day).
- **Total Network Throughput:** < 120 Bytes/sec, making the system ideal for low-bandwidth cellular (NB-IoT/LTE-M) or rural Wi-Fi networks.

---

## 3. Information to be Presented to the End-User

Information is disseminated to end-users across two dedicated interfaces: an on-site physical Man-Machine Interface (MMI) and a remote cloud dashboard.

### 3.1 Data Presentation Formats
1. **Interactive Real-Time Trend Charts:**
   - Continuous time-series graph tracking volumetric soil moisture (%) versus water reservoir storage level (%) over time.
   - Dual-axis climate graph tracking ambient temperature (°C) and relative humidity (%RH) with 1-minute historical rollups.
2. **Tabular Displays & Node Diagnostics:**
   - Multi-Node Status Grid displaying node connectivity status (Online / Offline), IP addresses, RSSI signal strength, battery health, and sensor operational integrity.
   - Actuator Audit Log recording exact timestamps, initiating trigger (Autonomous Rule vs. Manual Cloud Override), and operational duration for all pumps and valves.
3. **Real-Time KPI Cards & Gauges:**
   - Instant visual gauge displays indicating soil moisture status (Color-coded: Red < 35% dry, Green 35–65% optimal, Blue > 65% saturated).
   - Dynamic fill-level reservoir progress bar with critical reserve warnings (< 15%).

### 3.2 Nature of Alarms and Notifications
The system implements a tiered alert management hierarchy:

| Alert Level | Trigger Condition | Notification Channels | Visual & Acoustic Feedback | Remedial Action Enforced |
| :--- | :--- | :--- | :--- | :--- |
| **CRITICAL ALARM** | Reservoir Level < 15% | - Cloud Dashboard Banner (Red)<br>- SMS / Push Alert to Farmer<br>- Local MMI Alert | - Local 1.2 kHz Piezo Buzzer tone<br>- Flashing Red LED on Node 2 & Gateway<br>- LCD: `ALARM: LOW WATER` | Immediate hard cutoff of Main Pump and Zone A Valve; prevents motor burnout. |
| **WEATHER ALERT** | Rain Sensor Detected (`rain == 1`) | - Cloud Dashboard Badge (Amber)<br>- Event Log entry | - Gateway Amber/Yellow LED<br>- LCD: `STATUS: RAIN STOP` | Inhibits irrigation activation despite dry soil conditions; saves water. |
| **WATER STRESS** | Soil Moisture < 35% (Dry) | - Dashboard Yellow Notification<br>- Event Log entry | - Gateway LCD: `ZnA Moist: Low`<br>- Actuator Blue/Yellow LED | Autonomous start of irrigation cycle if reservoir > 15% and rain == 0. |
| **EMERGENCY STOP** | E-Stop Button Pressed or Cloud Kill-Switch | - Urgent Pop-up Modal<br>- High-priority Log | - Flashing Red LEDs<br>- LCD: `! EMERGENCY STOP !` | Absolute override: forces all pumps and valves to safely de-energize. |

---

## 4. Schematic Diagram for the Overall System

### 4.1 Physical System Layout
```
+-----------------------------------------------------------------------------------+
|                        PHYSICAL FARM SYSTEM TOPOLOGY                              |
|                                                                                   |
|   +-----------------------+                    +------------------------------+   |
|   |   ZONE A: CROP FIELD  |                    |  ZONE B: RESERVOIR & WEATHER |   |
|   |                       |                    |                              |   |
|   |  [Soil Moisture ADC]  |                    |  [HC-SR04 Ultrasonic Sensor] |   |
|   |  [DHT22 Microclimate] |                    |  [Rain Detection Sensor]     |   |
|   |  [LDR Sunlight]       |                    |  [DHT22 Atmospheric Sensor]  |   |
|   |                       |                    |                              |   |
|   |  +-----------------+  |                    |  +------------------------+  |   |
|   |  | NODE 1 (ESP32)  |  |                    |  |   NODE 2 (ESP32)       |  |   |
|   |  +--------+--------+  |                    |  +-----------+------------+  |   |
|   |           |           |                    |              |               |   |
|   |   [Solenoid Valve A]  |                    |     [Main Feed Pump]         |   |
|   |           ^           |                    |     [Acoustic Buzzer]        |   |
|   +-----------|-----------+                    +--------------|---------------+   |
|               | (Drip Line)                                   | (Main Water)      |
|               +=================[ WATER PIPELINE ]============+                   |
|                                                                                   |
|                                       ^                                           |
|                                       | Wireless WiFi / MQTT                      |
|                                       v                                           |
|                   +---------------------------------------+                       |
|                   |   NODE 3: CENTRAL EDGE GATEWAY        |                       |
|                   |   (ESP32 + 16x2 I2C LCD + LEDs)       |                       |
|                   |   - Autonomous Rule Engine            |                       |
|                   |   - Physical Emergency Button         |                       |
|                   +-------------------+-------------------+                       |
|                                       |                                           |
|                                       | Internet Gateway (TCP/IP)                 |
|                                       v                                           |
|                   +---------------------------------------+                       |
|                   |         CLOUD / BACKEND SERVER        |                       |
|                   |   - MQTT Message Broker (HiveMQ)      |                       |
|                   |   - Flask Python Application Server   |                       |
|                   |   - Real-Time HTML5/JS Dashboard      |                       |
|                   +---------------------------------------+                       |
+-----------------------------------------------------------------------------------+
```

### 4.2 Type and Location of Sensors Deployed
1. **Capacitive Soil Moisture Sensor (v1.2 / Analog):** Inserted vertically into the active root zone (15 cm depth) of Crop Zone A.
2. **DHT22 Digital Temperature & Humidity Sensor:** Mounted inside a louvered radiation shield 1.5 meters above ground level in Zone A and Zone B.
3. **Photoresistor (LDR) Module:** Mounted horizontally facing the southern sky to measure incident solar radiation in Zone A.
4. **HC-SR04 Ultrasonic Distance Sensor:** Positioned at the top aperture of the 2-meter deep cylindrical water storage reservoir facing down toward the liquid surface.
5. **Precipitation Sensor Plate:** Mounted on the weather mast in Zone B at a 30° angle to ensure rainwater runoff after rainfall ceases.

### 4.3 Type and Location of Actuators Deployed
1. **Zone A Drip Line Solenoid Valve (12V DC Normally Closed):** Placed at the intake manifold of the Zone A drip irrigation tubing, switched via an optocoupled relay channel on Node 1 GPIO 23.
2. **High-Pressure Main Feed Pump (12V/24V DC / 0.5 HP):** Submersed or line-mounted at the base of the water reservoir, switched via an optocoupled relay on Node 2 GPIO 22.
3. **Piezoelectric Warning Annunciator (5V Active Buzzer):** Installed on the exterior weather-proof casing of Node 2, driven via GPIO 21.

### 4.4 Communication Technique & Justification
- **Field Node to Gateway Communication:** Deployed over IEEE 802.11 b/g/n (2.4 GHz Wi-Fi) with native TCP/IP routing.
  - *Justification:* Wi-Fi provides sufficient bandwidth (>54 Mbps) to handle telemetry without packet fragmentation, enables direct standard IP socket handling, and natively bridges to the Wokwi simulation sandbox and commercial agricultural access points up to 100 meters outdoors.
- **Gateway to Cloud Communication:** Standard TCP/IP over broadband/cellular backhaul.
  - *Justification:* Universal compatibility, high availability, and native support for TLS encrypted communication channels.

### 4.5 Software Protocol Deployed: MQTT (Message Queuing Telemetry Transport)
- **Protocol Selected:** MQTT v3.1.1 running over TCP Port 1883 (or TLS 8883).
- **Justification for MQTT over HTTP/CoAP:**
  1. *Publish-Subscribe Decoupling:* Sensors do not need to know the IP address or availability of the gateway or client dashboards.
  2. *Extremely Lightweight Overhead:* Fixed packet header of only 2 Bytes compared to hundreds of Bytes of HTTP headers, minimizing energy consumption on battery nodes.
  3. *Asynchronous Bidirectional Command Delivery:* Enables instantaneous push of actuator commands from the gateway or cloud to field nodes without power-draining HTTP polling.
  4. *Quality of Service (QoS) & Last Will and Testament (LWT):* Guaranteed message delivery and immediate notification if a node abruptly drops offline.

```
MQTT Topic Namespace Architecture:
  smartagri/zoneA/telemetry  --> Node 1 publishes periodic crop telemetry
  smartagri/zoneA/control    <-- Node 1 listens for valve commands {"valve": 0/1}
  smartagri/zoneA/status     --> Node 1 LWT status ("online" / "offline")
  smartagri/zoneB/telemetry  --> Node 2 publishes weather & water telemetry
  smartagri/zoneB/control    <-- Node 2 listens for pump commands {"pump": 0/1}
  smartagri/zoneB/status     --> Node 2 LWT status ("online" / "offline")
  smartagri/gateway/telemetry--> Node 3 publishes system health & active irrigation flags
  smartagri/gateway/override <-- Node 3 listens for global emergency commands
```

### 4.6 Backend Servers for Information Storage & Processing
- **Message Broker:** High-availability HiveMQ / EMQX distributed MQTT broker cluster.
- **Application Server:** Python 3.11 Flask micro-framework executing background multithreaded MQTT listeners, REST API endpoints, and real-time state serialization.
- **Time-Series Buffer:** High-speed in-memory circular FIFO queues maintaining sliding-window telemetry for continuous client visualization.

### 4.7 Man-Machine Interface (MMI) Deployed
1. **Local Physical MMI (Node 3 Gateway):**
   - 16x2 Character Alphanumeric LCD with PCF8574 I2C adapter showing rotational diagnostic screens.
   - Tri-color status LED (Green = Normal, Amber = Irrigating, Red = Alert/Lockout).
   - Momentary Tactile Emergency Pushbutton for on-site physical override.
2. **Remote Web MMI (Cloud Dashboard):**
   - Responsive HTML5, CSS3, Bootstrap 5, and JavaScript Chart.js dashboard.
   - Interactive toggles for valves and pumps with real-time UI synchronization.

---

## 5. Brand / Model / Datasheet for Deployed Components

| Component Description | Brand / Manufacturer | Exact Model Part Number | Operating Specs & Key Datasheet Parameters | Datasheet Link / Reference |
| :--- | :--- | :--- | :--- | :--- |
| **Microcontroller Board** | Espressif Systems | ESP32-WROOM-32D (DevKit V1) | Dual-core Tensilica Xtensa 32-bit LX6 @ 240 MHz, 520 KB SRAM, 4 MB Flash, 802.11 b/g/n Wi-Fi & BLE 4.2, 12-bit ADC, Operating Voltage: 3.3V / 5V VIN. | [Espressif ESP32 Datasheet](https://www.espressif.com/en/products/socs/esp32) |
| **Temperature & Humidity Sensor** | Aosong Electronics | DHT22 / AM2302 | Digital single-bus interface; Temp range: -40 to +80°C (±0.5°C); Humidity range: 0 to 100% RH (±2% RH); Operating voltage: 3.3V – 5.5V; Current: 1.5 mA. | [Aosong DHT22 Datasheet](https://www.sparkfun.com/datasheets/Sensors/Temperature/DHT22.pdf) |
| **Ultrasonic Distance Sensor** | SparkFun / ElecFreaks | HC-SR04 | Operating Frequency: 40 kHz; Range: 2 cm – 400 cm; Resolution: 0.3 cm; Measuring angle: 15°; Trigger pulse: 10 µs TTL; Operating voltage: 5V DC. | [HC-SR04 User Manual](https://cdn.sparkfun.com/datasheets/Sensors/Proximity/HCSR04.pdf) |
| **Capacitive Soil Moisture Sensor** | DF捺obot | SEN0193 (v1.2) | Corrosion-resistant capacitive design; Output: Analog voltage (0.0V – 3.0V DC); Operating Voltage: 3.3V – 5.5V DC; Current consumption: 5 mA. | [DFRobot SEN0193 Wiki](https://wiki.dfrobot.com/Capacitive_Soil_Moisture_Sensor_SKU_SEN0193) |
| **Light Dependent Resistor (LDR)** | Adafruit / Generic | GL5528 Photoresistor | Peak spectral response: 540 nm; Light resistance (10 Lux): 10–20 kΩ; Dark resistance: 1 MΩ; Max voltage: 150V DC; Max power: 100 mW. | [GL55 Series Datasheet](https://www.adafruit.com/product/161) |
| **Character LCD Display** | SunFounder / Generic | LCD1602 with PCF8574 I2C | 16 characters × 2 lines, HD44780 controller with PCF8574 I2C backpack (default address 0x27), 5V DC supply, yellow-green backlight with contrast pot. | [PCF8574 Datasheet](https://www.ti.com/lit/ds/symlink/pcf8574.pdf) |
| **5V Relay Module** | Songle / Keyes | SRD-05VDC-SL-C | Optocoupler isolated trigger; Switching capacity: 10A @ 250VAC / 10A @ 30VDC; Coil voltage: 5V DC; Coil current: ~70 mA; Contact type: SPDT (1 NO, 1 NC). | [Songle SRD Relay Datasheet](https://www.circuitbasics.com/wp-content/uploads/2015/11/SRD-05VDC-SL-C-Datasheet.pdf) |
| **Active Buzzer Module** | Generic | 5V Continuous Piezo Buzzer | Sound pressure level: ≥ 85 dB @ 10 cm; Resonant frequency: 2300 ± 300 Hz; Operating voltage: 3.5V – 5.5V DC; Rated current: ≤ 30 mA. | [Standard Piezo Buzzer Spec](https://components101.com/buzzers/piezo-buzzer) |

---

## 6. Software Modules Developed

The project features modular, production-ready software divided into micro-firmware for each hardware node and an asynchronous cloud supervisor:

### 6.1 Node 1 Firmware (`wokwi/node1_zoneA/sketch.ino`)
- **Key Modules:**
  - `connectWiFi()`: Manages Wi-Fi association with automatic reconnection loops.
  - `connectMQTT()`: Authenticates with the HiveMQ broker and registers a Last Will and Testament (LWT) message on `smartagri/zoneA/status`.
  - `publishTelemetry()`: Samples the DHT22, computes soil moisture percentage via ADC transfer curves, calculates solar illuminance, serializes into a compact JSON payload, and publishes over MQTT.
  - `mqttCallback()`: Parses incoming JSON actuator commands (`{"valve": 1/0}`) and updates the physical relay state.

### 6.2 Node 2 Firmware (`wokwi/node2_zoneB/sketch.ino`)
- **Key Modules:**
  - `measureWaterLevelPct()`: Generates a 10 µs trigger pulse to the HC-SR04, computes ultrasonic time-of-flight, derives physical air distance, and calculates tank liquid capacity percentage (0–100%).
  - `Safety Lockout Comparator`: Immediately isolates the pump relay and sounds the buzzer if water falls below 15%.
  - `mqttCallback()`: Executes pump actuation commands while enforcing local safety interlocks.

### 6.3 Node 3 Edge Gateway Firmware (`wokwi/node3_gateway/sketch.ino`)
- **Key Modules:**
  - `mqttCallback()`: Subscribes to multi-node topics and updates cached thread-safe state structs.
  - `executeEdgeDecisions()`: Autonomous Rule Engine evaluating cross-node state variables:
    ```cpp
    if (emergencyStop || reservoirLevel < 15.0 || rainDetected == 1) {
        sendZoneAValveCommand(0);
        sendZoneBPumpCommand(0);
    } else if (soilMoisture < 35.0) {
        sendZoneAValveCommand(1);
        sendZoneBPumpCommand(1);
    } else if (soilMoisture >= 65.0) {
        sendZoneAValveCommand(0);
        sendZoneBPumpCommand(0);
    }
    ```
  - `updateLCDDisplay()`: Cycles formatted status pages onto the I2C LCD screen every 2.5 seconds.

### 6.4 Cloud Supervisory Backend & MMI (`backend/app.py` & `backend/templates/index.html`)
- Multithreaded Flask application featuring persistent MQTT listeners, REST APIs (`/api/state`, `/api/history`, `/api/control/*`), and a dynamic Chart.js dashboard.

---

## 7. Security Services for Safe Operation

Deploying internet-connected embedded systems in open agricultural environments exposes devices to operational hazards and cyber threats. The following security services are incorporated into the system design:

1. **Transport Layer Security (TLS 1.3 / MQTTS):**
   - In production deployments, port 8883 is utilized with TLS encryption to ensure confidentiality of environmental telemetry and prevent man-in-the-middle (MITM) tampering with actuator control packets.
2. **Client Authentication & Authorization (ACLs):**
   - MQTT brokers enforce unique client IDs, pre-shared X.509 certificates, or username/password hashes. Topic Access Control Lists (ACLs) restrict Node 1 to publishing solely on `smartagri/zoneA/#` and subscribing to `smartagri/zoneA/control`, preventing compromised edge nodes from injecting unauthorized pump commands into other zones.
3. **Hardware Watchdog Timers (WDT):**
   - Integrated ESP32 hardware watchdog timers automatically reset microcontrollers in the event of firmware execution deadlock, heap fragmentation, or memory leaks.
4. **Hardware-Enforced Fail-Safe Interlocks:**
   - Actuator relays are wired in a **Normally Closed (NC) de-energized fail-safe** configuration: if power fails or an ESP32 reboots, all water valves and pumps immediately de-energize to prevent uncontrolled flooding.
5. **Rate Limiting & Denial-of-Service (DoS) Protection:**
   - The cloud backend enforces rate limiting on actuator toggle endpoints, preventing rapid mechanical cycling that could damage solenoid coils or water pumps.

---

## 8. Simulation Details & Validation

### 8.1 Name of Simulation Software Package
- **Simulation Platform:** **Wokwi Embedded Systems Simulator** ([https://wokwi.com](https://wokwi.com)) combined with the **Local Python IoT Virtual Network Simulator**.
- **Wokwi Features Leveraged:**
  - Full ESP32 dual-core emulation with authentic peripherals (ADC, I2C, Timers, GPIO interrupts).
  - Virtual `Wokwi-GUEST` Wi-Fi gateway providing full external NAT networking to public internet MQTT brokers.
  - Authentic component simulation models: DHT22, HC-SR04, I2C LCD1602, Relays, LDRs, and Potentiometers.

### 8.2 Steps for Setting Up the Simulation Software
1. **Running on Wokwi:**
   - Navigate to [https://wokwi.com/projects/new/esp32](https://wokwi.com/projects/new/esp32).
   - For each node folder in this repository (`wokwi/node1_zoneA`, `wokwi/node2_zoneB`, `wokwi/node3_gateway`):
     - Copy the contents of `sketch.ino` into the Wokwi code editor.
     - Copy the contents of `diagram.json` into the Wokwi `diagram.json` tab.
     - Add the libraries listed in `libraries.txt` in the Wokwi Library Manager tab.
     - Click **Start Simulation (Play button)**.
   - Open all three nodes in separate browser tabs: they will immediately connect to `Wokwi-GUEST` and link together over `broker.hivemq.com:1883`!

2. **Running the Local Cloud Backend & Web Dashboard:**
   - Open a terminal in the project directory:
     ```bash
     cd "backend"
     python app.py
     ```
   - Open your web browser and navigate to: `http://localhost:5000`
   - The interactive command center displays real-time telemetry from all running nodes.

3. **Running the Standalone Multi-Node Simulator:**
   - If running without browser simulation, execute:
     ```bash
     python backend/virtual_multi_node_sim.py
     ```
   - All three nodes will immediately begin concurrent MQTT transmission and autonomous closed-loop irrigation!

### 8.3 Simulation Parameters
- **MQTT Broker:** `broker.hivemq.com` (Port 1883)
- **Soil Moisture Trigger Range:** Low threshold = 35.0%, Saturation threshold = 65.0%
- **Reservoir Depth:** 200 cm (Critically Low threshold = 15.0% / 30 cm)
- **Telemetry Update Rate:** 4.0 seconds

### 8.4 Simulation Verification Results
- **Scenario A (Soil Moisture Drops Below 35%):**
  - When the soil potentiometer is adjusted to < 35%, Node 1 transmits the low reading.
  - Node 3 (Edge Gateway) evaluates the condition, confirms reservoir > 15% and rain == 0, and dispatches `{"valve": 1}` and `{"pump": 1}`.
  - Node 1 Valve LED lights up (Green); Node 2 Pump LED lights up (Blue); Gateway Yellow LED turns ON.
- **Scenario B (Simulated Rain Event):**
  - Rain switch toggled to active (GPIO 19 LOW).
  - Node 3 receives rain detection, immediately dispatches valve and pump shutoff commands, and displays `STATUS: RAIN STOP` on the LCD.
- **Scenario C (Critical Low Water Reservoir):**
  - Ultrasonic sensor distance increased (> 170 cm air gap -> < 15% water level).
  - Node 2 instantly sounds the buzzer, flashes the red warning LED, and blocks pump operation. Gateway locks out irrigation and displays `ALARM: LOW WATER`.

---

## 9. References

1. Al-Fuqaha, A., Guizani, M., Mohammadi, M., Aledhari, M., & Ayyash, M. (2015). "Internet of Things: A survey on enabling technologies, protocols, and applications." *IEEE Communications Surveys & Tutorials*, 17(4), 2347-2376.
2. Oasis Open. (2014). "MQTT Version 3.1.1 Specification." *OASIS Standard*. [https://docs.oasis-open.org/mqtt/mqtt/v3.1.1/os/mqtt-v3.1.1-os.html](https://docs.oasis-open.org/mqtt/mqtt/v3.1.1/os/mqtt-v3.1.1-os.html)
3. Espressif Systems. (2023). "ESP32 Series Datasheet v4.1." [https://www.espressif.com](https://www.espressif.com)
4. DFRobot. (2022). "Gravity: Analog Capacitive Soil Moisture Sensor." Document SKU: SEN0193.
5. Wokwi Embedded Systems Simulator Documentation. (2024). [https://docs.wokwi.com](https://docs.wokwi.com)
6. Prof. Mahmoud El-Hadidi. (2026). "ELC4015: Selected Topics in Communications - Internet of Things Course Specification." Cairo University Faculty of Engineering.
