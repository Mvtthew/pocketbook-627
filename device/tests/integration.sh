#!/usr/bin/env bash
# Host integration test: pbm_hostcli (net worker) against the demo server.
#   tests/integration.sh            uses build-host/pbm_hostcli
#   HOSTCLI=path tests/integration.sh   e.g. an ASan or TSan build
# Needs: node + `npm install` done in server/, curl, python3.
# The server always runs with WEATHER_SOURCE=fixture (no outside requests).
# Checks (the device only polls, one page at a time; protocol.md *Polling*):
#   a) shown page weather (period 10 s), demo changing other pages every 1 s, 14 s
#      -> exactly 1 STATE (5 pages, with radar), then a 304 for ?page=weather
#   b) page switch: weather -> overview after 12 s (overview's last ok is 12 s old)
#      -> a fetch at once and a STATE; a switch after 3 s (not due) -> no fetch
#   c) server killed 8 s, restarted -> CONN RETRY, then LIVE, then a new STATE;
#      no server at all -> RETRY stays between retries (no CONNECTING)
#   d) the shown page overview changes every 1 s -> a STATE every period
#   e) poll against a server that never answers -> net_stop still < 2 s
#   g) map image only while the map page is shown: shown map -> exactly one IMAGE
#      w=734 h=864 bytes=634176 gray17=1 (a 304 does not fetch it again); shown
#      weather -> none; weather -> map after 3 s -> one IMAGE after the switch
#   i) fake server that ignores ?page= and sends no ETag (an old server): a good
#      image (fetched once), a wrong-length one (IMGERR), and one that hangs
#      mid-body (net_stop still < 2 s)
#   r) radar replay strip (the server's radar page, J5): radar shown 8 s with no request -> no
#      REPLAY, one 734x864 IMAGE; --replay-after 2 -> exactly one REPLAY of 4
#      frames (4*317088 bytes); leaving the page before the request -> none
#   j) fake server, replay strips: a good one (gzip when the client asks for
#      it, decoded length checked), a wrong X-Frame-Count and a missing one
#      (REPERR, no second request), one that hangs and the page is left
#      (cancelled: no REPERR, no retry)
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
  # health, then the map (the fixture weather and map pages settle at start-up,
  # so a test does not see them change)
  for _ in $(seq 1 150); do
    curl -sf "$URL/api/health" >/dev/null 2>&1 && curl -sfI "$URL/api/map.gray" >/dev/null 2>&1 \
      && { sleep 0.5; return 0; }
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

# Every page polled every 10 s (the server's minimum); the device floor is
# lowered with --min.
FAST="PAGE_REFRESH_SEC=overview=10,trends=10,weather=10,map=10,radar=10"

# ---- a) per-page 304 ---------------------------------------------------------
say "a) weather shown, other pages change every 1 s, 14 s"
start_server DEMO_INTERVAL_SEC=1 "$FAST"
run_cli a --url "$URL" --min 2 --page weather --seconds 14 -v
n=$(count a ' STATE ')
[ "$n" -eq 1 ] && ok "a: exactly 1 STATE" || { bad "a: $n STATE lines, want 1"; show a; }
grep -q ' STATE .* pages=5 widgets=[0-9]* page=weather changed=1$' "$WORK/a.out" \
  && ok "a: 5 pages, fetched for weather" || { bad "a: no 'pages=5 ... page=weather' STATE"; show a; }
n=$(grep -c "poll 304 not modified (page 'weather', \"weather\.[0-9]*\")" "$WORK/a.err" || true)
[ "$n" -ge 1 ] && ok "a: $n x 304 for weather" || { bad "a: no 304 for weather"; tail -20 "$WORK/a.err"; }
n=$(grep -c 'net: GET .*/api/state?page=weather' "$WORK/a.err" || true)
m=$(grep -c 'net: GET ' "$WORK/a.err" || true)
[ "$n" -eq 2 ] && [ "$m" -eq 2 ] && ok "a: 2 requests, both ?page=weather" \
  || { bad "a: $m requests, $n for ?page=weather (want 2, 2)"; grep 'net: GET' "$WORK/a.err"; }
