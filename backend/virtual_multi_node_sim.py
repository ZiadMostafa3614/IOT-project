"""
Virtual Multi-Node IoT Simulator
Simulates:
  - Node 1: Zone A Crop Sensor Node (Soil Moisture, Temp, Humidity, Light, Valve)
  - Node 2: Zone B Weather & Reservoir Node (Ultrasonic Water Level, Rain Sensor, Pump)
  - Node 3: Edge Gateway Controller (Autonomous Rule Engine & Cross-Node Actuator Dispatch)
Connects directly to the live MQTT Broker (broker.hivemq.com:1883)
"""

import time
import json
import random
import threading
import paho.mqtt.client as mqtt

BROKER = "broker.hivemq.com"
PORT = 1883

TOPIC_ZONE_A_TELEM = "smartagri_elc4015/zoneA/telemetry"
TOPIC_ZONE_A_CMD   = "smartagri_elc4015/zoneA/control"
TOPIC_ZONE_A_STAT  = "smartagri_elc4015/zoneA/status"

TOPIC_ZONE_B_TELEM = "smartagri_elc4015/zoneB/telemetry"
TOPIC_ZONE_B_CMD   = "smartagri_elc4015/zoneB/control"
TOPIC_ZONE_B_STAT  = "smartagri_elc4015/zoneB/status"

TOPIC_GATEWAY_TELEM = "smartagri_elc4015/gateway/telemetry"
TOPIC_GATEWAY_OVERRIDE = "smartagri_elc4015/gateway/override"

# --- Simulation Physics Variables ---
state = {
    "zoneA_moisture": 32.0,   # Starts dry to demonstrate autonomous irrigation trigger!
    "zoneA_temp": 26.5,
    "zoneA_hum": 62.0,
    "zoneA_light": 850,
    "zoneA_valve": 0,

    "zoneB_reservoir": 78.0,  # 78% capacity
    "zoneB_depth_cm": 156.0,
    "zoneB_rain": 0,
    "zoneB_temp": 27.0,
    "zoneB_hum": 55.0,
    "zoneB_pump": 0,
    "zoneB_alarm": 0,

    "gateway_emergency": 0,
    "gateway_uptime": 0
}

lock = threading.Lock()

def create_client(client_id):
    if hasattr(mqtt, "CallbackAPIVersion"):
        return mqtt.Client(mqtt.CallbackAPIVersion.VERSION1, client_id=client_id)
    return mqtt.Client(client_id=client_id)

# ==============================================================================
# Node 1 Simulation Thread (Zone A Crop Node)
# ==============================================================================
def node1_worker():
    client = create_client(f"Sim-ZoneA-{random.randint(1000, 9999)}")

    def on_connect(c, userdata, flags, rc):
        print("[Sim-Node1-ZoneA] Connected to MQTT Broker.")
        c.subscribe(TOPIC_ZONE_A_CMD)
        c.publish(TOPIC_ZONE_A_STAT, json.dumps({"status": "online", "node": "ZONE_A"}))

    def on_message(c, userdata, msg):
        try:
            payload = json.loads(msg.payload.decode())
            if "valve" in payload:
                with lock:
                    state["zoneA_valve"] = int(payload["valve"])
                print(f"[Sim-Node1-ZoneA] Received Actuator Command -> Valve set to {state['zoneA_valve']}")
        except Exception as e:
            pass

    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(BROKER, PORT, 60)
    client.loop_start()

    while True:
        with lock:
            # Physics: If valve is OPEN, moisture increases; if CLOSED, moisture slowly evaporates
            if state["zoneA_valve"] == 1:
                state["zoneA_moisture"] = min(85.0, state["zoneA_moisture"] + random.uniform(3.5, 6.0))
            else:
                state["zoneA_moisture"] = max(18.0, state["zoneA_moisture"] - random.uniform(0.5, 1.2))

            # Small ambient fluctuations
            state["zoneA_temp"] = round(26.0 + random.uniform(-0.5, 0.8), 1)
            state["zoneA_hum"] = round(60.0 + random.uniform(-2.0, 2.0), 1)
            state["zoneA_light"] = int(800 + random.uniform(-50, 150))

            telemetry = {
                "node_id": "ZONE_A",
                "temperature_c": state["zoneA_temp"],
                "humidity_pct": state["zoneA_hum"],
                "soil_moisture_pct": round(state["zoneA_moisture"], 1),
                "light_pct": round((state["zoneA_light"] / 1200.0) * 100, 1),
                "estimated_lux": state["zoneA_light"],
                "valve_state": state["zoneA_valve"],
                "battery_volts": 3.95,
                "timestamp_ms": int(time.time() * 1000)
            }

        client.publish(TOPIC_ZONE_A_TELEM, json.dumps(telemetry))
        print(f"[Sim-Node1-ZoneA -> MQTT] Moisture: {telemetry['soil_moisture_pct']}% | Valve: {telemetry['valve_state']}")
        time.sleep(4)

