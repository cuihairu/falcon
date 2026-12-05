#!/bin/bash
# DOC-GIF: config-switch effect pipeline.
# For each "visible effect" settings switch: preseed Falcon.conf off/on,
# launch the real falcon-desktop under bare Xvfb, drive the scene, capture
# frames, assert the frames actually differ (regression gate -- a switch
# that stops changing the UI fails here), assemble animated GIFs into
# docs/public/config-effects/.
#
# Rerunnable: each scene is independent; failures list at the end, exit 1
# if any scene failed or any diff-assert passed vacuously.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$ROOT/build-desktop/bin/falcon-desktop
OUT=$ROOT/docs/public/config-effects
WORK=$ROOT/.tmp-build/falcon-config-effects
DISPLAY_NUM=${CE_DISPLAY:-98}
PORT=${CE_PORT:-9802}
W=1400; H=1000

mkdir -p "$OUT" "$WORK/srv"
cd "$WORK/srv" || exit 1
# Throttled fixture server: slow.bin crawls at ~250KB/s forever (a real
# sparse file at localhost speed would allocate the destination at GB/s
# and blow the disk quota mid-pipeline); ok.bin is instant. Falcon's
# segment downloader sends Range requests -- without 206 support every
# slow task lands in the failed state (observed in the first run), and
# ThreadingHTTPServer is needed for the 4-concurrent scene.
python3 - "$PORT" &> "$WORK/httpd.log" <<'EOF' &
import sys, time
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
PORT = int(sys.argv[1])
SIZE = 107374182400
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def _headers(self, start, length):
        if start or self.headers.get("Range"):
            self.send_response(206)
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, start + length - 1, SIZE))
        else:
            self.send_response(200)
        self.send_header("Content-Length", str(length))
        self.end_headers()
    def do_HEAD(self):
        self._headers(0, SIZE)
    def do_GET(self):
        if self.path == "/ok.bin":
            b = b"payload\n"
            self.send_response(200)
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)
            return
        start, length = 0, SIZE
        rng = self.headers.get("Range")
        if rng and rng.startswith("bytes="):
            a, _, b = rng[6:].split(",")[0].partition("-")
            start = int(a) if a else 0
            if b:
                length = min(int(b), SIZE - 1) - start + 1
            else:
                length = SIZE - start
        self._headers(start, length)
        chunk = b"\0" * 4096   # content is uniform zeros: seek is a no-op
        remaining = length
        while remaining > 0:
            n = min(len(chunk), remaining)
            try:
                self.wfile.write(chunk[:n])
                self.wfile.flush()
            except Exception:
                break
            remaining -= n
            time.sleep(0.016)   # ~250KB/s
    def log_message(self, *a):
        pass
srv = ThreadingHTTPServer(("127.0.0.1", PORT), H)
srv.daemon_threads = True
srv.serve_forever()
EOF
HTTPD=$!
sleep 1

Xvfb :$DISPLAY_NUM -screen 0 ${W}x${H}x24 -nolisten tcp &> "$WORK/xvfb.log" &
XVFB=$!
sleep 2
export DISPLAY=:$DISPLAY_NUM

# --- window discovery: xdotool search only sees a 1x1 ghost under bare
# Xvfb; xwininfo -tree sees everything. Filter by title + min size.
win_id() {  # win_id <title-substr> <min-w>
  xwininfo -root -tree | awk -v t="$1" 'index($0, t) {print $1}' | while read -r w; do
    eval "$(xdotool getwindowgeometry --shell "$w")"
    [ "${WIDTH:-0}" -ge "$2" ] && { echo "$w"; break; }
  done
}
main_wid() { win_id '"Falcon"' 1000; }

click_win() {  # <title-substr> <min-w> <fx> <fy>
  local wid; wid=$(win_id "$1" "$2")
  [ -n "$wid" ] || { echo "CLICK-MISS $1"; return 1; }
  eval "$(xdotool getwindowgeometry --shell "$wid")"
  xdotool mousemove $((X + WIDTH * $3 / 100)) $((Y + HEIGHT * $4 / 100)) click 1
}
click_main() { click_win '"Falcon"' 1000 "$1" "$2"; }