grep -q ' IMAGE ' "$WORK/a.out" && { bad "a: map image fetched while weather was shown"; show a; }

# ---- b) page switch ----------------------------------------------------------
say "b) weather, switch to overview after 12 s"
run_cli b1 --url "$URL" --min 2 --page weather --switch-after 12 overview --seconds 15 -v
t=$(awk '/ SHOW overview/{s=$1} s!="" && / STATE .* page=overview /{print $1 - s; exit}' "$WORK/b1.out")
if [ -n "$t" ] && [ "$t" -le 1 ]; then ok "b: STATE for overview ${t} s after the switch"
else bad "b: no STATE for overview within 1 s of the switch"; show b1; fi
grep -q "net: page 'overview' shown, last ok 1[0-9] s ago, period 10 s" "$WORK/b1.err" \
  && ok "b: worker saw the switch" || { bad "b: no 'page overview shown' log"; grep 'net:' "$WORK/b1.err" | tail; }

say "b) weather, switch to overview after 3 s (not due yet)"
run_cli b2 --url "$URL" --min 2 --page weather --switch-after 3 overview --seconds 8 -v
n=$(count b2 ' STATE ')
m=$(grep -c 'net: GET ' "$WORK/b2.err" || true)
[ "$n" -eq 1 ] && [ "$m" -eq 1 ] && ok "b: no fetch before overview's period is over" \
  || { bad "b: $n STATE, $m requests (want 1, 1)"; show b2; grep 'net: GET' "$WORK/b2.err"; }

# ---- d) the shown page changes ----------------------------------------------
say "d) overview shown (changes every 1 s), 23 s"
run_cli d --url "$URL" --min 2 --page overview --seconds 23 -v
n=$(count d ' STATE .* page=overview changed=1')
[ "$n" -eq 3 ] && ok "d: 3 STATEs, one per 10 s period" || { bad "d: $n STATE lines, want 3"; show d; }
stop_server

# ---- c) server restart -----------------------------------------------------
say "c) server down for 8 s"
start_server DEMO_INTERVAL_SEC=1 "$FAST"
start=$SECONDS
( "$HOSTCLI" --url "$URL" --min 2 --page overview --seconds 32 2>"$WORK/c.err"; echo "EXIT $?" ) |
  while IFS= read -r l; do echo "$((SECONDS - start)) $l"; done >"$WORK/c.out" &
CLI_PID=$!
sleep 3
stop_server
sleep 8
start_server DEMO_INTERVAL_SEC=1 "$FAST"
wait "$CLI_PID"
rc=$(sed -n 's/.* EXIT \([0-9]*\)$/\1/p' "$WORK/c.out")
check_run c "${rc:-1}"
# RETRY, then LIVE, then STATE, in this order
if awk '/ CONN RETRY /{r=1} r&&/ CONN LIVE/{l=1} l&&/ STATE /{s=1} END{exit !s}' "$WORK/c.out"; then
  ok "c: RETRY -> LIVE -> STATE"
else
  bad "c: no RETRY -> LIVE -> STATE sequence"; show c
fi

say "c) no server at all, 9 s -> RETRY kept between retries"
# fails at once, retries after 4-6 s: the header stays at RETRY until a
# fetch succeeds, with no CONNECTING (and so no e-ink update) in between
run_cli c2 --url "http://127.0.0.1:1" --min 2 --page overview --seconds 9
n=$(grep -c 'net: RETRY -> CONNECTING' "$WORK/c2.err" || true)
r=$(grep -c 'net: retry in' "$WORK/c2.err" || true)
[ "$n" -eq 0 ] && [ "$r" -ge 2 ] && ok "c: $r retries, RETRY kept between them" \
  || { bad "c: $n RETRY -> CONNECTING, $r retries (want 0, >= 2)"; tail -20 "$WORK/c2.err"; }

