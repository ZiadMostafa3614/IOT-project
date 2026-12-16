"""
Multi-Node Smart Agriculture & Precision Irrigation System
Cloud IoT Backend & Real-Time Supervisory Dashboard
Framework: Flask + Paho MQTT + SQLite + Chart.js

Responsibilities
  * Subscribes to node telemetry / status (LWT) topics and keeps the live system state.
  * Persists every telemetry sample, aligned chart samples and all events in SQLite
    (survives restarts; CSV export available).
  * Edge-triggered alerting: an event is logged (and optionally pushed to a webhook) when a
    condition BEGINS or ENDS, not on every telemetry packet.
  * Operator control: manual valve/pump, auto/manual mode and emergency stop. All actuation
    commands go THROUGH the gateway (single controller) so the dashboard never fights the
    rule engine; the emergency stop is additionally sent straight to the nodes.
  * Security: token-protected control endpoints, strict input validation, command rate limit,
    whitelisted telemetry fields, optional MQTT username/password + TLS, localhost bind by default.

Configuration (environment variables, all optional)
  MQTT_BROKER, MQTT_PORT, MQTT_USER, MQTT_PASS, MQTT_TLS=1, TOPIC_PREFIX,
  DASHBOARD_TOKEN (random token printed at start-up if unset), HOST, PORT,
  DB_PATH, NOTIFY_WEBHOOK, MIN_CMD_INTERVAL_S
"""

import csv
import hmac
import io
import json
import os
import secrets
import sqlite3
import threading
import time
import urllib.request
from collections import deque
from datetime import datetime

import paho.mqtt.client as mqtt
from flask import Flask, Response, jsonify, render_template, request

# --------------------------------------------------------------------------- config
MQTT_BROKER = os.getenv("MQTT_BROKER", "broker.hivemq.com")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))
MQTT_USER = os.getenv("MQTT_USER", "")
MQTT_PASS = os.getenv("MQTT_PASS", "")
MQTT_TLS = os.getenv("MQTT_TLS", "0") == "1"
PREFIX = os.getenv("TOPIC_PREFIX", "smartagri_elc4015")
HOST = os.getenv("HOST", "127.0.0.1")
PORT = int(os.getenv("PORT", "5000"))
DB_PATH = os.getenv("DB_PATH", os.path.join(os.path.dirname(os.path.abspath(__file__)), "smartagri.db"))
NOTIFY_WEBHOOK = os.getenv("NOTIFY_WEBHOOK", "")
MIN_CMD_INTERVAL_S = float(os.getenv("MIN_CMD_INTERVAL_S", "2"))
DASHBOARD_TOKEN = os.getenv("DASHBOARD_TOKEN") or secrets.token_urlsafe(12)

OFFLINE_AFTER_S = 12
SAMPLE_PERIOD_S = 4
MAX_HISTORY_LEN = 40
SOIL_DRY_PCT = 35.0
TANK_CRITICAL_PCT = 15.0

T = lambda leaf: f"{PREFIX}/{leaf}"
TOPIC_A_TELEM, TOPIC_B_TELEM, TOPIC_GW_TELEM = T("zoneA/telemetry"), T("zoneB/telemetry"), T("gateway/telemetry")
TOPIC_A_STAT, TOPIC_B_STAT, TOPIC_GW_STAT = T("zoneA/status"), T("zoneB/status"), T("gateway/status")
TOPIC_A_CMD, TOPIC_B_CMD, TOPIC_GW_OVERRIDE = T("zoneA/control"), T("zoneB/control"), T("gateway/override")

# Only these telemetry keys are accepted from the network (prevents state pollution).
ALLOWED = {
    "zoneA": {"temperature_c", "humidity_pct", "soil_moisture_pct", "light_pct", "estimated_lux",
              "valve_state", "sensor_fault"},
    "zoneB": {"temperature_c", "humidity_pct", "reservoir_level_pct", "water_depth_cm",
              "rain_detected", "pump_state", "alarm_active", "sensor_fault"},
    "gateway": {"emergency_stop", "active_irrigation", "uptime_sec", "mode", "status", "note",
                "zoneA_online", "zoneB_online"},
}

app = Flask(__name__)
lock = threading.RLock()