shot_root() { import -window root "$1"; }
shot_main() {
  local wid; wid=$(main_wid)
  [ -n "$wid" ] || { echo "SHOT-MISS main"; return 1; }
  import -window "$wid" "$1"
}

PASSED=0; FAILED=0; FAILED_LIST=""

# launch_app <conf-key=value ...>  -- isolated HOME, wait for main window.
# Appends a 64KB/s global cap unless CAP=0 (scene 8 off-frame) -- keeps
# every download tiny regardless of scene duration.
CAP=64
launch_app() {
  CE_HOME=$WORK/home-$RUN_TAG
  rm -rf "$CE_HOME"; mkdir -p "$CE_HOME/.config/FalconTeam" "$CE_HOME/Downloads"
  { printf '[desktop]\n'; for kv in "$@"; do printf '%s\n' "$kv"; done
    [ "$CAP" != 0 ] && printf 'global_speed_limit_kb=64\n'; } \
    > "$CE_HOME/.config/FalconTeam/Falcon.conf"
  HOME="$CE_HOME" XDG_CONFIG_HOME="$CE_HOME/.config" "$BIN" &> "$WORK/app-$RUN_TAG.log" &
  APP_PID=$!
  for i in $(seq 1 20); do
    sleep 1; [ -n "$(main_wid)" ] && break
  done
  [ -n "$(main_wid)" ] || { echo "no main window ($RUN_TAG)"; return 1; }
  sleep 2
}

quit_app() {
  kill $APP_PID 2>/dev/null; wait $APP_PID 2>/dev/null; APP_PID=""
  rm -rf "$CE_HOME"   # reclaim downloaded bytes now
}

# add_task <url>  -- header + button -> dialog prefilled-less -> type -> ok
add_task() {
  click_main 94 14 || return 1; sleep 2
  click_win '添加下载任务' 300 50 25 || return 1
  xdotool type --delay 20 "$1"; sleep 1
  click_win '添加下载任务' 300 89 96 || return 1; sleep 2
}

# assert_diff <a.png> <b.png> <label> [ymin] [minrows] -- regression gate:
# the switch must change the captured frame. Exact-pixel row compare,
# skipping ymin top rows (demo clock in the title bar ticks between any
# two captures -- without the crop it both pollutes and vacuously passes
# localized diffs).
assert_diff() {
  local a=$1 b=$2 label=$3 ymin=${4:-60} minrows=${5:-50} n
  n=$(python3 - "$a" "$b" "$ymin" <<'EOF'
import struct, sys, zlib
def load(p):
    d = open(p, "rb").read(); pos, idat = 8, b""
    while pos < len(d):
        ln, t = struct.unpack(">I4s", d[pos:pos+8]); c = d[pos+8:pos+8+ln]
        if t == b"IHDR": w, h = struct.unpack(">II", c[:8])
        elif t == b"IDAT": idat += c
        elif t == b"IEND": break
        pos += 12 + ln
    raw = zlib.decompress(idat); st = w*3; rows, prev = [], bytearray(st); pos = 0
    for _ in range(h):
        f = raw[pos]; pos += 1; line = bytearray(raw[pos:pos+st]); pos += st
        if f == 1:
            for i in range(3, st): line[i] = (line[i]+line[i-3]) & 255
        elif f == 2:
            for i in range(st): line[i] = (line[i]+prev[i]) & 255
        elif f == 3:
            for i in range(st):
                a = line[i-3] if i >= 3 else 0; line[i] = (line[i]+((a+prev[i])>>1)) & 255
        elif f == 4:
            for i in range(st):
                a = line[i-3] if i >= 3 else 0; b = prev[i]; c = prev[i-3] if i >= 3 else 0
                p = a+b-c; pa, pb, pc = abs(p-a), abs(p-b), abs(p-c)
                line[i] = (line[i]+(a if (pa<=pb and pa<=pc) else (b if pb<=pc else c))) & 255
        rows.append(bytes(line)); prev = line
    return rows
ra, rb = load(sys.argv[1]), load(sys.argv[2])
ymin = int(sys.argv[3])
diff = sum(1 for i, (x, y) in enumerate(zip(ra, rb)) if i >= ymin and x != y)
print(diff)
EOF
)
  if [ "${n:-0}" -gt "$minrows" ]; then
    echo "  diff-ok $label: $n rows differ"; PASSED=$((PASSED+1))
  else
    echo "  DIFF-FAIL $label: only ${n:-0} rows differ (switch has no visible effect?)"; FAILED=$((FAILED+1)); FAILED_LIST="$FAILED_LIST $label"
  fi
}