# ---- g) map image only on the map page --------------------------------------
say "g) map shown 13 s -> one map image"
run_cli g1 --url "$URL" --min 2 --page map --seconds 13 -v
n=$(count g1 ' IMAGE ')
m=$(grep -cE ' IMAGE src=/api/map\.gray\?v=[0-9a-f]+ w=734 h=864 bytes=634176 gray17=1 owner=map/map$' "$WORK/g1.out" || true)
[ "$n" -eq 1 ] && [ "$m" -eq 1 ] && ok "g: one 734x864 image, 16 grays" \
  || { bad "g: $n IMAGE lines, $m as expected (want 1)"; show g1; tail -20 "$WORK/g1.err"; }
grep -q ' IMGERR .' "$WORK/g1.out" && { bad "g: image error"; show g1; }
grep -q "poll 304 not modified (page 'map'" "$WORK/g1.err" && ok "g: map page polled again (304)" \
  || { bad "g: no second poll of the map page"; grep 'net:' "$WORK/g1.err" | tail; }

say "g) weather shown 6 s -> no map image"
run_cli g2 --url "$URL" --min 2 --page weather --seconds 6
n=$(count g2 ' IMAGE ')
[ "$n" -eq 0 ] && ok "g: no image off the map page" || { bad "g: $n IMAGE lines, want 0"; show g2; }

say "g) weather, switch to map after 3 s -> one image after the switch"
run_cli g3 --url "$URL" --min 2 --page weather --switch-after 3 map --seconds 8
if awk '/ SHOW map/{s=1} / IMAGE /{if (s) i++; else e=1} END{exit !(i==1 && !e)}' "$WORK/g3.out"; then
  ok "g: one IMAGE, after the switch"
else bad "g: want exactly one IMAGE, after SHOW map"; show g3; fi
stop_server

# ---- r) radar replay strip ---------------------------------------------------
say "r) radar replay"
start_server "$FAST"
if ! curl -sf "$URL/api/state" | grep -q '"replaySrc"'; then
  bad "r: the server's state has no replaySrc (radar wiring, J5)"
else
  run_cli r1 --url "$URL" --min 2 --page radar --seconds 8 -v
  n=$(count r1 ' IMAGE src=/api/radar\.gray?v=[0-9a-f]* w=734 h=864 bytes=634176 gray17=1 ')
  [ "$n" -eq 1 ] && [ "$(count r1 ' REPLAY ')" -eq 0 ] && ok "r: still image only, no strip without a request" \
    || { bad "r: $n radar IMAGE lines (want 1) or a REPLAY"; show r1; }
  run_cli r2 --url "$URL" --min 2 --page radar --replay-after 2 --seconds 8 -v
  n=$(count r2 ' REPLAY src=/api/radar/replay\.gray?v=[0-9a-f]* w=734 h=864 frames=4 bytes=1268352 gray4=1$')
  [ "$n" -eq 1 ] && [ "$(count r2 ' REPLAY ')" -eq 1 ] && ok "r: one strip of 4 frames" \
    || { bad "r: want exactly one 4-frame REPLAY"; show r2; grep 'rep:' "$WORK/r2.err"; }
  grep -q ' REPERR ' "$WORK/r2.out" && { bad "r: replay error"; show r2; }
  run_cli r3 --url "$URL" --min 2 --page radar --replay-after 2 --switch-after 1 weather --seconds 6 -v
  [ "$(count r3 ' REPLAY ')" -eq 0 ] && ! grep -q 'rep: GET' "$WORK/r3.err" \
    && ok "r: left the page before the request: no strip" || { bad "r: strip fetched off the radar page"; show r3; }
fi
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
run_cli e --url "http://127.0.0.1:$BH_PORT" --interval 5 --seconds 3
kill "$BH_PID" 2>/dev/null; wait "$BH_PID" 2>/dev/null; BH_PID=""