# ==============================================================================
# Node 2 Simulation Thread (Zone B Reservoir & Weather Station Node)
# ==============================================================================
def node2_worker():
    client = create_client(f"Sim-ZoneB-{random.randint(1000, 9999)}")

    def on_connect(c, userdata, flags, rc):
        print("[Sim-Node2-ZoneB] Connected to MQTT Broker.")
        c.subscribe(TOPIC_ZONE_B_CMD)
        c.publish(TOPIC_ZONE_B_STAT, json.dumps({"status": "online", "node": "ZONE_B"}))

    def on_message(c, userdata, msg):
        try:
            payload = json.loads(msg.payload.decode())
            if "pump" in payload:
                with lock:
                    if payload["pump"] == 1 and state["zoneB_alarm"] == 1:
                        print("[Sim-Node2-ZoneB] PUMP BLOCKED: Low reservoir alarm lockout!")
                    else:
                        state["zoneB_pump"] = int(payload["pump"])
                print(f"[Sim-Node2-ZoneB] Received Actuator Command -> Pump set to {state['zoneB_pump']}")
        except Exception as e:
            pass

    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(BROKER, PORT, 60)
    client.loop_start()

    rain_cycle_counter = 0

    while True:
        with lock:
            # Physics: If pump is running, reservoir level slowly decreases
            if state["zoneB_pump"] == 1:
                state["zoneB_reservoir"] = max(10.0, state["zoneB_reservoir"] - random.uniform(1.0, 2.5))
            else:
                # Slowly refill from external catchment
                state["zoneB_reservoir"] = min(95.0, state["zoneB_reservoir"] + random.uniform(0.1, 0.4))

            state["zoneB_depth_cm"] = round((state["zoneB_reservoir"] / 100.0) * 200.0, 1)

            # Safety Alarm Check
            if state["zoneB_reservoir"] < 15.0:
                state["zoneB_alarm"] = 1
                state["zoneB_pump"] = 0
            else:
                state["zoneB_alarm"] = 0

            # Rare simulated rain event check
            rain_cycle_counter += 1
            if rain_cycle_counter % 25 == 0:
                state["zoneB_rain"] = 1 if state["zoneB_rain"] == 0 else 0
                if state["zoneB_rain"]:
                    print("[Sim-Node2-ZoneB] >>> Simulated Weather Event: RAINFALL STARTED <<<")
                else:
                    print("[Sim-Node2-ZoneB] >>> Simulated Weather Event: RAINFALL STOPPED <<<")

            state["zoneB_temp"] = round(27.0 + random.uniform(-0.4, 0.6), 1)
            state["zoneB_hum"] = round(55.0 + random.uniform(-2.0, 3.0), 1)

            telemetry = {
                "node_id": "ZONE_B",
                "temperature_c": state["zoneB_temp"],
                "humidity_pct": state["zoneB_hum"],
                "reservoir_level_pct": round(state["zoneB_reservoir"], 1),
                "water_depth_cm": state["zoneB_depth_cm"],
                "rain_detected": state["zoneB_rain"],
                "pump_state": state["zoneB_pump"],
                "alarm_active": state["zoneB_alarm"],
                "timestamp_ms": int(time.time() * 1000)
            }

        client.publish(TOPIC_ZONE_B_TELEM, json.dumps(telemetry))
        print(f"[Sim-Node2-ZoneB -> MQTT] Reservoir: {telemetry['reservoir_level_pct']}% | Pump: {telemetry['pump_state']} | Rain: {telemetry['rain_detected']}")
        time.sleep(4)