system_state = {
    "zoneA": {"temperature_c": None, "humidity_pct": None, "soil_moisture_pct": None, "light_pct": None,
              "estimated_lux": None, "valve_state": 0, "sensor_fault": 0,
              "last_seen": 0, "status_online": True, "is_online": False},
    "zoneB": {"temperature_c": None, "humidity_pct": None, "reservoir_level_pct": None, "water_depth_cm": None,
              "rain_detected": 0, "pump_state": 0, "alarm_active": 0, "sensor_fault": 0,
              "last_seen": 0, "status_online": True, "is_online": False},
    "gateway": {"emergency_stop": 0, "active_irrigation": 0, "uptime_sec": 0, "mode": "auto",
                "status": "", "note": "", "last_seen": 0, "status_online": True, "is_online": False},
}
event_logs = deque(maxlen=30)
active_alerts = {}          # condition name -> bool (for edge detection)
last_cmd_time = {}          # command key -> monotonic time (rate limit)

# --------------------------------------------------------------------------- database
db = sqlite3.connect(DB_PATH, check_same_thread=False)
db_lock = threading.Lock()
with db_lock:
    db.executescript("""
    CREATE TABLE IF NOT EXISTS telemetry(ts REAL, node TEXT, payload TEXT);
    CREATE TABLE IF NOT EXISTS events(ts REAL, source TEXT, message TEXT, severity TEXT);
    CREATE TABLE IF NOT EXISTS samples(ts REAL, soil REAL, reservoir REAL, temp REAL, hum REAL);
    CREATE INDEX IF NOT EXISTS i_tel ON telemetry(ts); CREATE INDEX IF NOT EXISTS i_ev ON events(ts);
    CREATE INDEX IF NOT EXISTS i_s ON samples(ts);
    """)
    db.commit()


def db_exec(sql, args=()):
    """Write to SQLite. A storage error is logged but must never break MQTT handling or an API call."""
    try:
        with db_lock:
            db.execute(sql, args)
            db.commit()
    except sqlite3.Error as exc:
        print(f"[Backend-DB] write failed: {exc}")


def db_query(sql, args=()):
    with db_lock:
        return db.execute(sql, args).fetchall()


def load_recent_events():
    rows = db_query("SELECT ts, source, message, severity FROM events ORDER BY ts DESC LIMIT 30")
    for ts, src, msg, sev in reversed(rows):
        event_logs.appendleft({"time": datetime.fromtimestamp(ts).strftime("%H:%M:%S"),
                               "source": src, "message": msg, "severity": sev})


# --------------------------------------------------------------------------- events / alerts
def notify(severity, text):
    """Push a notification to an external webhook (Telegram/Slack/SMS gateway) if configured."""
    if not NOTIFY_WEBHOOK:
        return

    def _send():
        try:
            body = json.dumps({"severity": severity, "text": f"[SmartAgri] {text}"}).encode()
            req = urllib.request.Request(NOTIFY_WEBHOOK, data=body, headers={"Content-Type": "application/json"})
            urllib.request.urlopen(req, timeout=5).read()
        except Exception as exc:  # never let a notification failure break the backend
            print(f"[Backend] Notification failed: {exc}")

    threading.Thread(target=_send, daemon=True).start()


def add_event_log(source, message, severity="info"):
    ts = time.time()
    with lock:
        event_logs.appendleft({"time": datetime.fromtimestamp(ts).strftime("%H:%M:%S"),
                               "source": source, "message": message, "severity": severity})
    db_exec("INSERT INTO events VALUES (?,?,?,?)", (ts, source, message, severity))


def edge_alert(name, active, source, msg_on, msg_off, severity):
    """Log/notify only when a condition changes state."""
    with lock:
        prev = active_alerts.get(name, False)
        active_alerts[name] = active
    if active and not prev:
        add_event_log(source, msg_on, severity)
        if severity in ("warning", "danger"):
            notify(severity, msg_on)
    elif prev and not active:
        add_event_log(source, msg_off, "info")


def num(v):
    """Return a finite float or None (rejects strings, bools, NaN, inf)."""
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        return None
    return float(v) if v == v and abs(v) != float("inf") else None