# ---- i) image errors and stop during an image download (fake server) -------
# /api/state (any query; no ETag, like an old server) names one map (src
# given) on page m, with a new version every request;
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
        if self.path.split("?")[0] == "/api/state":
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
run_cli i1 --url "http://127.0.0.1:$FI_PORT" --min 1 --interval 1 --seconds 5
stop_fake
n=$(count i1 ' IMAGE src=/img/good w=4 h=3 bytes=12 gray17=1 owner=m/m$')
g=$(grep -c '^/img/good$' "$WORK/i1.rec" || true)
s=$(count i1 ' STATE ')
[ "$n" -eq 1 ] && [ "$g" -eq 1 ] && [ "$s" -ge 3 ] && ok "i: one IMAGE, one download, $s STATE lines" \
  || { bad "i: $n IMAGE, $g downloads, $s STATE (want 1, 1, >= 3)"; show i1; }

say "i) fake server: image 1 byte short"
fake_img_server /img/bad "$WORK/i2.rec"
run_cli i2 --url "http://127.0.0.1:$FI_PORT" --min 1 --interval 1 --seconds 4
stop_fake
grep -q ' IMGERR image is 11 bytes, expected 12$' "$WORK/i2.out" && ok "i: IMGERR for a short image" \
  || { bad "i: no IMGERR line"; show i2; }
[ "$(count i2 ' IMAGE ')" -eq 0 ] || { bad "i: short image was accepted"; show i2; }
grep -q 'img: /img/bad error: image is 11 bytes, expected 12, retry in' "$WORK/i2.err" \
  && ok "i: error logged" || { bad "i: no 'img: ... error' log line"; tail -5 "$WORK/i2.err"; }

say "i) fake server: image download hangs, stop"
fake_img_server /img/hang "$WORK/i3.rec"
run_cli i3 --url "http://127.0.0.1:$FI_PORT" --min 1 --interval 1 --seconds 3
stop_fake
grep -q '^/img/hang$' "$WORK/i3.rec" && ok "i: the hanging download was running at stop" \
  || bad "i: no image request"

# ---- j) replay strip errors, gzip and cancel (fake server) ----------------
# /api/state names one map 4x3 on page m (src /img/good) with replaySrc given;
# a frame is 6 bytes. /rep/good: 2 frames (gzip when Accept-Encoding has
# it), /rep/count3: X-Frame-Count 3 but 2 frames of body, /rep/nocount: no
# X-Frame-Count, /rep/hang: headers and 2 bytes, then nothing.
FR_PORT=$((PORT + 4))
fake_rep_server() { # replaySrc record-file
  python3 -I -c '
import sys, time, gzip, http.server, socketserver
port, rsrc, rec = int(sys.argv[1]), sys.argv[2], sys.argv[3]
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
        ae = self.headers.get("Accept-Encoding") or "-"
        with open(rec, "a") as f: f.write("%s %s\n" % (self.path, ae))
        dims = [("X-Image-Width", "4"), ("X-Image-Height", "3")]
        strip = bytes([0x0f, 0xf0, 0x12, 0x34, 0x56, 0x78]) * 2
        if self.path.split("?")[0] == "/api/state":
            ver[0] += 1
            doc = ("{\"version\":%d,\"pages\":[{\"id\":\"m\",\"widgets\":[{\"id\":\"m\","
                   "\"type\":\"map\",\"src\":\"/img/good\",\"width\":4,\"height\":3,"
                   "\"replaySrc\":\"%s\"}]}]}" % (ver[0], rsrc))
            self.send(200, doc.encode())
        elif self.path == "/img/good":
            self.send(200, b"\x11" * 12, dims)
        elif self.path == "/rep/good":
            if "gzip" in ae:
                self.send(200, gzip.compress(strip), dims + [("X-Frame-Count", "2"), ("Content-Encoding", "gzip")])
            else:
                self.send(200, strip, dims + [("X-Frame-Count", "2")])
        elif self.path == "/rep/count3":
            self.send(200, strip, dims + [("X-Frame-Count", "3")])
        elif self.path == "/rep/nocount":
            self.send(200, strip, dims)
        elif self.path == "/rep/hang":
            self.send_response(200)
            self.send_header("Content-Length", "12")
            self.send_header("X-Frame-Count", "2")
            self.end_headers()
            self.wfile.write(b"\x11\x11"); self.wfile.flush()
            time.sleep(60)
        else:
            self.send(404, b"{}")
class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True
S(("127.0.0.1", port), H).serve_forever()
' "$FR_PORT" "$1" "$2" &
  FK_PID=$!
  sleep 0.5
}
FR_URL="http://127.0.0.1:$FR_PORT"

