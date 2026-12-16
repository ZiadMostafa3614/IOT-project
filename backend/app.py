"""
Multi-Node Smart Agriculture & Precision Irrigation System
Cloud IoT Backend & Real-Time Supervisory Dashboard
Framework: Flask + Paho MQTT Client + Chart.js
"""

import json
import time
import threading
from collections import deque
from datetime import datetime
from flask import Flask, render_template, jsonify, request
import paho.mqtt.client as mqtt

# --- Flask Configuration ---
app = Flask(__name__)

# --- MQTT Configuration ---
MQTT_BROKER = "broker.hivemq.com"
MQTT_PORT = 1883

TOPIC_ZONE_A_TELEM = "smartagri_elc4015/zoneA/telemetry"
TOPIC_ZONE_B_TELEM = "smartagri_elc4015/zoneB/telemetry"
TOPIC_GATEWAY_TELEM = "smartagri_elc4015/gateway/telemetry"
TOPIC_ZONE_A_CMD = "smartagri_elc4015/zoneA/control"
TOPIC_ZONE_B_CMD = "smartagri_elc4015/zoneB/control"
TOPIC_GATEWAY_OVERRIDE = "smartagri_elc4015/gateway/override"

# --- In-Memory State & Buffers ---
MAX_HISTORY_LEN = 40

system_state = {
    "zoneA": {
        "temperature_c": 25.5,
        "humidity_pct": 62.0,
        "soil_moisture_pct": 42.0,
        "light_pct": 75.0,
        "estimated_lux": 900,
        "valve_state": 0,
        "battery_volts": 3.95,
        "last_seen": 0,
        "is_online": False
    },
    "zoneB": {
        "temperature_c": 26.8,
        "humidity_pct": 58.0,
        "reservoir_level_pct": 75.0,
        "water_depth_cm": 150.0,
        "rain_detected": 0,
        "pump_state": 0,
        "alarm_active": 0,
        "last_seen": 0,
        "is_online": False
    },
    "gateway": {
        "emergency_stop": 0,
        "active_irrigation": 0,
        "uptime_sec": 0,
        "last_seen": 0,
        "is_online": False
    },
    "event_logs": deque(maxlen=30)
}

history_buffer = {
    "timestamps": deque(maxlen=MAX_HISTORY_LEN),
    "soil_moisture": deque(maxlen=MAX_HISTORY_LEN),
    "reservoir_level": deque(maxlen=MAX_HISTORY_LEN),
    "temperature": deque(maxlen=MAX_HISTORY_LEN),
    "humidity": deque(maxlen=MAX_HISTORY_LEN)
}

lock = threading.RLock()

def add_event_log(source, message, severity="info"):
    now_str = datetime.now().strftime("%H:%M:%S")
    with lock:
        system_state["event_logs"].appendleft({
            "time": now_str,
            "source": source,
            "message": message,
            "severity": severity
        })

# --- MQTT Callbacks ---
def on_connect(client, userdata, flags, rc):
    print(f"[Backend-MQTT] Connected to {MQTT_BROKER} with result code {rc}")
    client.subscribe("smartagri_elc4015/#")
    add_event_log("Cloud Backend", f"Connected to MQTT Broker: {MQTT_BROKER}", "info")

def on_message(client, userdata, msg):
    topic = msg.topic
    payload_str = msg.payload.decode("utf-8")
    now_ts = time.time()
    now_str = datetime.now().strftime("%H:%M:%S")

    try:
        data = json.loads(payload_str)
    except Exception as e:
        return

    with lock:
        if topic == TOPIC_ZONE_A_TELEM:
            system_state["zoneA"].update(data)
            system_state["zoneA"]["last_seen"] = now_ts
            system_state["zoneA"]["is_online"] = True

            # Append to history
            moist = float(data.get("soil_moisture_pct", 0.0))
            temp = float(data.get("temperature_c", 0.0))
            hum = float(data.get("humidity_pct", 0.0))

            history_buffer["timestamps"].append(now_str)
            history_buffer["soil_moisture"].append(moist)
            history_buffer["temperature"].append(temp)
            history_buffer["humidity"].append(hum)

            # Keep reservoir aligned
            res_val = system_state["zoneB"]["reservoir_level_pct"]
            history_buffer["reservoir_level"].append(float(res_val))

            if moist < 35.0:
                add_event_log("Zone A Node", f"Soil Moisture Critical: {moist:.1f}%", "warning")

        elif topic == TOPIC_ZONE_B_TELEM:
            system_state["zoneB"].update(data)
            system_state["zoneB"]["last_seen"] = now_ts
            system_state["zoneB"]["is_online"] = True

            res_pct = float(data.get("reservoir_level_pct", 0.0))
            rain = int(data.get("rain_detected", 0))

            if res_pct < 15.0:
                add_event_log("Zone B Node", f"Reservoir Alert: Critical level {res_pct:.1f}% (<15%)!", "danger")
            if rain == 1:
                add_event_log("Zone B Node", "Precipitation Alert: Rain detected on field sensor!", "warning")

        elif topic == TOPIC_GATEWAY_TELEM:
            system_state["gateway"].update(data)
            system_state["gateway"]["last_seen"] = now_ts
            system_state["gateway"]["is_online"] = True