# make_gif <out.gif> <delay-cs> <frames...>
make_gif() {
  local out=$1 delay=$2; shift 2
  convert -delay "$delay" -loop 0 "$@" -layers optimize "$out"
}

SLOW=http://127.0.0.1:$PORT/slow.bin

# ============ scene 1: task_display_style (grid <-> table) ============
run_tag() { RUN_TAG=$1; }
RUN_TAG=t1a; launch_app "task_display_style=grid" || exit 1
add_task "$SLOW" || true; sleep 2
shot_main "$WORK/style-grid.png"; quit_app
RUN_TAG=t1b; launch_app "task_display_style=table" || exit 1
add_task "$SLOW" || true; sleep 2
shot_main "$WORK/style-table.png"; quit_app
assert_diff "$WORK/style-grid.png" "$WORK/style-table.png" "task-display-style"
make_gif "$OUT/task-display-style.gif" 150 "$WORK/style-grid.png" "$WORK/style-table.png"

# ============ scene 2: float_widget_enabled (root shot: float window) =
RUN_TAG=t2a; launch_app "float_widget_enabled=false" || exit 1
add_task "$SLOW" || true; sleep 3
shot_root "$WORK/float-off.png"; quit_app
RUN_TAG=t2b; launch_app "float_widget_enabled=true" || exit 1
add_task "$SLOW" || true; sleep 3
shot_root "$WORK/float-on.png"; quit_app
assert_diff "$WORK/float-off.png" "$WORK/float-on.png" "float-widget"
make_gif "$OUT/float-speed-window.gif" 150 "$WORK/float-off.png" "$WORK/float-on.png"

# ============ scene 3: float content switches (both sub-toggles) ======
RUN_TAG=t3a; launch_app "float_widget_enabled=true" "float_show_active_tasks=false" "float_show_total_progress=false" || exit 1
add_task "$SLOW" || true; sleep 3
shot_root "$WORK/floatcontent-off.png"; quit_app
RUN_TAG=t3b; launch_app "float_widget_enabled=true" "float_show_active_tasks=true" "float_show_total_progress=true" || exit 1
add_task "$SLOW" || true; sleep 3
shot_root "$WORK/floatcontent-on.png"; quit_app
assert_diff "$WORK/floatcontent-off.png" "$WORK/floatcontent-on.png" "float-content"
make_gif "$OUT/float-content-switches.gif" 150 "$WORK/floatcontent-off.png" "$WORK/floatcontent-on.png"

# ============ scene 4: theme_mode (light <-> dark) ====================
RUN_TAG=t4a; launch_app "theme_family=warm" "theme_mode=light" || exit 1
add_task "$SLOW" || true; sleep 2
shot_main "$WORK/theme-light.png"; quit_app
RUN_TAG=t4b; launch_app "theme_family=warm" "theme_mode=dark" || exit 1
add_task "$SLOW" || true; sleep 2
shot_main "$WORK/theme-dark.png"; quit_app
assert_diff "$WORK/theme-light.png" "$WORK/theme-dark.png" "theme-mode"
make_gif "$OUT/theme-mode.gif" 150 "$WORK/theme-light.png" "$WORK/theme-dark.png"

