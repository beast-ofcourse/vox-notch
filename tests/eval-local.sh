#!/usr/bin/env bash
# Local-model benchmark: mouse-heavy and keyboard-heavy tasks against the GTK
# eval fixture. Reports accuracy, latency and repeat-run reliability.
set -euo pipefail

cd "$(dirname "$0")/.."
BUILD=build
APP="$BUILD/vox-notch"
FIXTURE="$BUILD/vox-eval-window"
CONF="${XDG_CONFIG_HOME:-$HOME/.config}/vox-notch"
RUNS="${RUNS:-3}"
TASK_TIMEOUT="${TASK_TIMEOUT:-60}"
PORT="${VOX_EVAL_PORT:-8080}"
EVAL_OUT="${EVAL_OUT:-$BUILD/eval-results.json}"
ONLY="${EVAL_TASKS:-}"

[ -n "${WAYLAND_DISPLAY:-}" ] || { echo "eval-local: WAYLAND_DISPLAY is required" >&2; exit 2; }
[ -w /dev/uinput ] || { echo "eval-local: /dev/uinput is not writable" >&2; exit 2; }
command -v python3 >/dev/null || { echo "eval-local: python3 is required" >&2; exit 2; }
case "$RUNS" in ''|*[!0-9]*|0) echo "eval-local: RUNS must be a positive integer" >&2; exit 2 ;; esac

if [ -r "$CONF/env" ]; then
    set -a
    . "$CONF/env"
    set +a
fi
if [ -r "$CONF/local.env" ]; then
    set -a
    . "$CONF/local.env"
    set +a
fi

SERVER_BIN="${VOX_LLAMA_SERVER:-}"
MODEL_PATH="${VOX_LLAMA_MODEL:-}"
MMPROJ="${VOX_LLAMA_MMPROJ:-}"
DEVICE="${VOX_LLAMA_DEVICE:-Vulkan0}"
NGL="${VOX_LLAMA_NGL:-99}"
MODEL="${KILO_MODEL:-lfm3-omni-2b}"

[ -x "$SERVER_BIN" ] || { echo "eval-local: llama-server not found: $SERVER_BIN" >&2; exit 2; }
[ -r "$MODEL_PATH" ] || { echo "eval-local: local model not found: $MODEL_PATH" >&2; exit 2; }

export KILO_BASE_URL="http://127.0.0.1:$PORT/v1"
export KILO_MODEL="$MODEL"
export KILO_STT_MODEL="$MODEL"
# Keep the model loaded across attempts; measure agent latency, not model load.
export VOX_LLAMA_SERVER=""
export KILO_MAX_STEPS="${KILO_MAX_STEPS:-8}"

cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD" --target vox-notch vox-eval-window -j"$(nproc)" >/dev/null

TMP="${TMPDIR:-/tmp}/vox-eval-$$"
mkdir -p "$TMP"
RESULTS="$TMP/results.tsv"
: >"$RESULTS"
SERVER_PID=""
FIX_PID=""
cleanup() {
    [ -n "$FIX_PID" ] && kill "$FIX_PID" 2>/dev/null || true
    [ -n "$SERVER_PID" ] && kill "$SERVER_PID" 2>/dev/null || true
}
trap cleanup EXIT

health() {
    curl -fsS --max-time 1 "http://127.0.0.1:$PORT/health" 2>/dev/null | grep -q '"ok"'
}

if health; then
    echo "using existing local server on port $PORT"
else
    args=("$SERVER_BIN" -m "$MODEL_PATH" --host 127.0.0.1 --port "$PORT"
          -c 4096 -np 1 --jinja --temp 0 --reasoning off -t 4 -tb 4)
    [ -n "$MMPROJ" ] && args+=(-mm "$MMPROJ")
    if [ "$DEVICE" = "none" ]; then
        args+=(-dev none -ngl 0)
    else
        args+=(-dev "$DEVICE" -ngl "$NGL")
    fi
    echo "starting local model: $MODEL"
    "${args[@]}" >"$TMP/llama-server.log" 2>&1 &
    SERVER_PID=$!
    for _ in $(seq 1 240); do
        health && break
        kill -0 "$SERVER_PID" 2>/dev/null || break
        sleep 0.5
    done
    if ! health; then
        echo "eval-local: llama-server failed to become ready" >&2
        tail -30 "$TMP/llama-server.log" >&2 || true
        exit 1
    fi
fi

check() {
    local kind="$1" want="$2" base="$3"
    case "$kind" in
        click_seq)
            local expected=() actual=()
            IFS=',' read -r -a expected <<<"$want"
            if [ -f "$base.click" ]; then mapfile -t actual <"$base.click"; fi
            [ "${#actual[@]}" -eq "${#expected[@]}" ] || return 1
            local i
            for i in "${!expected[@]}"; do
                [ "${actual[$i]}" = "${expected[$i]}" ] || return 1
            done ;;
        entry)
            [ "$(cat "$base.entry" 2>/dev/null || true)" = "$want" ] &&
                [ ! -f "$base.activate" ] && [ ! -f "$base.click" ] ;;
        entry_activate)
            [ "$(cat "$base.entry" 2>/dev/null || true)" = "$want" ] &&
                grep -qxF "$want" "$base.activate" 2>/dev/null && [ ! -f "$base.click" ] ;;
        shortcut)
            grep -qxF "$want" "$base.shortcut" 2>/dev/null &&
                [ ! -f "$base.activate" ] && [ ! -f "$base.click" ] &&
                [ ! -f "$base.entry" ] ;;
        entry_click)
            local text="${want%%,*}" label="${want#*,}"
            [ "$(cat "$base.entry" 2>/dev/null || true)" = "$text" ] &&
                [ ! -f "$base.activate" ] &&
                [ "$(wc -l <"$base.click" 2>/dev/null || echo 0)" -eq 1 ] &&
                grep -qxF "$label" "$base.click" 2>/dev/null ;;
        *)
            return 1 ;;
    esac
}