def clean(node, data):
    out = {}
    for k in ALLOWED[node]:
        if k not in data:
            continue
        v = data[k]
        if k in ("mode", "status", "note"):
            out[k] = str(v)[:40] if isinstance(v, str) else ""
        elif k in ("valve_state", "pump_state", "rain_detected", "alarm_active", "sensor_fault",
                   "emergency_stop", "active_irrigation", "zoneA_online", "zoneB_online"):
            out[k] = 1 if v in (1, True) else 0
        else:
            out[k] = num(v)
    return out


# --------------------------------------------------------------------------- MQTT
def on_connect(client, userdata, flags, rc, properties=None):
    ok = (rc == 0) if isinstance(rc, int) else not rc.is_failure
    print(f"[Backend-MQTT] Connected to {MQTT_BROKER}:{MQTT_PORT} ok={ok}")
    if not ok:
        return
    for t in (TOPIC_A_TELEM, TOPIC_B_TELEM, TOPIC_GW_TELEM, TOPIC_A_STAT, TOPIC_B_STAT, TOPIC_GW_STAT):
        client.subscribe(t, qos=1)
    add_event_log("Cloud Backend", f"Connected to MQTT broker {MQTT_BROKER}", "info")


def on_message(client, userdata, msg):
    try:
        data = json.loads(msg.payload.decode("utf-8"))
        if not isinstance(data, dict):
            return
    except Exception:
        return  # malformed payloads are ignored, never crash the callback
    try:
        handle_message(msg.topic, data)
    except Exception as exc:  # one bad packet must not drop the broker connection
        print(f"[Backend-MQTT] error handling {msg.topic}: {exc!r}")


def handle_message(topic, data):
    now = time.time()
    node = {TOPIC_A_TELEM: "zoneA", TOPIC_B_TELEM: "zoneB", TOPIC_GW_TELEM: "gateway"}.get(topic)

    # ---- status / Last-Will topics: instant online/offline knowledge
    stat_node = {TOPIC_A_STAT: "zoneA", TOPIC_B_STAT: "zoneB", TOPIC_GW_STAT: "gateway"}.get(topic)
    if stat_node:
        with lock:
            system_state[stat_node]["status_online"] = (data.get("status") == "online")
        return
    if not node:
        return

    values = clean(node, data)
    with lock:
        s = system_state[node]
        prev_valve, prev_pump, prev_status = s.get("valve_state"), s.get("pump_state"), s.get("status")
        s.update(values)
        s["last_seen"] = now
        s["status_online"] = True
    db_exec("INSERT INTO telemetry VALUES (?,?,?)", (now, node, json.dumps(values)))

    # ---- edge-triggered alerts / audit trail
    if node == "zoneA":
        moist = values.get("soil_moisture_pct")
        edge_alert("soil_dry", moist is not None and moist < SOIL_DRY_PCT, "Zone A Node",
                   f"Soil moisture critical: {moist:.1f}% (< {SOIL_DRY_PCT:.0f}%)" if moist is not None else "",
                   "Soil moisture recovered above the dry threshold", "warning")
        edge_alert("a_sensor", bool(values.get("sensor_fault")), "Zone A Node",
                   "DHT22 read failure - temperature/humidity unavailable", "DHT22 sensor recovered", "warning")
        if "valve_state" in values and prev_valve is not None and values["valve_state"] != prev_valve:
            add_event_log("Zone A Node", f"Valve A {'OPENED' if values['valve_state'] else 'CLOSED'}", "info")
    elif node == "zoneB":
        lvl = values.get("reservoir_level_pct")
        edge_alert("tank_low", bool(values.get("alarm_active")) and not values.get("sensor_fault"), "Zone B Node",
                   f"Reservoir critically low ({lvl:.1f}%): pump locked out" if lvl is not None else "Reservoir critically low",
                   "Reservoir recovered - pump lockout released", "danger")
        edge_alert("b_sensor", bool(values.get("sensor_fault")), "Zone B Node",
                   "Ultrasonic sensor fault - pump locked out (fail-safe)", "Ultrasonic sensor recovered", "danger")
        edge_alert("rain", bool(values.get("rain_detected")), "Zone B Node",
                   "Rain detected - irrigation inhibited", "Rain stopped", "warning")
        if "pump_state" in values and prev_pump is not None and values["pump_state"] != prev_pump:
            add_event_log("Zone B Node", f"Main pump {'STARTED' if values['pump_state'] else 'STOPPED'}", "info")
    else:
        edge_alert("estop", bool(values.get("emergency_stop")), "Gateway",
                   "EMERGENCY STOP active - all irrigation halted", "Emergency stop cleared", "danger")
        st = values.get("status", "")
        if st and st != prev_status:
            add_event_log("Gateway", f"Decision engine state: {st}", "info")


