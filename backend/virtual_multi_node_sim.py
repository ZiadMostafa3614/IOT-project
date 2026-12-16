"""
Virtual Multi-Node IoT Simulator  (Python mirror of the three ESP32 firmwares)

Each node is an independent MQTT client. The gateway only knows what it RECEIVES over MQTT,
exactly like the real Node 3 firmware (no shared memory), and implements the same rules:

  1 emergency stop -> 2 stale/offline node -> 3 low reservoir (hysteresis 15/20 %) or sensor fault
  -> 4 manual mode -> 5 rain interlock -> 6 soil hysteresis (start <35 %, stop >=65 %)

Field nodes implement the local fail-safes: dead-man timer on the gateway heartbeat, pump
lock-out on low water / ultrasonic fault, boot with actuators OFF, Last-Will status message.

Fault injection (used for the report's test cases):
  publish JSON to  <prefix>/sim/inject , e.g.
    {"soil": 20}            force soil moisture to 20 %       {"rain": 1}   start rain
    {"tank": 8}             force reservoir to 8 %            {"tank_fault": 1}  ultrasonic fault
    {"kill": "gateway"}     stop the gateway (heartbeat lost) {"kill": "zoneA"}  stop Zone A node
  or run with  --scenario  to execute the built-in scripted test sequence.

Environment: MQTT_BROKER, MQTT_PORT, TOPIC_PREFIX, PERIOD (telemetry period in s, default 4)
"""
import json
import os
import random
import sys
import threading
import time

import paho.mqtt.client as mqtt

BROKER = os.getenv("MQTT_BROKER", "broker.hivemq.com")
PORT = int(os.getenv("MQTT_PORT", "1883"))
PREFIX = os.getenv("TOPIC_PREFIX", "smartagri_elc4015")
PERIOD = float(os.getenv("PERIOD", "4"))                 # telemetry period (s)
HEARTBEAT = PERIOD * 1.25                                # 5 s with the default period
NODE_TIMEOUT = PERIOD * 3                                # 12 s
DEADMAN = PERIOD * 5                                     # 20 s: field nodes close actuators

t = lambda leaf: f"{PREFIX}/{leaf}"
A_TELEM, A_CMD, A_STAT = t("zoneA/telemetry"), t("zoneA/control"), t("zoneA/status")
B_TELEM, B_CMD, B_STAT = t("zoneB/telemetry"), t("zoneB/control"), t("zoneB/status")
GW_TELEM, GW_OVERRIDE, GW_STAT, INJECT = t("gateway/telemetry"), t("gateway/override"), t("gateway/status"), t("sim/inject")

lock = threading.Lock()
world = {"soil": 32.0, "rain": 0, "tank": 78.0, "tank_fault": 0,
         "valve": 0, "pump": 0, "killed": set(), "alarm": 0}


def make_client(cid):
    if hasattr(mqtt, "CallbackAPIVersion"):
        return mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"{cid}-{random.randint(1000, 9999)}")
    return mqtt.Client(client_id=f"{cid}-{random.randint(1000, 9999)}")


def log(tag, msg):
    print(f"[{time.strftime('%H:%M:%S')}] [{tag}] {msg}", flush=True)


def sleep_until_dead(name):
    return name in world["killed"]