# ==============================================================================
# Node 3 Simulation Thread (Central Edge Gateway Hub)
# ==============================================================================
def node3_gateway_worker():
    client = create_client(f"Sim-Gateway-{random.randint(1000, 9999)}")

    def on_connect(c, userdata, flags, rc):
        print("[Sim-Gateway-Edge] Connected to MQTT Broker. Subscribing to multi-node channels.")
        c.subscribe(TOPIC_ZONE_A_TELEM)
        c.subscribe(TOPIC_ZONE_B_TELEM)
        c.subscribe(TOPIC_GATEWAY_OVERRIDE)

    def on_message(c, userdata, msg):
        topic = msg.topic
        try:
            payload = json.loads(msg.payload.decode())
            if topic == TOPIC_GATEWAY_OVERRIDE:
                with lock:
                    state["gateway_emergency"] = int(payload.get("emergency_stop", 0))
                print(f"[Sim-Gateway-Edge] Emergency Override Updated -> {state['gateway_emergency']}")
        except Exception:
            pass

    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(BROKER, PORT, 60)
    client.loop_start()

    start_time = time.time()

    while True:
        with lock:
            uptime = int(time.time() - start_time)
            emerg = state["gateway_emergency"]
            moisture = state["zoneA_moisture"]
            reservoir = state["zoneB_reservoir"]
            rain = state["zoneB_rain"]
            valve = state["zoneA_valve"]
            pump = state["zoneB_pump"]

        # Autonomous Multi-Node Decision Engine:
        if emerg == 1:
            # Force everything off
            if valve != 0:
                client.publish(TOPIC_ZONE_A_CMD, json.dumps({"valve": 0}))
            if pump != 0:
                client.publish(TOPIC_ZONE_B_CMD, json.dumps({"pump": 0}))
        elif reservoir < 15.0:
            # Low water lockout
            if valve != 0:
                client.publish(TOPIC_ZONE_A_CMD, json.dumps({"valve": 0}))
            if pump != 0:
                client.publish(TOPIC_ZONE_B_CMD, json.dumps({"pump": 0}))
        elif rain == 1:
            # Rain inhibit
            if valve != 0:
                client.publish(TOPIC_ZONE_A_CMD, json.dumps({"valve": 0}))
            if pump != 0:
                client.publish(TOPIC_ZONE_B_CMD, json.dumps({"pump": 0}))
        else:
            # Precision Irrigation Logic
            if moisture < 35.0:
                if valve == 0:
                    print(f"[Sim-Gateway Decision] Moisture low ({moisture:.1f}% < 35%). Triggering Valve OPEN & Pump ON!")
                    client.publish(TOPIC_ZONE_A_CMD, json.dumps({"valve": 1}))
                    client.publish(TOPIC_ZONE_B_CMD, json.dumps({"pump": 1}))
            elif moisture >= 65.0:
                if valve == 1:
                    print(f"[Sim-Gateway Decision] Target moisture reached ({moisture:.1f}% >= 65%). Closing Valve & Pump OFF!")
                    client.publish(TOPIC_ZONE_A_CMD, json.dumps({"valve": 0}))
                    client.publish(TOPIC_ZONE_B_CMD, json.dumps({"pump": 0}))

        # Publish Gateway Health
        gateway_stat = {
            "gateway_id": "GATEWAY_CENTRAL",
            "emergency_stop": emerg,
            "zoneA_online": 1,
            "zoneB_online": 1,
            "active_irrigation": 1 if (valve and pump) else 0,
            "uptime_sec": uptime
        }
        client.publish(TOPIC_GATEWAY_TELEM, json.dumps(gateway_stat))
        time.sleep(3)

# ==============================================================================
# Main Launcher
# ==============================================================================
if __name__ == "__main__":
    print("=" * 70)
    print("  LAUNCHING SMART AGRICULTURE VIRTUAL MULTI-NODE IOT SIMULATOR")
    print("  Broker: broker.hivemq.com:1883")
    print("  Nodes: Node 1 (Zone A), Node 2 (Zone B), Node 3 (Central Gateway)")
    print("=" * 70)

    t1 = threading.Thread(target=node1_worker, daemon=True)
    t2 = threading.Thread(target=node2_worker, daemon=True)
    t3 = threading.Thread(target=node3_gateway_worker, daemon=True)

    t1.start()
    t2.start()
    t3.start()

    print("\nAll 3 nodes are transmitting and receiving live MQTT packets.")
    print("Press Ctrl+C to terminate simulator at any time.\n")

    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        print("\nSimulator stopped by user.")
