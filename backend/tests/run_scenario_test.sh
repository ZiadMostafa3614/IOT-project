#!/bin/bash
# Reproduces the network-level test cases TC-A..TC-E of the report.
# Requires: mosquitto (local broker), python3, flask, paho-mqtt.   Usage: bash tests/run_scenario_test.sh
cd "$(dirname "$0")/.."
OUT=${OUT:-../docs/evidence}; mkdir -p "$OUT"; rm -f /tmp/agri_test.db
export MQTT_BROKER=127.0.0.1 MQTT_PORT=1884 DASHBOARD_TOKEN=testtoken PORT=5055 DB_PATH=/tmp/agri_test.db no_proxy='*'
mosquitto -p 1884 >/dev/null 2>&1 & P1=$!; sleep 1
python3 app.py >/dev/null 2>&1 & P2=$!; sleep 2
PERIOD=0.5 python3 virtual_multi_node_sim.py --scenario > "$OUT/scenario_sim_log.txt" 2>&1
sleep 12   # let the backend notice the dead gateway/nodes
python3 - "$OUT/scenario_backend_events.txt" <<'PY'
import sqlite3, sys
db = sqlite3.connect('/tmp/agri_test.db')
with open(sys.argv[1], 'w') as f:
    for t, src, msg, sev in db.execute("select strftime('%H:%M:%S',ts,'unixepoch'),source,message,severity from events order by ts"):
        f.write(f"{t}  {sev.upper():7s} {src:14s} {msg}\n")
PY
kill $P2 $P1 2>/dev/null
