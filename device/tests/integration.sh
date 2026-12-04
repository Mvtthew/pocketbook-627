#!/usr/bin/env bash
# Host integration test: pbm_hostcli (net worker) against the demo server.
#   tests/integration.sh            uses build-host/pbm_hostcli
#   HOSTCLI=path tests/integration.sh   e.g. an ASan or TSan build
# Needs: node + `npm install` done in server/, curl, python3.
# Checks:
#   a) sse 8 s                      -> >= 5 STATE lines
#   b) poll interval 5, 12 s        -> >= 2 STATE; with DEMO_INTERVAL_SEC=0 a 304 in debug log
#   c) server killed 8 s, restarted -> CONN RETRY, then LIVE, then a new STATE
#   d) PING_SEC=60, --timeout 10    -> timeout reconnect within ~12 s
#   e) poll against a server that never answers -> net_stop still < 2 s
#   f) sse: garbage + partial frames after a good one -> Last-Event-ID is the good id
# Every run must stop in < 2000 ms and print no sanitizer report.
set -uo pipefail
cd "$(dirname "$0")/.."
DEV="$PWD"
SERVER_DIR="$DEV/../server"
HOSTCLI="${HOSTCLI:-$DEV/build-host/pbm_hostcli}"
PORT="${PORT:-18080}"
URL="http://127.0.0.1:$PORT"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/pbm-integ.XXXXXX")"
SRV_PID=""
FAILS=0

[ -x "$HOSTCLI" ] || { echo "no $HOSTCLI (run ./build.sh host first)"; exit 2; }
[ -d "$SERVER_DIR/node_modules" ] || { echo "run npm install in server/ first"; exit 2; }

say()  { echo "== $*"; }
ok()   { echo "   ok: $*"; }
bad()  { echo "   FAIL: $*"; FAILS=$((FAILS + 1)); }

start_server() { # env assignments as args
  (cd "$SERVER_DIR" && exec env PORT="$PORT" "$@" ./node_modules/.bin/tsx src/index.ts) \
    >>"$WORK/server.log" 2>&1 &
  SRV_PID=$!
  for _ in $(seq 1 100); do
    curl -sf "$URL/api/health" >/dev/null 2>&1 && return 0
    sleep 0.2
  done
  echo "server did not start"; cat "$WORK/server.log"; exit 2
}

stop_server() {
  if [ -n "$SRV_PID" ]; then
    kill "$SRV_PID" 2>/dev/null
    wait "$SRV_PID" 2>/dev/null
    SRV_PID=""
  fi
}

cleanup() { stop_server; [ -n "${BH_PID:-}" ] && kill "$BH_PID" 2>/dev/null; [ -n "${FK_PID:-}" ] && kill "$FK_PID" 2>/dev/null; }
trap cleanup EXIT

# run_cli NAME ARGS... : stdout lines prefixed with elapsed seconds -> $WORK/NAME.out,
# stderr (log) -> $WORK/NAME.err. Checks exit code, stop time, sanitizers.
run_cli() {
  local name="$1"; shift
  local start=$SECONDS
  "$HOSTCLI" "$@" 2>"$WORK/$name.err" | while IFS= read -r l; do
    echo "$((SECONDS - start)) $l"
  done >"$WORK/$name.out"
  local rc=${PIPESTATUS[0]}
  check_run "$name" "$rc"
}

check_run() {
  local name="$1" rc="$2"
  [ "$rc" -eq 0 ] || bad "$name: hostcli exit code $rc"
  if grep -qE 'AddressSanitizer|LeakSanitizer|ThreadSanitizer|UndefinedBehaviorSanitizer|runtime error:' \
       "$WORK/$name.err"; then
    bad "$name: sanitizer report"
    grep -m 20 -E 'Sanitizer|runtime error|#[0-9]' "$WORK/$name.err"
  fi
  local ms
  ms=$(sed -n 's/.*STOPPED ms=\([0-9]*\).*/\1/p' "$WORK/$name.out")
  if [ -z "$ms" ]; then bad "$name: no STOPPED line"
  elif [ "$ms" -ge 2000 ]; then bad "$name: net_stop took $ms ms"
  else ok "$name: net_stop took $ms ms"; fi
}

count() { grep -c "$2" "$WORK/$1.out" || true; }
show()  { sed 's/^/     | /' "$WORK/$1.out"; }

# ---- a) SSE ---------------------------------------------------------------
say "a) sse 8 s, demo every 1 s"
start_server DEMO_INTERVAL_SEC=1
run_cli a --url "$URL" --mode sse --seconds 8
n=$(count a ' STATE ')
[ "$n" -ge 5 ] && ok "a: $n STATE lines" || { bad "a: $n STATE lines (< 5)"; show a; }
grep -q ' STATE .* pages=2 ' "$WORK/a.out" && ok "a: 2 pages" || { bad "a: no 'pages=2' STATE line"; show a; }

# ---- b) poll ---------------------------------------------------------------
say "b) poll interval 5 for 12 s"
run_cli b1 --url "$URL" --mode poll --interval 5 --seconds 12
n=$(count b1 ' STATE ')
[ "$n" -ge 2 ] && ok "b: $n STATE lines" || { bad "b: $n STATE lines (< 2)"; show b1; }
stop_server