# ============ scene 5: theme_family (3-frame cycle) ===================
RUN_TAG=t5a; launch_app "theme_family=warm" "theme_mode=light" || exit 1
add_task "$SLOW" || true; sleep 2
shot_main "$WORK/fam-warm.png"; quit_app
RUN_TAG=t5b; launch_app "theme_family=cold" "theme_mode=light" || exit 1
add_task "$SLOW" || true; sleep 2
shot_main "$WORK/fam-cold.png"; quit_app
RUN_TAG=t5c; launch_app "theme_family=graphite" "theme_mode=light" || exit 1
add_task "$SLOW" || true; sleep 2
shot_main "$WORK/fam-graphite.png"; quit_app
assert_diff "$WORK/fam-warm.png" "$WORK/fam-cold.png" "theme-family-warm-cold"
assert_diff "$WORK/fam-cold.png" "$WORK/fam-graphite.png" "theme-family-cold-graphite"
make_gif "$OUT/theme-family.gif" 150 "$WORK/fam-warm.png" "$WORK/fam-cold.png" "$WORK/fam-graphite.png"

# ============ scene 6: clipboard_monitoring_enabled ===================
# The monitor snapshots the clipboard at start() as the dedupe baseline:
# only NEW copies pop the dialog. So the on-run must pre-set a neutral
# placeholder BEFORE launch (becomes the baseline), then copy the URL.
RUN_TAG=t6a; launch_app "clipboard_monitoring_enabled=false" || exit 1
printf '%s\n' "$SLOW" | xclip -selection clipboard -i 2>/dev/null
sleep 4
shot_root "$WORK/clip-off.png"; quit_app
printf 'clipboard placeholder before start\n' | xclip -selection clipboard -i 2>/dev/null
RUN_TAG=t6b; launch_app "clipboard_monitoring_enabled=true" || exit 1
printf '%s\n' "$SLOW" | xclip -selection clipboard -i 2>/dev/null
sleep 4
shot_root "$WORK/clip-on.png"; quit_app
assert_diff "$WORK/clip-off.png" "$WORK/clip-on.png" "clipboard-monitor"
make_gif "$OUT/clipboard-monitor.gif" 150 "$WORK/clip-off.png" "$WORK/clip-on.png"

# ============ scene 7: max_concurrent_downloads (OBSERVATIONAL ONLY) ===
# NOT published as a config-effect GIF: with the in-process backend the
# concurrency slot gate does not hold -- max=1 vs max=3 both show all 4
# tasks 下载中, only the per-task bandwidth split follows the slots
# (global/slots: 64/1=64KB/s vs 64/3=21.4KB/s, exact match). Publishing
# this pair would document concurrency limiting that is not actually
# enforced. Frames kept + diff printed for the engine-side investigation
# (worker_loop active_count_ gate vs the desktop in-process path).
four_tasks() {
  add_task "$SLOW" || true; add_task "$SLOW" || true
  add_task "$SLOW" || true; add_task "$SLOW" || true
  sleep 3
}
RUN_TAG=t7a; launch_app "max_concurrent_downloads=1" || exit 1
four_tasks
shot_main "$WORK/conc1.png"; quit_app
RUN_TAG=t7b; launch_app "max_concurrent_downloads=3" || exit 1
four_tasks
shot_main "$WORK/conc3.png"; quit_app
echo "  observe max-concurrent-downloads: frames kept, GIF suppressed (slot gate not enforced -- see todo)"
assert_diff "$WORK/conc1.png" "$WORK/conc3.png" "max-concurrent-downloads(observational)" 60 1

# ============ scene 8: global_speed_limit_kb (live capped speed) ======
RUN_TAG=t8a; CAP=0; launch_app "global_speed_limit_kb=0" || exit 1
add_task "$SLOW" || true; sleep 6
shot_main "$WORK/speed-off.png"; quit_app
RUN_TAG=t8b; CAP=64; launch_app || exit 1   # 64 cap appended by launch_app
add_task "$SLOW" || true; sleep 6
shot_main "$WORK/speed-on.png"; quit_app
assert_diff "$WORK/speed-off.png" "$WORK/speed-on.png" "global-speed-limit" 60 25
make_gif "$OUT/global-speed-limit.gif" 150 "$WORK/speed-off.png" "$WORK/speed-on.png"

kill $HTTPD $XVFB 2>/dev/null
echo "=================================="
echo "asserts passed: $PASSED, failed: $FAILED${FAILED_LIST:+ ($FAILED_LIST )}"
ls -la "$OUT"/*.gif 2>/dev/null
[ "$FAILED" -eq 0 ]
