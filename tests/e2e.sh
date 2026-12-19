#!/usr/bin/env bash
# End-to-end tests for vox-notch. Local checks always run; desktop + gateway
# checks require KILO_E2E=1 and an idle KDE Plasma 6 Wayland session.
set -euo pipefail

cd "$(dirname "$0")/.."
BUILD=build
FIXTURES=tests/fixtures
TMP="${TMPDIR:-/tmp}/vox-notch-e2e"
mkdir -p "$TMP"
WINDOW_PID=""
LIVE_PID=""
cleanup() {
    [ -n "$WINDOW_PID" ] && kill "$WINDOW_PID" 2>/dev/null || true
    [ -n "$LIVE_PID" ] && kill "$LIVE_PID" 2>/dev/null || true
    pkill -x kcalc 2>/dev/null || true
}
trap cleanup EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
ok() { echo "ok   $*"; }

echo "== build"
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD" -j"$(nproc)" >/dev/null
ok "built vox-notch, vox-selftest, vox-test-window"

echo "== unit: vox-selftest"
"$BUILD/vox-selftest" >"$TMP/selftest.log"
grep -q "SELFTEST PASSED" "$TMP/selftest.log" || { cat "$TMP/selftest.log"; fail "selftest"; }
ok "selftest passed"

echo "== local: VAD on speech fixture"
VAD_OUT=$("$BUILD/vox-notch" --vad "$FIXTURES/open_calculator.wav")
echo "$VAD_OUT" | grep -q "SEGMENTS 1" || fail "expected one VAD segment, got: $VAD_OUT"
ok "single utterance detected ($(echo "$VAD_OUT" | grep SEGMENT | head -1))"

if [ "${KILO_E2E:-0}" != "1" ]; then
    echo "SKIP desktop/gateway E2E (set KILO_E2E=1 to run; uses real mouse/keyboard and free gateway quota)"
    exit 0
fi

[ -n "${WAYLAND_DISPLAY:-}" ] || fail "WAYLAND_DISPLAY is not set"
[ -w /dev/uinput ] || fail "/dev/uinput is not writable"
command -v paplay >/dev/null || fail "paplay is required for the live test"

echo "== e2e: voice launch calculator"
pkill -x kcalc 2>/dev/null || true
sleep 0.3
"$BUILD/vox-notch" --once "$FIXTURES/open_calculator.wav" --linger 200 >"$TMP/launch.log" 2>&1 || true
cat "$TMP/launch.log" | grep -E 'CHAT|TOOL |REPLY|AGENT done' || true
grep -q 'TOOL launch' "$TMP/launch.log" || fail "model did not call launch"
grep -q 'free limit reached' "$TMP/launch.log" && fail "gateway free limit reached"
pgrep -x kcalc >/dev/null || fail "KCalc process not found"
ok "calculator launched via voice; reply: $(grep ' REPLY ' "$TMP/launch.log" | sed 's/.* REPLY //')"
pkill -x kcalc 2>/dev/null || true

echo "== e2e: voice OCR click_text"
MARKER="$TMP/ocr-clicked"
rm -f "$MARKER"
"$BUILD/vox-test-window" "$MARKER" >/dev/null 2>&1 &
WINDOW_PID=$!
sleep 1.2
"$BUILD/vox-notch" --once "$FIXTURES/click_press_me.wav" --linger 200 >"$TMP/click.log" 2>&1 || true
cat "$TMP/click.log" | grep -E 'CHAT|TOOL |REPLY|OCR|AGENT done' || true
grep -q 'free limit reached' "$TMP/click.log" && fail "gateway free limit reached"
grep -q 'TOOL_RESULT click_text.*ok: clicked' "$TMP/click.log" || fail "click_text did not click matched text"
[ -f "$MARKER" ] || fail "fixture button was not clicked (marker missing)"
ok "OCR found text and clicked the button (marker written)"
kill "$WINDOW_PID" 2>/dev/null || true
WINDOW_PID=""

echo "== e2e: multi-step text task (calculator arithmetic)"
pkill -x kcalc 2>/dev/null || true
sleep 0.3
"$BUILD/vox-notch" --task "Open calculator and calculate 12 times 8." --linger 200 >"$TMP/calc.log" 2>&1 || true
cat "$TMP/calc.log" | grep -E 'CHAT|TOOL |REPLY|AGENT done' || true
grep -q 'free limit reached' "$TMP/calc.log" && fail "gateway free limit reached"
grep -q 'TOOL launch' "$TMP/calc.log" || fail "launch not called"
grep -q 'TOOL type' "$TMP/calc.log" || fail "type not called"
pgrep -x kcalc >/dev/null || fail "KCalc not running after multi-step task"
ok "launch + type + done executed; reply: $(grep ' REPLY ' "$TMP/calc.log" | sed 's/.* REPLY //')"
pkill -x kcalc 2>/dev/null || true

echo "== e2e: continuous live listening while a task runs (queued next utterance)"
SINK="kilo_e2e_$$"
MODULE=$(pactl load-module module-null-sink "sink_name=$SINK" 2>/dev/null) || fail "could not load null sink"
cleanup_sink() { pactl unload-module "$MODULE" 2>/dev/null || true; }
trap 'cleanup_sink; cleanup' EXIT
sleep 0.3
PULSE_SOURCE="$SINK.monitor" "$BUILD/vox-notch" >"$TMP/live.log" 2>&1 &
LIVE_PID=$!
sleep 1.5
# Speak the second request while the first task is still running: capture must
# keep listening, and the queued task must start right after the first finishes.
paplay -d "$SINK" "$FIXTURES/open_calculator.wav"
sleep 0.1
paplay -d "$SINK" "$FIXTURES/qa_math.wav"
# Wait up to 20 s for two completed tasks in the live log.
for _ in $(seq 1 40); do
    [ "$(grep -c 'AGENT done' "$TMP/live.log" || true)" -ge 2 ] && break
    sleep 0.5
done
kill "$LIVE_PID" 2>/dev/null || true
LIVE_PID=""
grep -E 'VAD speech_start|VAD speech_end|CHAT|TOOL |REPLY|AGENT done|AGENT start|LISTEN ready|CAPTURE ready' "$TMP/live.log" || true
grep -q 'free limit reached' "$TMP/live.log" && fail "gateway free limit reached"
[ "$(grep -c 'VAD speech_end' "$TMP/live.log" || true)" -ge 2 ] || fail "live loop did not detect two utterances"
[ "$(grep -c 'AGENT done' "$TMP/live.log" || true)" -ge 2 ] || fail "live loop did not complete two tasks"
awk '
    /VAD speech_end/ { se++; if (se == 2) se2 = NR }
    /AGENT done/ { ad++; if (ad == 1) ad1 = NR }
    /AGENT start mode=audio/ { as++; if (as == 2) as2 = NR }
    END { exit !(se2 && ad1 && as2 && se2 < ad1 && as2 > ad1) }
' "$TMP/live.log" || fail "second utterance was not captured mid-task and run after the first task"
ok "capture stayed live during the first task and ran the queued second task right after"
cleanup_sink
pkill -x kcalc 2>/dev/null || true

echo "ALL E2E TESTS PASSED"