# ------------------------------------------------------------------ Node 1
def node1():
    c = make_client("Sim-ZoneA")
    state = {"gw_seen": 0.0}
    c.will_set(A_STAT, json.dumps({"status": "offline", "node": "ZONE_A"}), qos=1, retain=True)

    def on_connect(cl, ud, fl, rc, props=None):
        cl.subscribe([(A_CMD, 1), (GW_TELEM, 0)])
        cl.publish(A_STAT, json.dumps({"status": "online", "node": "ZONE_A"}), qos=1, retain=True)

    def on_message(cl, ud, msg):
        if "zoneA" in world["killed"]:
            return
        try:
            d = json.loads(msg.payload)
        except ValueError:
            return
        if msg.topic == GW_TELEM:
            state["gw_seen"] = time.time()
        elif "valve" in d:
            state["gw_seen"] = time.time()
            with lock:
                world["valve"] = 1 if d["valve"] == 1 else 0
            log("Node1", f"command: valve -> {world['valve']}")

    c.on_connect, c.on_message = on_connect, on_message
    c.connect(BROKER, PORT, 30)
    c.loop_start()
    while True:
        if "zoneA" in world["killed"]:
            c.loop_stop(); c.disconnect(); return    # abrupt death -> broker publishes Last Will
        with lock:
            if world["valve"] and time.time() - state["gw_seen"] > DEADMAN:
                world["valve"] = 0
                log("Node1", "FAIL-SAFE: gateway heartbeat lost -> valve CLOSED")
            world["soil"] = (min(85.0, world["soil"] + random.uniform(3.5, 6.0)) if world["valve"]
                             else max(18.0, world["soil"] - random.uniform(0.5, 1.2)))
            lux = int(800 + random.uniform(-50, 150))
            msg = {"node_id": "ZONE_A", "temperature_c": round(26 + random.uniform(-0.5, 0.8), 1),
                   "humidity_pct": round(60 + random.uniform(-2, 2), 1),
                   "soil_moisture_pct": round(world["soil"], 1), "light_pct": round(lux / 12.0, 1),
                   "estimated_lux": lux, "valve_state": world["valve"], "sensor_fault": 0,
                   "timestamp_ms": int(time.time() * 1000)}
        c.publish(A_TELEM, json.dumps(msg))
        log("Node1", f"soil={msg['soil_moisture_pct']}% valve={msg['valve_state']}")
        time.sleep(PERIOD)


# ------------------------------------------------------------------ Node 2
def node2():
    c = make_client("Sim-ZoneB")
    state = {"gw_seen": 0.0, "lockout": False}
    c.will_set(B_STAT, json.dumps({"status": "offline", "node": "ZONE_B"}), qos=1, retain=True)

    def on_connect(cl, ud, fl, rc, props=None):
        cl.subscribe([(B_CMD, 1), (GW_TELEM, 0)])
        cl.publish(B_STAT, json.dumps({"status": "online", "node": "ZONE_B"}), qos=1, retain=True)

    def on_message(cl, ud, msg):
        if "zoneB" in world["killed"]:
            return
        try:
            d = json.loads(msg.payload)
        except ValueError:
            return
        if msg.topic == GW_TELEM:
            state["gw_seen"] = time.time()
        elif "pump" in d:
            state["gw_seen"] = time.time()
            with lock:
                if d["pump"] == 1 and (state["lockout"] or world["tank_fault"]):
                    log("Node2", "REJECTED: pump start blocked by low-water / sensor lockout")
                else:
                    world["pump"] = 1 if d["pump"] == 1 else 0
                    log("Node2", f"command: pump -> {world['pump']}")

    c.on_connect, c.on_message = on_connect, on_message
    c.connect(BROKER, PORT, 30)
    c.loop_start()
    n = 0
    while True:
        if "zoneB" in world["killed"]:
            c.loop_stop(); c.disconnect(); return
        with lock:
            world["tank"] = (max(2.0, world["tank"] - random.uniform(1.0, 2.5)) if world["pump"]
                             else min(95.0, world["tank"] + random.uniform(0.1, 0.4)))
            fault = bool(world["tank_fault"])
            # local safety supervisor with hysteresis (lockout <15 %, release >=20 %)
            if fault or world["tank"] < 15.0:
                state["lockout"] = True
            elif world["tank"] >= 20.0:
                state["lockout"] = False
            if state["lockout"] and world["pump"]:
                world["pump"] = 0
                log("Node2", "FAIL-SAFE: low water / sensor fault -> pump OFF")
            if world["pump"] and time.time() - state["gw_seen"] > DEADMAN:
                world["pump"] = 0
                log("Node2", "FAIL-SAFE: gateway heartbeat lost -> pump OFF")
            world["alarm"] = int(state["lockout"])
            msg = {"node_id": "ZONE_B", "temperature_c": round(27 + random.uniform(-0.4, 0.6), 1),
                   "humidity_pct": round(55 + random.uniform(-2, 3), 1),
                   "reservoir_level_pct": None if fault else round(world["tank"], 1),
                   "water_depth_cm": None if fault else round(world["tank"] * 2.0, 1),
                   "sensor_fault": int(fault), "rain_detected": world["rain"],
                   "pump_state": world["pump"], "alarm_active": world["alarm"],
                   "timestamp_ms": int(time.time() * 1000)}
        c.publish(B_TELEM, json.dumps(msg))
        log("Node2", f"tank={msg['reservoir_level_pct']}% pump={msg['pump_state']} rain={msg['rain_detected']} alarm={msg['alarm_active']}")
        time.sleep(PERIOD)


