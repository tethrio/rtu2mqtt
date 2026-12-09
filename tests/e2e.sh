#!/usr/bin/env bash
# End-to-end test: simulated Modbus slave -> gateway -> mosquitto -> subscriber.
# Injects a broker outage and a hard kill (SIGKILL) of the gateway, then checks that every
# sequence number arrived at the subscriber at least once.
# Set MOSQUITTO to use a different broker binary.
set -euo pipefail
BUILD=${1:-build}
GW="$BUILD/rtu2mqtt-gw"
PORT=18830
mkdir -p "$BUILD"
W=$(mktemp -d "$(cd "$BUILD" && pwd)/e2e.XXXXXX")
trap 'rc=$?; kill $(jobs -p) 2>/dev/null || true; if [ $rc -ne 0 ]; then echo "--- gw.log"; cat "$W/gw.log" 2>/dev/null; echo "--- broker.log"; tail -5 "$W/broker.log" 2>/dev/null; fi; rm -rf "$W"' EXIT

cat > "$W/mosq.conf" <<CONF
listener $PORT 127.0.0.1
allow_anonymous true
persistence true
persistence_location $W/
CONF

start_broker() {
  "${MOSQUITTO:-mosquitto}" -c "$W/mosq.conf" >"$W/broker.log" 2>&1 & BROKER=$!
  sleep 0.5
  kill -0 $BROKER 2>/dev/null || { echo "broker failed to start"; cat "$W/broker.log"; exit 1; }
}
start_gw() { "$GW" --tty "$(cat "$W/pty")" --interval-ms 100 --port $PORT --topic e2e \
               --flash "$W/gw.flash" --source 7 2>>"$W/gw.log" & GWPID=$!; }

python3 tests/modbus_slave_sim.py --path-file "$W/pty" --drop 17 & SIM=$!
for _ in $(seq 50); do [ -s "$W/pty" ] && break; sleep 0.1; done

start_broker
mosquitto_sub -h 127.0.0.1 -p $PORT -q 1 -c -i e2e-sub -t e2e/data >"$W/out.txt" 2>/dev/null & SUB=$!
sleep 0.5
start_gw
sleep 3

echo "broker outage"
kill $BROKER; wait $BROKER 2>/dev/null || true
sleep 3
start_broker
sleep 3

echo "gateway hard kill"
kill -9 $GWPID; wait $GWPID 2>/dev/null || true
sleep 1
start_gw
sleep 3

kill $SIM            # stop producing; let the gateway drain
sleep 4
kill $GWPID; wait $GWPID 2>/dev/null || true
sleep 1
kill $SUB 2>/dev/null || true

python3 - "$W/out.txt" <<'PY'
import json, sys
seqs, dup = {}, 0
for line in open(sys.argv[1]):
    line = line.strip()
    if not line:
        continue
    m = json.loads(line)
    key = (m["epoch"], m["seq"])
    if key in seqs:
        dup += 1
    seqs[key] = m
epochs = {e for e, _ in seqs}
assert len(epochs) == 1, f"unexpected epochs {epochs}"
nums = sorted(s for _, s in seqs)
missing = sorted(set(range(1, nums[-1] + 1)) - set(nums))
print(f"received {len(nums)} unique readings (seq 1..{nums[-1]}), {dup} duplicates, missing {missing}")
assert nums[-1] >= 60, "too few readings"
assert not missing, "gap in sequence numbers"
PY
echo "gateway log:"; cat "$W/gw.log"
echo "E2E PASS"
