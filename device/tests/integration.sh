#!/usr/bin/env bash
# Host integration test: pbm_hostcli (net worker) against the demo server.
#   tests/integration.sh            uses build-host/pbm_hostcli
#   HOSTCLI=path tests/integration.sh   e.g. an ASan or TSan build
# Needs: node + `npm install` done in server/, curl, python3.
# The server always runs with WEATHER_SOURCE=fixture (no outside requests).
# Checks:
#   a) sse 8 s                      -> >= 5 STATE lines, 4 pages
#   b) poll interval 5, 12 s        -> >= 2 STATE; with DEMO_INTERVAL_SEC=0 a 304 in debug log
#   c) server killed 8 s, restarted -> CONN RETRY, then LIVE, then a new STATE
#   d) PING_SEC=60, --timeout 10    -> timeout reconnect within ~12 s
#   e) poll against a server that never answers -> net_stop still < 2 s
#   f) sse: garbage + partial frames after a good one -> Last-Event-ID is the good id
#   g) sse 10 s                     -> exactly one IMAGE w=734 h=864 bytes=634176 gray17=1
#   h) poll interval 2, 12 s        -> exactly one IMAGE (an unchanged src is not fetched again)
#   i) fake server: a good image (fetched once), a wrong-length one (IMGERR), and one
#      that hangs mid-body (net_stop still < 2 s)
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
  (cd "$SERVER_DIR" && exec env PORT="$PORT" WEATHER_SOURCE=fixture "$@" ./node_modules/.bin/tsx src/index.ts) \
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
grep -q ' STATE .* pages=4 ' "$WORK/a.out" && ok "a: 4 pages" || { bad "a: no 'pages=4' STATE line"; show a; }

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

# ---- g) map image over SSE ---------------------------------------------------
say "g) sse 10 s -> one map image"
start_server DEMO_INTERVAL_SEC=1
run_cli g --url "$URL" --mode sse --seconds 10
n=$(count g ' IMAGE ')
m=$(grep -cE ' IMAGE src=/api/map\.gray\?v=[0-9a-f]+ w=734 h=864 bytes=634176 gray17=1$' "$WORK/g.out" || true)
[ "$n" -eq 1 ] && [ "$m" -eq 1 ] && ok "g: one 734x864 image, 16 grays" \
  || { bad "g: $n IMAGE lines, $m as expected (want 1)"; show g; tail -20 "$WORK/g.err"; }
grep -q ' IMGERR .' "$WORK/g.out" && { bad "g: image error"; show g; }

# ---- h) poll: an unchanged src is not downloaded again ----------------------
say "h) poll interval 2 for 12 s -> one map image"
run_cli h --url "$URL" --mode poll --interval 2 --seconds 12
n=$(count h ' IMAGE ')
s=$(count h ' STATE ')
[ "$n" -eq 1 ] && ok "h: one IMAGE over $s STATE lines" || { bad "h: $n IMAGE lines, want 1"; show h; }
stop_server

# ---- i) image errors and stop during an image download (fake server) -------
# /api/state names one map (src given), with a new version every request;
# /img/good is 12 bytes of 0x11 (4x3), /img/bad 11 bytes, /img/hang sends
# headers and 2 bytes, then nothing.
FI_PORT=$((PORT + 3))
fake_img_server() { # src record-file
  python3 -I -c '
import sys, time, http.server, socketserver
port, src, rec = int(sys.argv[1]), sys.argv[2], sys.argv[3]
ver = [0]
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send(self, code, body, extra=()):
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        for k, v in extra: self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)
    def do_GET(self):
        with open(rec, "a") as f: f.write(self.path + "\n")
        if self.path == "/api/state":
            ver[0] += 1
            doc = ("{\"version\":%d,\"pages\":[{\"id\":\"m\",\"widgets\":[{\"id\":\"m\","
                   "\"type\":\"map\",\"src\":\"%s\",\"width\":4,\"height\":3}]}]}" % (ver[0], src))
            self.send(200, doc.encode())
        elif self.path == "/img/good":
            self.send(200, b"\x11" * 12, [("X-Image-Width", "4"), ("X-Image-Height", "3")])
        elif self.path == "/img/bad":
            self.send(200, b"\x11" * 11)
        elif self.path == "/img/hang":
            self.send_response(200)
            self.send_header("Content-Length", "12")
            self.end_headers()
            self.wfile.write(b"\x11\x11"); self.wfile.flush()
            time.sleep(60)
        else:
            self.send(404, b"{}")
class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True
S(("127.0.0.1", port), H).serve_forever()
' "$FI_PORT" "$1" "$2" &
  FK_PID=$!
  sleep 0.5
}
stop_fake() { kill "$FK_PID" 2>/dev/null; wait "$FK_PID" 2>/dev/null; FK_PID=""; }

say "i) fake server: good image, polled every 1 s for 5 s"
fake_img_server /img/good "$WORK/i1.rec"
run_cli i1 --url "http://127.0.0.1:$FI_PORT" --mode poll --interval 1 --seconds 5
stop_fake
n=$(count i1 ' IMAGE src=/img/good w=4 h=3 bytes=12 gray17=1$')
g=$(grep -c '^/img/good$' "$WORK/i1.rec" || true)
s=$(count i1 ' STATE ')
[ "$n" -eq 1 ] && [ "$g" -eq 1 ] && [ "$s" -ge 3 ] && ok "i: one IMAGE, one download, $s STATE lines" \
  || { bad "i: $n IMAGE, $g downloads, $s STATE (want 1, 1, >= 3)"; show i1; }

say "i) fake server: image 1 byte short"
fake_img_server /img/bad "$WORK/i2.rec"
run_cli i2 --url "http://127.0.0.1:$FI_PORT" --mode poll --interval 1 --seconds 4
stop_fake
grep -q ' IMGERR image is 11 bytes, expected 12$' "$WORK/i2.out" && ok "i: IMGERR for a short image" \
  || { bad "i: no IMGERR line"; show i2; }
[ "$(count i2 ' IMAGE ')" -eq 0 ] || { bad "i: short image was accepted"; show i2; }
grep -q 'img: /img/bad error: image is 11 bytes, expected 12, retry in' "$WORK/i2.err" \
  && ok "i: error logged" || { bad "i: no 'img: ... error' log line"; tail -5 "$WORK/i2.err"; }

say "i) fake server: image download hangs, stop"
fake_img_server /img/hang "$WORK/i3.rec"
run_cli i3 --url "http://127.0.0.1:$FI_PORT" --mode poll --interval 1 --seconds 3
stop_fake
grep -q '^/img/hang$' "$WORK/i3.rec" && ok "i: the hanging download was running at stop" \
  || bad "i: no image request"

echo
if [ "$FAILS" -eq 0 ]; then
  echo "integration: all checks passed ($HOSTCLI)"
  rm -rf "$WORK"
  exit 0
fi
echo "integration: $FAILS check(s) failed, logs in $WORK"
exit 1