# ------------------------------------------------------------------ Node 3 (gateway)
def gateway():
    c = make_client("Sim-Gateway")
    g = {"A": {"soil": 50.0, "valve": 0, "seen": 0.0, "stat": True},
         "B": {"tank": 100.0, "pump": 0, "rain": 0, "alarm": 0, "fault": 0, "seen": 0.0, "stat": True},
         "estop": False, "manual": False, "mv": 0, "mp": 0, "manual_since": 0.0,
         "irrigating": False, "low": False, "status": "SYSTEM READY", "note": "", "last_cmd": {"v": 0, "p": 0}}
    c.will_set(GW_STAT, json.dumps({"status": "offline", "node": "GATEWAY"}), qos=1, retain=True)

    def on_connect(cl, ud, fl, rc, props=None):
        cl.subscribe([(A_TELEM, 0), (B_TELEM, 0), (A_STAT, 1), (B_STAT, 1), (GW_OVERRIDE, 1)])
        cl.publish(GW_STAT, json.dumps({"status": "online", "node": "GATEWAY"}), qos=1, retain=True)

    def on_message(cl, ud, msg):
        if "gateway" in world["killed"]:
            return
        try:
            d = json.loads(msg.payload)
        except ValueError:
            return
        now = time.time()
        if msg.topic == A_TELEM:
            g["A"].update(soil=d.get("soil_moisture_pct", g["A"]["soil"]), valve=d.get("valve_state", 0), seen=now, stat=True)
        elif msg.topic == B_TELEM:
            lvl = d.get("reservoir_level_pct")
            g["B"].update(tank=0.0 if lvl is None else lvl, pump=d.get("pump_state", 0), rain=d.get("rain_detected", 0),
                          alarm=d.get("alarm_active", 0), fault=d.get("sensor_fault", 0), seen=now, stat=True)
        elif msg.topic == A_STAT:
            g["A"]["stat"] = d.get("status") == "online"
        elif msg.topic == B_STAT:
            g["B"]["stat"] = d.get("status") == "online"
        elif msg.topic == GW_OVERRIDE:
            if "emergency_stop" in d:
                g["estop"] = d["emergency_stop"] == 1
                log("Gateway", f"emergency stop = {g['estop']}")
            if "mode" in d:
                g["manual"] = d["mode"] == "manual"; g["manual_since"] = now
            if "valve" in d or "pump" in d:
                if not g["manual"]:
                    g["manual"], g["mv"], g["mp"] = True, g["A"]["valve"], g["B"]["pump"]
                g["manual_since"] = now
                g["mv"] = int(d.get("valve", g["mv"])); g["mp"] = int(d.get("pump", g["mp"]))

    c.on_connect, c.on_message = on_connect, on_message
    c.connect(BROKER, PORT, 30)
    c.loop_start()
    last_hb = 0.0
    last_sent = {"v": 0.0, "p": 0.0}

    def cmd_valve(s):
        if g["A"]["valve"] != s and time.time() - last_sent["v"] > PERIOD * 0.6:
            last_sent["v"] = time.time(); c.publish(A_CMD, json.dumps({"valve": s}), qos=1)
            log("Gateway", f"-> Zone A valve {'OPEN' if s else 'CLOSE'}")

    def cmd_pump(s):
        if g["B"]["pump"] != s and time.time() - last_sent["p"] > PERIOD * 0.6:
            last_sent["p"] = time.time(); c.publish(B_CMD, json.dumps({"pump": s}), qos=1)
            log("Gateway", f"-> Zone B pump {'ON' if s else 'OFF'}")

    def apply(v, p, urgent):
        if not p: cmd_pump(0)
        if not v and (urgent or g["B"]["pump"] == 0): cmd_valve(0)
        if v: cmd_valve(1)
        if p and g["A"]["valve"] == 1: cmd_pump(1)

    start = time.time()
    while True:
        if "gateway" in world["killed"]:
            c.loop_stop(); c.disconnect(); return
        now = time.time()
        a_on = g["A"]["seen"] > 0 and g["A"]["stat"] and now - g["A"]["seen"] < NODE_TIMEOUT
        b_on = g["B"]["seen"] > 0 and g["B"]["stat"] and now - g["B"]["seen"] < NODE_TIMEOUT
        g["note"] = ""
        if g["manual"] and now - g["manual_since"] > 600:
            g["manual"] = False
        if g["estop"]:
            apply(False, False, True); g["status"] = "E-STOP ACTIVE"
        elif not a_on or not b_on:
            apply(False, False, True); g["status"] = "ZONE A OFFLINE" if not a_on else "ZONE B OFFLINE"
            g["note"] = "field node offline - irrigation halted"
        else:
            if g["B"]["tank"] < 15.0 or g["B"]["alarm"] or g["B"]["fault"]: g["low"] = True
            elif g["B"]["tank"] >= 20.0: g["low"] = False
            if g["low"]:
                apply(False, False, True); g["status"] = "TANK SENSOR FLT" if g["B"]["fault"] else "LOW WATER ALARM"
            elif g["manual"]:
                v, p = g["mv"] == 1, g["mp"] == 1
                if p and not v: p = False; g["note"] = "pump blocked: valve closed"
                apply(v, p, False); g["status"] = "MANUAL MODE"
            elif g["B"]["rain"]:
                g["irrigating"] = False; apply(False, False, False); g["status"] = "RAIN - NO IRRIG"
            else:
                if g["A"]["soil"] < 35.0: g["irrigating"] = True
                elif g["A"]["soil"] >= 65.0: g["irrigating"] = False
                apply(g["irrigating"], g["irrigating"], False)
                g["status"] = "IRRIGATING" if g["irrigating"] else "SYSTEM READY"
        if now - last_hb >= HEARTBEAT:
            last_hb = now
            c.publish(GW_TELEM, json.dumps({
                "gateway_id": "GATEWAY_CENTRAL", "emergency_stop": int(g["estop"]),
                "mode": "manual" if g["manual"] else "auto", "zoneA_online": int(a_on), "zoneB_online": int(b_on),
                "active_irrigation": int(g["A"]["valve"] and g["B"]["pump"]), "status": g["status"],
                "note": g["note"], "uptime_sec": int(now - start)}))
            log("Gateway", f"status={g['status']} mode={'manual' if g['manual'] else 'auto'}")
        time.sleep(PERIOD * 0.375)     # 1.5 s decision period at PERIOD=4


