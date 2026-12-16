#!/bin/bash
cd "$(dirname "$0")/.."
rm -f /tmp/test.db
export MQTT_BROKER=127.0.0.1 MQTT_PORT=1884 DASHBOARD_TOKEN=testtoken PORT=5055 DB_PATH=/tmp/test.db no_proxy='*'
setsid mosquitto -p 1884 >/tmp/mosq.log 2>&1 < /dev/null &
P1=$!
sleep 1
setsid python3 app.py >/tmp/app.log 2>&1 < /dev/null &
P2=$!
sleep 2
PERIOD=0.5 setsid python3 virtual_multi_node_sim.py >/tmp/sim2.log 2>&1 < /dev/null &
P3=$!
sleep 6
B=http://127.0.0.1:5055
c(){ curl --noproxy '*' -s -m 5 -o /dev/null -w "%{http_code}" "$@"; }
J='Content-Type: application/json'; K='X-API-Key: testtoken'
echo "no token     : $(c -X POST $B/api/control/valve -H "$J" -d '{"state":1}')   (expect 401)"
echo "bad token    : $(c -X POST $B/api/control/valve -H 'X-API-Key: nope' -H "$J" -d '{"state":1}')   (expect 401)"
echo "bad value    : $(c -X POST $B/api/control/valve -H "$K" -H "$J" -d '{"state":"abc"}')   (expect 400)"
echo "not json     : $(c -X POST $B/api/control/valve -H "$K" -d 'garbage')   (expect 400)"
echo "state=5      : $(c -X POST $B/api/control/valve -H "$K" -H "$J" -d '{"state":5}')   (expect 400)"
echo "valid        : $(c -X POST $B/api/control/valve -H "$K" -H "$J" -d '{"state":1}')   (expect 200)"
echo "immediate 2nd: $(c -X POST $B/api/control/valve -H "$K" -H "$J" -d '{"state":0}')   (expect 429)"
echo "mode bad     : $(c -X POST $B/api/control/mode -H "$K" -H "$J" -d '{"mode":"x"}')   (expect 400)"
echo "csv bad table: $(c "$B/api/export.csv?table=users")   (expect 400)"
sleep 3
curl --noproxy '*' -s -m 5 $B/api/state | python3 -c "import sys,json; s=json.load(sys.stdin)['state']; print('after manual valve cmd -> mode:',s['gateway']['mode'],'| status:',s['gateway']['status'],'| valve:',s['zoneA']['valve_state'],'| soil:',s['zoneA']['soil_moisture_pct'])"
echo "estop x2     : $(c -X POST $B/api/control/emergency -H "$K" -H "$J" -d '{"emergency_stop":1}') $(c -X POST $B/api/control/emergency -H "$K" -H "$J" -d '{"emergency_stop":1}')  (expect 200 200)"
sleep 2
curl --noproxy '*' -s -m 5 $B/api/state | python3 -c "import sys,json; s=json.load(sys.stdin)['state']; print('after e-stop -> gateway:',s['gateway']['status'],'| estop',s['gateway']['emergency_stop'],'| valve',s['zoneA']['valve_state'],'| pump',s['zoneB']['pump_state'])"
c -X POST $B/api/control/emergency -H "$K" -H "$J" -d '{"emergency_stop":0}' >/dev/null
curl --noproxy '*' -s -m 5 "$B/api/export.csv?table=events" | head -3
curl --noproxy '*' -s -m 5 $B/api/history | python3 -c "import sys,json;d=json.load(sys.stdin);print(len(d['timestamps']),'aligned samples')"
python3 - <<'PY'
import paho.mqtt.client as m, json, time
c=m.Client(m.CallbackAPIVersion.VERSION2); c.connect("127.0.0.1",1884); c.loop_start()
c.publish("smartagri_elc4015/zoneA/telemetry", json.dumps({"soil_moisture_pct":"<script>","evil":"x","temperature_c":1e999}))
c.publish("smartagri_elc4015/zoneA/telemetry", "not json"); time.sleep(0.4)
PY
curl --noproxy '*' -s -m 5 $B/api/state | python3 -c "import sys,json; a=json.load(sys.stdin)['state']['zoneA']; print('malicious key stored:', 'evil' in a, '| soil after string payload ->', a['soil_moisture_pct'], '| temp after inf ->', a['temperature_c'])"
echo "--- backend errors:"; grep -i -E "traceback|error" /tmp/app.log | head -3
kill $P1 $P2 $P3 2>/dev/null