TASKS=(
    'mouse|click_alpha|Click the ALPHA button.|click_seq|ALPHA'
    'mouse|click_gamma|Click the GAMMA button.|click_seq|GAMMA'
    'mouse|click_two|Click the ALPHA button, then click the BETA button.|click_seq|ALPHA,BETA'
    'mouse|click_three|Click the GAMMA button, then the ALPHA button, then the BETA button.|click_seq|GAMMA,ALPHA,BETA'
    'mouse|click_submit|Click the SUBMIT button.|click_seq|SUBMIT'
    'keyboard|type_hello|Type hello world into the text field.|entry|hello world'
    'keyboard|type_symbols|Type Hello, World! 123 into the text field.|entry|Hello, World! 123'
    'keyboard|type_math_return|Type 12*8 and press Return.|entry_activate|12*8'
    'keyboard|type_sentence_return|Type open source and press Return.|entry_activate|open source'
    'keyboard|press_ctrl_s|Press Ctrl+S.|shortcut|ctrl+s'
    'mixed|type_then_submit|Type hello and click SUBMIT.|entry_click|hello,SUBMIT'
)

echo "model: $MODEL  runs per task: $RUNS  max steps: $KILO_MAX_STEPS"
for spec in "${TASKS[@]}"; do
    IFS='|' read -r group name task kind want <<<"$spec"
    if [ -n "$ONLY" ] && [[ ",$ONLY," != *",$name,"* ]]; then continue; fi
    for run in $(seq 1 "$RUNS"); do
        base="$TMP/${name}-${run}"
        rm -f "$base".*
        "$FIXTURE" "$base" >"$TMP/window.log" 2>&1 &
        FIX_PID=$!
        sleep 0.9

        log="$base.log"
        start_ms=$(date +%s%3N)
        rc=0
        timeout "$TASK_TIMEOUT" "$APP" --task "$task" --linger 20 >"$log" 2>&1 || rc=$?
        end_ms=$(date +%s%3N)
        wall_ms=$((end_ms - start_ms))

        error=""
        if [ "$rc" -eq 124 ]; then error="timeout"
        elif ! grep -q 'AGENT done' "$log"; then error="no-done"
        fi
        if ! grep -q 'SCREEN snapshot' "$log" || grep -q 'ERROR screen' "$log"; then
            error="${error:+$error,}screen"
        elif grep -q 'SCREEN snapshot lines=0' "$log"; then
            error="${error:+$error,}empty-ocr"
        fi
        if grep -q 'free limit reached' "$log"; then error="rate-limit"; fi

        if check "$kind" "$want" "$base" && grep -q 'AGENT done' "$log"; then ok=1; else ok=0; fi
        agent_ms=$(sed -n 's/.*AGENT done .*total_ms=\([0-9]*\).*/\1/p' "$log" | tail -1)
        [ -n "$agent_ms" ] || agent_ms=0
        snapshot_ms=$(sed -n 's/.*SCREEN snapshot .*ocr_ms=\([0-9]*\).*/\1/p' "$log" | head -1)
        [ -n "$snapshot_ms" ] || snapshot_ms=-1
        llm_ms=$(grep ' CHAT mode=' "$log" | sed -n 's/.* ms=\([0-9]*\).*/\1/p' | awk '{s+=$1} END {print s+0}')
        tools=$(grep -c ' TOOL ' "$log" || true)
        loops=$(sed -n 's/.* TOOL \([a-z_]*\) \(.*\)/\1 \2/p' "$log" | sort | uniq -d | wc -l)

        printf '%s\t%s\t%s\t%d\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
            "$group" "$name" "$run" "$ok" "$agent_ms" "$wall_ms" "$tools" "$loops" "$error" \
            "$snapshot_ms" "$llm_ms" >>"$RESULTS"
        printf '  [%s] %-22s run %d/%d  agent_ms=%s wall_ms=%s tools=%s%s\n' \
            "$([ "$ok" -eq 1 ] && echo PASS || echo FAIL)" "$name" "$run" "$RUNS" \
            "$agent_ms" "$wall_ms" "$tools" "$([ -n "$error" ] && echo " error=$error" || true)"
        if [ "$ok" -eq 0 ]; then
            echo "       task: $task"
            grep -E ' CHAT | TOOL | REPLY | ERROR ' "$log" | tail -8 || true
        fi

        kill "$FIX_PID" 2>/dev/null || true
        wait "$FIX_PID" 2>/dev/null || true
        FIX_PID=""
        sleep 0.1
    done
done

echo
python3 tests/eval_report.py --tsv "$RESULTS" --out "$EVAL_OUT" \
    --model "$MODEL" --runs "$RUNS" --max-steps "$KILO_MAX_STEPS"
echo "artifacts: $TMP"