say "j) fake server: good strip"
fake_rep_server /rep/good "$WORK/j1.rec"
run_cli j1 --url "$FR_URL" --min 1 --interval 1 --replay-after 1 --seconds 5 -v
stop_fake
n=$(count j1 ' REPLAY src=/rep/good w=4 h=3 frames=2 bytes=12 gray4=1$')
g=$(grep -c '^/rep/good ' "$WORK/j1.rec" || true)
[ "$n" -eq 1 ] && [ "$g" -eq 1 ] && ok "j: one strip, one download" \
  || { bad "j: $n REPLAY, $g downloads (want 1, 1)"; show j1; cat "$WORK/j1.rec"; }
if grep -q 'replay strips with Accept-Encoding: gzip' "$WORK/j1.err"; then
  grep -q '^/rep/good gzip$' "$WORK/j1.rec" && ok "j: asked for gzip (libcurl has libz)" \
    || { bad "j: libz reported but no Accept-Encoding: gzip sent"; cat "$WORK/j1.rec"; }
else
  grep -q '^/rep/good -$' "$WORK/j1.rec" && ok "j: no Accept-Encoding (libcurl without libz)" \
    || { bad "j: Accept-Encoding sent without libz"; cat "$WORK/j1.rec"; }
fi

say "j) fake server: X-Frame-Count 3 for 2 frames"
fake_rep_server /rep/count3 "$WORK/j2.rec"
run_cli j2 --url "$FR_URL" --min 1 --interval 1 --replay-after 1 --seconds 5
stop_fake
g=$(grep -c '^/rep/count3 ' "$WORK/j2.rec" || true)
grep -q ' REPERR 12 bytes, expected 18$' "$WORK/j2.out" && [ "$g" -eq 1 ] \
  && ok "j: REPERR, no second request" || { bad "j: want one REPERR and 1 request ($g)"; show j2; }
[ "$(count j2 ' REPLAY ')" -eq 0 ] || bad "j: wrong strip accepted"

say "j) fake server: no X-Frame-Count"
fake_rep_server /rep/nocount "$WORK/j3.rec"
run_cli j3 --url "$FR_URL" --min 1 --interval 1 --replay-after 1 --seconds 4
stop_fake
g=$(grep -c '^/rep/nocount ' "$WORK/j3.rec" || true)
grep -q ' REPERR no X-Frame-Count header$' "$WORK/j3.out" && [ "$g" -eq 1 ] \
  && ok "j: REPERR, no second request" || { bad "j: want one REPERR and 1 request ($g)"; show j3; }

say "j) fake server: strip hangs, page left"
fake_rep_server /rep/hang "$WORK/j4.rec"
run_cli j4 --url "$FR_URL" --min 1 --interval 1 --replay-after 1 --switch-after 3 other --seconds 6 -v
stop_fake
g=$(grep -c '^/rep/hang ' "$WORK/j4.rec" || true)
grep -q 'rep: /rep/hang cancelled after' "$WORK/j4.err" && [ "$g" -eq 1 ] \
  && [ "$(count j4 ' REPERR ')" -eq 0 ] && ok "j: cancelled, no error, no retry" \
  || { bad "j: want a cancel log, 1 request ($g), no REPERR"; show j4; grep 'rep:' "$WORK/j4.err"; }

echo
if [ "$FAILS" -eq 0 ]; then
  echo "integration: all checks passed ($HOSTCLI)"
  rm -rf "$WORK"
  exit 0
fi
echo "integration: $FAILS check(s) failed, logs in $WORK"
exit 1