# Initialize MQTT Client in background
def create_mqtt_client(client_id):
    if hasattr(mqtt, "CallbackAPIVersion"):
        return mqtt.Client(mqtt.CallbackAPIVersion.VERSION1, client_id=client_id)
    return mqtt.Client(client_id=client_id)

mqtt_client = create_mqtt_client(f"Agri-CloudServer-{int(time.time())}")
mqtt_client.on_connect = on_connect
mqtt_client.on_message = on_message

def start_mqtt_loop():
    while True:
        try:
            mqtt_client.connect(MQTT_BROKER, MQTT_PORT, 60)
            mqtt_client.loop_forever()
        except Exception as e:
            print(f"[Backend-MQTT] Connection error: {e}. Retrying in 5 seconds...")
            time.sleep(5)

# --- Routes ---
@app.route("/")
def index():
    return render_template("index.html")

@app.route("/api/state")
def get_state():
    now_ts = time.time()
    with lock:
        # Determine offline timeout (12s)
        system_state["zoneA"]["is_online"] = (now_ts - system_state["zoneA"]["last_seen"] < 12)
        system_state["zoneB"]["is_online"] = (now_ts - system_state["zoneB"]["last_seen"] < 12)
        system_state["gateway"]["is_online"] = (now_ts - system_state["gateway"]["last_seen"] < 12)

        state_copy = {
            "zoneA": dict(system_state["zoneA"]),
            "zoneB": dict(system_state["zoneB"]),
            "gateway": dict(system_state["gateway"])
        }

        return jsonify({
            "state": state_copy,
            "logs": list(system_state["event_logs"])
        })

@app.route("/api/history")
def get_history():
    with lock:
        return jsonify({
            "timestamps": list(history_buffer["timestamps"]),
            "soil_moisture": list(history_buffer["soil_moisture"]),
            "reservoir_level": list(history_buffer["reservoir_level"]),
            "temperature": list(history_buffer["temperature"]),
            "humidity": list(history_buffer["humidity"])
        })

@app.route("/api/control/valve", methods=["POST"])
def control_valve():
    req = request.json or {}
    state = int(req.get("state", 0))
    payload = json.dumps({"valve": state})
    mqtt_client.publish(TOPIC_ZONE_A_CMD, payload)
    add_event_log("Cloud Dashboard", f"Manual Override: Valve A switched to {'OPEN' if state else 'CLOSED'}", "info")
    return jsonify({"success": True, "state": state})

@app.route("/api/control/pump", methods=["POST"])
def control_pump():
    req = request.json or {}
    state = int(req.get("state", 0))
    payload = json.dumps({"pump": state})
    mqtt_client.publish(TOPIC_ZONE_B_CMD, payload)
    add_event_log("Cloud Dashboard", f"Manual Override: Main Pump switched to {'ON' if state else 'OFF'}", "info")
    return jsonify({"success": True, "state": state})

@app.route("/api/control/emergency", methods=["POST"])
def control_emergency():
    req = request.json or {}
    stop = int(req.get("emergency_stop", 1))
    payload = json.dumps({"emergency_stop": stop})
    mqtt_client.publish(TOPIC_GATEWAY_OVERRIDE, payload)
    # Also force commands to nodes
    if stop:
        mqtt_client.publish(TOPIC_ZONE_A_CMD, json.dumps({"valve": 0}))
        mqtt_client.publish(TOPIC_ZONE_B_CMD, json.dumps({"pump": 0}))
        add_event_log("Cloud Dashboard", "CRITICAL: Global Emergency Stop Triggered!", "danger")
    else:
        add_event_log("Cloud Dashboard", "Global Emergency Stop Cleared.", "info")
    return jsonify({"success": True, "emergency_stop": stop})

if __name__ == "__main__":
    t = threading.Thread(target=start_mqtt_loop, daemon=True)
    t.start()
    print("[Backend] Starting Smart Agriculture Flask Server on http://127.0.0.1:5000 ...")
    app.run(host="0.0.0.0", port=5000, debug=False)