def create_mqtt_client():
    cid = f"Agri-CloudServer-{secrets.token_hex(3)}"
    if hasattr(mqtt, "CallbackAPIVersion"):
        c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=cid)
    else:
        c = mqtt.Client(client_id=cid)
    if MQTT_USER:
        c.username_pw_set(MQTT_USER, MQTT_PASS)
    if MQTT_TLS:
        c.tls_set()
    c.on_connect, c.on_message = on_connect, on_message
    return c


mqtt_client = create_mqtt_client()


def start_mqtt_loop():
    while True:
        try:
            mqtt_client.connect(MQTT_BROKER, MQTT_PORT, 60)
            mqtt_client.loop_forever(retry_first_connection=True)
        except Exception as exc:
            print(f"[Backend-MQTT] Connection error: {exc}. Retrying in 5 s ...")
            time.sleep(5)


def monitor_loop():
    """Offline detection + aligned chart sampling (both run every SAMPLE_PERIOD_S)."""
    names = {"zoneA": "Zone A node", "zoneB": "Zone B node", "gateway": "Edge gateway"}
    while True:
        now = time.time()
        with lock:
            for node, label in names.items():
                s = system_state[node]
                s["is_online"] = bool(s["status_online"] and s["last_seen"] and now - s["last_seen"] < OFFLINE_AFTER_S)
                seen_once = s["last_seen"] > 0
                if seen_once:
                    edge_alert(f"offline_{node}", not s["is_online"], label,
                               f"{label} went OFFLINE", f"{label} is back ONLINE", "warning")
            a, b = system_state["zoneA"], system_state["zoneB"]
            soil = a["soil_moisture_pct"] if a["is_online"] else None
            res = b["reservoir_level_pct"] if b["is_online"] else None
            temp = a["temperature_c"] if a["is_online"] else None
            hum = a["humidity_pct"] if a["is_online"] else None
        if any(v is not None for v in (soil, res, temp, hum)):
            db_exec("INSERT INTO samples VALUES (?,?,?,?,?)", (now, soil, res, temp, hum))
        time.sleep(SAMPLE_PERIOD_S)


# --------------------------------------------------------------------------- auth / limits
def authorized():
    supplied = request.headers.get("X-API-Key", "")
    return hmac.compare_digest(supplied.encode(), DASHBOARD_TOKEN.encode())


def rate_limited(key):
    now = time.monotonic()
    with lock:
        if now - last_cmd_time.get(key, -1e9) < MIN_CMD_INTERVAL_S:
            return True
        last_cmd_time[key] = now
    return False


def parse_bit(req, field):
    body = request.get_json(silent=True)
    if not isinstance(body, dict) or field not in body:
        return None
    v = body[field]
    if isinstance(v, bool):
        return int(v)
    return v if v in (0, 1) and isinstance(v, int) else None


def guard(key, field, rate_limit=True):
    """Common checks: auth -> validation -> rate limit. Returns (value, error_response)."""
    if not authorized():
        return None, (jsonify({"success": False, "error": "unauthorized"}), 401)
    val = parse_bit(request, field)
    if val is None:
        return None, (jsonify({"success": False, "error": f"'{field}' must be 0 or 1"}), 400)
    if rate_limit and rate_limited(key):
        return None, (jsonify({"success": False, "error": "rate limited, retry shortly"}), 429)
    return val, None


# --------------------------------------------------------------------------- routes
@app.route("/")
def index():
    return render_template("index.html")


@app.route("/api/state")
def get_state():
    with lock:
        return jsonify({"state": {k: dict(v) for k, v in system_state.items()}, "logs": list(event_logs)})


@app.route("/api/history")
def get_history():
    rows = db_query("SELECT ts, soil, reservoir, temp, hum FROM samples ORDER BY ts DESC LIMIT ?", (MAX_HISTORY_LEN,))
    rows.reverse()
    return jsonify({
        "timestamps": [datetime.fromtimestamp(r[0]).strftime("%H:%M:%S") for r in rows],
        "soil_moisture": [r[1] for r in rows], "reservoir_level": [r[2] for r in rows],
        "temperature": [r[3] for r in rows], "humidity": [r[4] for r in rows],
    })