# ------------------------------------------------------------------ fault injection
def injector():
    c = make_client("Sim-Inject")

    def on_connect(cl, ud, fl, rc, props=None):
        cl.subscribe(INJECT)

    def on_message(cl, ud, msg):
        try:
            d = json.loads(msg.payload)
        except ValueError:
            return
        with lock:
            for k in ("soil", "rain", "tank", "tank_fault"):
                if k in d:
                    world[k] = d[k]
            if "kill" in d:
                world["killed"].add(d["kill"])
        log("Inject", f"applied {d}")

    c.on_connect, c.on_message = on_connect, on_message
    c.connect(BROKER, PORT, 30)
    c.loop_start()


def scenario():
    """Scripted test sequence (reproduces the report's simulator test cases)."""
    pub = make_client("Sim-Scenario")
    pub.connect(BROKER, PORT, 30)
    pub.loop_start()
    inj = lambda d: (pub.publish(INJECT, json.dumps(d)), log("Scenario", f"inject {d}"))
    wait = lambda n: time.sleep(PERIOD * n)
    log("Scenario", "TC-A dry soil -> autonomous irrigation"); inj({"soil": 20}); wait(4)
    log("Scenario", "TC-B rain starts while irrigating -> inhibit"); inj({"rain": 1}); wait(3)
    inj({"rain": 0, "soil": 20}); wait(4)
    log("Scenario", "TC-C critically low reservoir -> lockout"); inj({"tank": 8}); wait(4)
    inj({"tank": 60}); wait(3)
    log("Scenario", "TC-D ultrasonic fault -> fail-safe"); inj({"tank_fault": 1}); wait(3)
    inj({"tank_fault": 0}); wait(3)
    log("Scenario", "TC-E gateway dies -> dead-man timers close valve and pump"); inj({"soil": 20}); wait(4)
    inj({"kill": "gateway"}); wait(7)
    log("Scenario", "done"); os._exit(0)


if __name__ == "__main__":
    print("=" * 70)
    print(f"  SMART AGRICULTURE VIRTUAL MULTI-NODE SIMULATOR  broker={BROKER}:{PORT}  period={PERIOD}s")
    print("=" * 70)
    injector()
    for fn in (node1, node2, gateway):
        threading.Thread(target=fn, daemon=True).start()
    if "--scenario" in sys.argv:
        scenario()
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        print("\nSimulator stopped.")
