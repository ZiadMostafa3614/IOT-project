# Multi-Node Smart Agriculture & Precision Irrigation System (ELC4015 IoT Project)

Three ESP32 nodes (Zone A crop node, Zone B reservoir/weather node, central edge gateway) communicate over MQTT;
a Flask + SQLite backend serves a live dashboard. Topic 7 – Smart Agriculture.

## Repository layout
```
wokwi/node1_zoneA, node2_zoneB, node3_gateway   firmware (sketch.ino, diagram.json, libraries.txt – versions pinned)
backend/app.py                                  Flask + MQTT + SQLite backend, token-protected control API
backend/virtual_multi_node_sim.py               Python mirror of the 3 nodes with fault injection
backend/tests/                                  run_scenario_test.sh, run_api_security_test.sh (need mosquitto)
docs/report.tex  (+ report.pdf, images/, evidence/) the technical report (LaTeX, compile with XeLaTeX)
```

## Run the cloud side
```bash
pip install -r backend/requirements.txt
python backend/app.py            # prints http://127.0.0.1:5000 and the control token
python backend/virtual_multi_node_sim.py   # optional: virtual nodes instead of Wokwi
```
Environment variables: `MQTT_BROKER, MQTT_PORT, MQTT_USER, MQTT_PASS, MQTT_TLS=1, TOPIC_PREFIX, DASHBOARD_TOKEN, HOST, PORT, DB_PATH, NOTIFY_WEBHOOK`.
Reading the dashboard needs no token; control buttons ask for the token printed by the backend.

## Run the nodes in Wokwi
Open https://wokwi.com/projects/new/esp32 once per node, paste `sketch.ino`, `diagram.json`, `libraries.txt`, press Play.

## Safety behaviour (all tested)
Actuators boot OFF · pump locked out below 15 % tank (released ≥ 20 %) or on ultrasonic fault · gateway halts if a node is stale ·
field nodes close valve/pump if the gateway heartbeat is lost for 20 s · 30 min max run · ESP32 watchdog · manual mode runs through the gateway and expires after 10 min.

## Tests
```bash
bash backend/tests/run_scenario_test.sh        # TC-A..TC-E fault injection -> docs/evidence/
bash backend/tests/run_api_security_test.sh    # 401/400/429 checks, payload fuzzing
```