say "b) poll with DEMO_INTERVAL_SEC=0 -> 304"
start_server DEMO_INTERVAL_SEC=0
run_cli b2 --url "$URL" --mode poll --interval 5 --seconds 12 -v
n=$(grep -c 'poll 304' "$WORK/b2.err" || true)
[ "$n" -ge 1 ] && ok "b: $n x 304 in debug log" || { bad "b: no 304 in debug log"; tail -20 "$WORK/b2.err"; }
n=$(count b2 ' STATE ')
[ "$n" -eq 1 ] && ok "b: exactly 1 STATE (unchanged state not republished)" \
  || { bad "b: $n STATE lines, want 1"; show b2; }
stop_server

# ---- c) server restart -----------------------------------------------------
say "c) sse, server down for 8 s"
start_server DEMO_INTERVAL_SEC=1
start=$SECONDS
( "$HOSTCLI" --url "$URL" --mode sse --seconds 32 2>"$WORK/c.err"; echo "EXIT $?" ) |
  while IFS= read -r l; do echo "$((SECONDS - start)) $l"; done >"$WORK/c.out" &
CLI_PID=$!
sleep 3
stop_server
sleep 8
start_server DEMO_INTERVAL_SEC=1
wait "$CLI_PID"
rc=$(sed -n 's/.* EXIT \([0-9]*\)$/\1/p' "$WORK/c.out")
check_run c "${rc:-1}"
# RETRY, then LIVE, then STATE, in this order
if awk '/ CONN RETRY /{r=1} r&&/ CONN LIVE/{l=1} l&&/ STATE /{s=1} END{exit !s}' "$WORK/c.out"; then
  ok "c: RETRY -> LIVE -> STATE"
else
  bad "c: no RETRY -> LIVE -> STATE sequence"; show c
fi
stop_server

# ---- d) dead-stream timeout ------------------------------------------------
say "d) sse, PING_SEC=60, no demo, --timeout 10"
start_server DEMO_INTERVAL_SEC=0 PING_SEC=60
run_cli d --url "$URL" --mode sse --timeout 10 --seconds 20
t=$(awk '/ CONN RETRY .*([Tt]imeout|too slow)/{print $1; exit}' "$WORK/d.out")
if [ -n "$t" ] && [ "$t" -le 13 ]; then ok "d: timeout reconnect at ${t} s"
else bad "d: no timeout reconnect within 13 s"; show d; fi
if awk '/ CONN RETRY /{r=1} r&&/ CONN LIVE/{l=1} END{exit !l}' "$WORK/d.out"; then
  ok "d: LIVE again after the reconnect"
else bad "d: not LIVE again after the reconnect"; show d; fi
stop_server

# ---- e) stop during a hanging request --------------------------------------
say "e) poll against a server that accepts and never answers"
BH_PORT=$((PORT + 1))
python3 -I -c '
import socket, sys, time
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", int(sys.argv[1]))); s.listen(8)
conns = []
while True:
    c, _ = s.accept(); conns.append(c)
' "$BH_PORT" &
BH_PID=$!
sleep 0.5
run_cli e --url "http://127.0.0.1:$BH_PORT" --mode poll --interval 5 --seconds 3
kill "$BH_PID" 2>/dev/null; wait "$BH_PID" 2>/dev/null; BH_PID=""

# ---- f) Last-Event-ID only names a state that was applied -----------------
say "f) sse: good state id 5, garbage id 9, partial id 11, close -> Last-Event-ID: 5"
FK_PORT=$((PORT + 2))
python3 -I -c '
import socket, sys, threading
port, rec = int(sys.argv[1]), sys.argv[2]
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", port)); s.listen(8)
good = "{\"version\":%d,\"tiles\":[{\"id\":\"a\",\"value\":\"1\"}]}"
head = b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
n = 0
while True:
    c, _ = s.accept(); n += 1
    req = b""
    while b"\r\n\r\n" not in req:
        d = c.recv(4096)
        if not d: break
        req += d
    lei = [l.split(b":", 1)[1].strip().decode() for l in req.split(b"\r\n")
           if l.lower().startswith(b"last-event-id:")]
    with open(rec, "a") as f: f.write("conn %d last-event-id %s\n" % (n, lei[0] if lei else "-"))
    if n == 1:
        c.sendall(head + ("id: 5\nevent: state\ndata: " + good % 5 + "\n\n"
                          "id: 9\nevent: state\ndata: {garbage\n\n"
                          "id: 11\nevent: state\ndata: {\"version\":11,").encode())
        c.close()
    else:
        c.sendall(head + ("id: 12\nevent: state\ndata: " + good % 12 + "\n\n").encode())
        threading.Timer(30, c.close).start()
' "$FK_PORT" "$WORK/f.rec" &
FK_PID=$!
sleep 0.5
run_cli f --url "http://127.0.0.1:$FK_PORT" --mode sse --seconds 9
kill "$FK_PID" 2>/dev/null; wait "$FK_PID" 2>/dev/null
if grep -q '^conn 1 last-event-id -$' "$WORK/f.rec" && grep -q '^conn 2 last-event-id 5$' "$WORK/f.rec"; then
  ok "f: reconnect sent Last-Event-ID: 5"
else
  bad "f: wrong Last-Event-ID"; sed 's/^/     | /' "$WORK/f.rec" 2>/dev/null; show f
fi
n=$(count f ' STATE v=12 ')
[ "$n" -eq 1 ] && ok "f: state of the 2nd stream applied" || { bad "f: no STATE v=12"; show f; }

echo
if [ "$FAILS" -eq 0 ]; then
  echo "integration: all checks passed ($HOSTCLI)"
  rm -rf "$WORK"
  exit 0
fi
echo "integration: $FAILS check(s) failed, logs in $WORK"
exit 1