@app.route("/api/export.csv")
def export_csv():
    table = request.args.get("table", "samples")
    if table not in ("samples", "events", "telemetry"):
        return jsonify({"error": "table must be samples, events or telemetry"}), 400
    cols = {"samples": "ts,soil,reservoir,temp,hum", "events": "ts,source,message,severity",
            "telemetry": "ts,node,payload"}[table]
    rows = db_query(f"SELECT {cols} FROM {table} ORDER BY ts")
    buf = io.StringIO()
    w = csv.writer(buf)
    w.writerow(cols.split(","))
    w.writerows(rows)
    return Response(buf.getvalue(), mimetype="text/csv",
                    headers={"Content-Disposition": f"attachment; filename={table}.csv"})


def publish(topic, payload, retain=False):
    info = mqtt_client.publish(topic, json.dumps(payload), qos=1, retain=retain)
    return info.rc == mqtt.MQTT_ERR_SUCCESS


@app.route("/api/control/valve", methods=["POST"])
def control_valve():
    state, err = guard("valve", "state")
    if err:
        return err
    ok = publish(TOPIC_GW_OVERRIDE, {"valve": state})        # through the gateway
    add_event_log("Cloud Dashboard", f"Manual override: Valve A -> {'OPEN' if state else 'CLOSED'}", "info")
    return jsonify({"success": ok, "state": state})


@app.route("/api/control/pump", methods=["POST"])
def control_pump():
    state, err = guard("pump", "state")
    if err:
        return err
    ok = publish(TOPIC_GW_OVERRIDE, {"pump": state})
    add_event_log("Cloud Dashboard", f"Manual override: Main pump -> {'ON' if state else 'OFF'}", "info")
    return jsonify({"success": ok, "state": state})


@app.route("/api/control/mode", methods=["POST"])
def control_mode():
    if not authorized():
        return jsonify({"success": False, "error": "unauthorized"}), 401
    body = request.get_json(silent=True) or {}
    mode = body.get("mode")
    if mode not in ("auto", "manual"):
        return jsonify({"success": False, "error": "'mode' must be 'auto' or 'manual'"}), 400
    if rate_limited("mode"):
        return jsonify({"success": False, "error": "rate limited, retry shortly"}), 429
    ok = publish(TOPIC_GW_OVERRIDE, {"mode": mode})
    add_event_log("Cloud Dashboard", f"Control mode set to {mode.upper()}", "info")
    return jsonify({"success": ok, "mode": mode})


@app.route("/api/control/emergency", methods=["POST"])
def control_emergency():
    stop, err = guard("emergency", "emergency_stop", rate_limit=False)   # never rate-limit a safety stop
    if err:
        return err
    ok = publish(TOPIC_GW_OVERRIDE, {"emergency_stop": stop}, retain=True)  # retained: survives gateway reboot
    if stop:
        publish(TOPIC_A_CMD, {"valve": 0})      # belt and braces: straight to the nodes
        publish(TOPIC_B_CMD, {"pump": 0})
        add_event_log("Cloud Dashboard", "CRITICAL: global emergency stop triggered", "danger")
        notify("danger", "Global emergency stop triggered from the dashboard")
    else:
        add_event_log("Cloud Dashboard", "Global emergency stop cleared", "info")
    return jsonify({"success": ok, "emergency_stop": stop})


def main():
    load_recent_events()
    threading.Thread(target=start_mqtt_loop, daemon=True).start()
    threading.Thread(target=monitor_loop, daemon=True).start()
    print("=" * 66)
    print(f"[Backend] Dashboard : http://{HOST}:{PORT}")
    print(f"[Backend] Broker    : {MQTT_BROKER}:{MQTT_PORT} (TLS={'on' if MQTT_TLS else 'off'}), prefix '{PREFIX}'")
    print(f"[Backend] Control token (paste into the dashboard when asked): {DASHBOARD_TOKEN}")
    print("=" * 66)
    app.run(host=HOST, port=PORT, debug=False, threaded=True)


if __name__ == "__main__":
    main()
