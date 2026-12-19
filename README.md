# VoxNotch

**Voice-driven computer use for KDE Plasma 6 on Wayland — minimal, fast, C++20.**

VoxNotch listens continuously — even while it is still carrying out a task —
sends each spoken request directly to an audio-capable model, performs real
mouse and keyboard actions, and shows the reply in a top-center notch overlay.
Anything spoken mid-task is queued and runs right after the current task.

- **Fast:** ~2 s from end of speech to a completed action for common
  tasks; simple tasks finish in a single model round trip. One persistent
  HTTP connection, SSE tool-call streaming (actions start as soon as their
  JSON arguments arrive), and an OCR snapshot captured while you speak keep
  the path tight.
- **Screen-aware first:** every request carries a fresh on-device OCR snapshot
  of the visible screen, captured before the model plans, so it knows what is
  open and can pick visible labels directly.
- **Always listening:** capture never stops for a task; speech heard while a
  task runs is queued and executed next, with no restart gap.
- **Voice → text:** the utterance is transcribed first, then planned by the
  same text agent the eval covers (falls back to sending audio directly if
  transcription fails).
- **Visible:** the cursor animates across the screen before every click; typing
  and shortcuts use real `/dev/uinput` devices.
- **Three backends:** Kilo (cloud), Local (on-device `llama-server`), and
  optional **Needle** — a fully local Cactus engine with Whistle STT and
  Needle 3 tool calling: ~300–350 ms planner p50, no network, no
  `llama-server`. Kilo and Local are unchanged.
- **Local vision:** screen capture and OCR always stay on-device; for
  Kilo/Local only the utterance audio and OCR text are sent, never
  screenshots. Needle keeps everything on-device.
- **Minimal:** one C++20 binary, vendored JSON header, and dependencies that
  ship with a KDE Plasma desktop (plus `clang++` for the optional Needle
  build).

## Requirements

- Fedora/KDE Plasma 6 Wayland session (`KWin` ScreenShot2 D-Bus API)
- C++20 compiler, CMake ≥ 3.16, `pkg-config`
- `gtk4` development files and the `gtk4-layer-shell` runtime library
- `gio-2.0` development files
- `libcurl` runtime, `ffmpeg`, `tesseract`, `parecord`, `paplay`, `gtk-launch`,
  `xdg-open`, `wl-copy`, `kdialog`
- `/dev/uinput` writable by the user (granted by `systemd-logind` on an active
  local seat)
- Optional Needle backend: `clang++`, `rpm2cpio`, `cpio`, and ~52 MB for the
  weights; fetched per-user with `scripts/fetch-cactus.sh` (no root)

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Artifacts: `build/vox-notch`, `build/vox-selftest`, `build/vox-test-window`,
`build/vox-eval-window`, `build/vox-needle-test`, and (when Cactus artifacts
are present) `build/vox-needle-matrix`.

### Optional Needle backend

```bash
./scripts/fetch-cactus.sh        # engine + user-local libc++ + Needle 3/Whistle weights
./scripts/install-user.sh        # or cmake -S . -B build && cmake --build build -j
```

`fetch-cactus.sh` verifies pinned SHA-256 checksums and extracts the pinned
libc++ headers/runtime from Fedora RPMs under `third_party/cactus/` without
root. Reconfigure in a clean `build/` directory after fetching so CMake picks
`clang++` and libc++ for the Needle target. `--engine-only` and
`--models-only` are supported.

## Install

```bash
./scripts/install-user.sh
```

Installs for the current user without root and adds **VoxNotch** and **Stop
VoxNotch** to the KDE app launcher. Autostart at login is **off** by default
(enable with `--autostart`; rerun without it to disable).

- Launch from the app launcher or run `vox-notch`; pick **1. Kilo (cloud,
  fast)**, **2. Local (on-device)**, or **3. Needle (on-device, extreme
  speed)** in the dialog (Cancel starts nothing). Stop with the **Stop
  VoxNotch** launcher entry or `vox-notch-stop`.
- The notch shows `● LISTENING` when ready. Example requests: "Open
  calculator", "What is two plus two?", "Type hello world into the terminal",
  "Click the button that says PRESS ME".
- Settings:
  - `~/.config/vox-notch/env` — shared options (`KILO_API_KEY`,
    `KILO_MAX_STEPS`, `KILO_TIMEOUT_S`).
  - `~/.config/vox-notch/kilo.env` — gateway URL and model.
  - `~/.config/vox-notch/local.env` — local `llama-server` and model paths.
  - `~/.config/vox-notch/needle.env` — optional Needle settings
    (`VOX_NEEDLE_DIR`, confidence, threads).

  Restart VoxNotch after editing.
- If `VOX_LLAMA_SERVER` is set in `local.env`, choosing Local starts
  `llama-server` with the optimized settings and stopping VoxNotch (or a
  crash) kills the server. Login autostart uses Kilo without a dialog.
- Logs: `~/.local/state/vox-notch/vox-notch.log`.
- Session records: every run writes JSONL (task/transcript, STT and planner
  timings, confidence, tool calls/results, refusals, replies) under
  `sessions/` in this repo. That directory is gitignored. Review them with
  `python3 scripts/analyze-sessions.py --json-out sessions/report.json`.
  Set `VOX_SESSION_DIR` to record elsewhere.
- If the notch never reacts, make sure the correct input device is the default
  in KDE System Settings → Sound.

## Usage

```bash
./build/vox-notch                # continuous voice listening
./build/vox-notch --task "Open calculator and calculate 12 times 8."
./build/vox-notch --once tests/fixtures/open_calculator.wav
./build/vox-notch --wavs a.wav,b.wav
./build/vox-notch --stt tests/fixtures/qa_math.wav
./build/vox-notch --plan "click ALPHA"
./build/vox-notch --needle-stt tests/fixtures/open_calculator.wav
./build/vox-notch --needle-bench tests/fixtures/open_calculator.wav
./build/vox-notch --vad tests/fixtures/qa_math.wav
./build/vox-notch --ocr
```

| Option | Description |
| --- | --- |
| `--task <text>` | Run one text task and exit |
| `--once <wav>` | Run one utterance WAV through VAD and the agent |
| `--realtime` | With `--once`: replay the WAV at real time to measure voice latency |
| `--wavs <a,b>` | Replay several WAV utterances |
| `--stt <wav>` | Transcribe a WAV via the gateway |
| `--plan <text>` | Print the Needle planner JSON for one transcript (no actions) |
| `--needle-stt <wav>` | Transcribe a WAV with the local Needle engine |
| `--needle-bench [wav]` | Benchmark Needle load / STT / planner latencies |
| `--vad <wav>` | Print VAD segments |
| `--ocr` | Print OCR text lines and coordinates |
| `--linger <ms>` | Keep the overlay visible after a reply (default 600) |

Only one live listener runs at a time; a second launch exits without starting
another backend.

To skip the dialog, for example when scripting, set `VOX_BACKEND=kilo`,
`VOX_BACKEND=local`, or `VOX_BACKEND=needle`:

```bash
VOX_BACKEND=local vox-notch --task "What is 2 + 2?"
VOX_BACKEND=needle vox-notch --task "Click ALPHA"
```

## Configuration

| Variable | Default | Purpose |
| --- | --- | --- |
| `KILO_API_KEY` | unset | Optional; raises anonymous free-tier limits |
| `KILO_MODEL` | `nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free` | Audio + tool-calling model |
| `KILO_BASE_URL` | `https://ai-gateway.kilo.ai/api/v1` | OpenAI-compatible base URL |
| `KILO_STT_MODEL` | `KILO_MODEL` | Model used by `--stt` |
| `KILO_MAX_STEPS` | `6` | Maximum model round trips per task |
| `KILO_TIMEOUT_S` | unset | Optional request timeout; unset waits indefinitely |
| `PULSE_SOURCE` | system default | Capture source override (used in tests) |
| `VOX_LLAMA_SERVER` | unset | Path to `llama-server`; enables the managed local backend |
| `VOX_LLAMA_MODEL` | — | Local GGUF model path (required with `VOX_LLAMA_SERVER`) |
| `VOX_LLAMA_MMPROJ` | unset | Local multimodal projector GGUF |
| `VOX_LLAMA_DEVICE` | `Vulkan0` | Local compute device (`none` = CPU) |
| `VOX_LLAMA_NGL` | `99` | GPU layers offloaded to the local device |
| `VOX_LLAMA_PORT` | `8080` | Local server port |
| `VOX_LLAMA_LOG` | `~/.local/state/vox-notch/llama-server.log` | Local server log |
| `VOX_WARMUP` | `1` | Prefill the static prompt prefix into the local KV cache at startup (`0` disables) |
| `VOX_BACKEND` | ask in dialog | Install launcher only: `kilo`, `local`, or `needle` skips the dialog (autostart uses `kilo`) |
| `VOX_SESSION_DIR` | `<repo>/sessions` | JSONL session log directory (falls back to `$XDG_STATE_HOME/vox-notch/sessions`) |
| `VOX_NEEDLE_DIR` | `$XDG_DATA_HOME/vox-notch/models` | Directory containing `needle3.cact` and `whistle.cact` |
| `VOX_NEEDLE_CONF` | `0.5` | Minimum confidence for non-triggered Needle calls |
| `VOX_NEEDLE_THREADS` | `4` | Cactus CPU threads |
| `VOX_NEEDLE_LANG` | `en` | Whistle language |
| `VOX_NEEDLE_MAX_TOKENS` | `256` | Planner decode cap |
| `VOX_NEEDLE_DEBUG` | `0` | Log raw engine JSON per turn |
| `VOX_NEEDLE_BENCH_N` | `20` | `--needle-bench` iteration count |

The installed launcher loads shared `env`, then `kilo.env`, `local.env`, or
`needle.env`; profile values override shared ones. `VOX_BACKEND=kilo`,
`VOX_BACKEND=local`, or `VOX_BACKEND=needle` skips the launch dialog; CLI
options such as `--task` skip it too and use only shared `env` unless
`VOX_BACKEND` is set. With Local
selected, `KILO_BASE_URL` points to the local server and VoxNotch starts `llama-server` with
`-c 4096 --jinja --temp 0 --reasoning off -t 4 -tb 4 -dev Vulkan0 -ngl 99`,
shows `LOADING MODEL…` in the notch while it loads, and kills it when the
app stops or crashes.

Logs go to stderr with millisecond timestamps (`+ 1527ms TOOL launch ...`).

## How it works

- **Ears:** `parecord` streams 16 kHz mono PCM in 20 ms frames to a dedicated
  capture thread; an energy VAD with adaptive noise floor and speech-level
  endpointing segments utterances (background chatter is trimmed, not
  allowed to hold the microphone open)
  and pushes them into a small FIFO while a worker thread runs tasks one by
  one. Speech during a task is kept and runs immediately after the current one.
- **Brain:** each request carries the OCR screen snapshot alongside the task
  text (voice utterances are transcribed first; failed transcription falls
  back to sending the audio), plus the tool
  schema and `reasoning: {enabled: false}` over one reusable HTTP connection.
  Responses stream as SSE; each tool call executes as soon as its arguments
  complete, so actions overlap the rest of the model reply. Actions and the
  final `done(reply)` are normally batched into one reply.
- **Hands:** a virtual pointer and keyboard on `/dev/uinput`; clicks animate
  the cursor smoothly to target coordinates.
- **Eyes:** KWin ScreenShot2 returns raw RGBA in ~20 ms; OCR runs via `ffmpeg`
  and `tesseract --psm 6`. The snapshot is prefetched as soon as you start
  speaking and attached to the first request; later rounds prefetch again
  while the model thinks.
- **Face:** a GTK4 + `gtk4-layer-shell` overlay pill on the top-center overlay
  layer that never takes keyboard focus and is masked out of OCR.
- **Needle:** one in-process Cactus engine runs Whistle STT on the utterance,
  normalizes the transcript (quoting typed literals), then plans with Needle 3
  over five tools (`open_app`, `press_key`, `type_text`, `click`, `annotate`)
  with regex triggers and confidence/grounding gating. Every call resolves
  against OCR/coordinates/keys before any side effect. No network and no
  `llama-server`. See [docs/SPEC-NEEDLE.md](docs/SPEC-NEEDLE.md).

## Tests

```bash
./build/vox-selftest
./build/vox-needle-test
VOX_NEEDLE_DIR="${VOX_NEEDLE_DIR:-$HOME/.local/share/vox-notch/models}" ./build/vox-needle-matrix
./tests/e2e.sh
```

`tests/e2e.sh` runs local checks by default. The full desktop and gateway E2E
tests open KCalc, create a fixture window, send real input, and play a second
request while the first task is still running to verify continuous listening
and queued execution:

```bash
KILO_E2E=1 ./tests/e2e.sh
```

## Evaluation

`tests/eval-local.sh` benchmarks the local model end-to-end on a controlled
fullscreen GTK fixture (`tests/eval-window.cpp`) with real mouse and keyboard
input. It needs an idle KDE Plasma 6 Wayland session, `/dev/uinput`, and the
local model configured in `~/.config/vox-notch/local.env`; `python3` is used
for the summary. The script starts `llama-server` if port 8080 has none, keeps
it loaded across tasks, and kills only the server it started.

```bash
./tests/eval-local.sh                    # 3 runs per task
RUNS=5 ./tests/eval-local.sh             # more repeats for reliability
EVAL_TASKS=click_three,type_math_return RUNS=1 ./tests/eval-local.sh
```

- **Suites:** mouse (5 tasks: single clicks, ordered two- and three-click
  sequences, SUBMIT), keyboard (5: typing, symbols, typing + Return, Ctrl+S),
  and mixed (type + click SUBMIT). Success checks are strict: missing actions,
  extra clicks, or extra Return/typing fail.
- **Metrics:** accuracy (pass rate per task/group), speed (median and p95
  agent latency; snapshot OCR and model time included in `eval-results.json`),
  and reliability (per-task `stable`/`flaky`/`failed` across repeated runs).
- **Output:** per-run log, table report, and `build/eval-results.json`.
  Artifacts stay under `${TMPDIR:-/tmp}/vox-eval-<pid>`; override `RUNS`,
  `TASK_TIMEOUT`, `EVAL_TASKS`, and `EVAL_OUT` as needed.

Local `LFM3-Omni-2B` result (33 runs, 3 per task, strict checks): 33/33 passed,
11/11 tasks stable, median agent latency 5.64 s (p95 8.90 s, including the
12.98 s cold first task). See [docs/SPEC.md](docs/SPEC.md) §13 for the failure
analysis and prompt fixes that got there.

`tests/eval-needle.sh` runs the same strict 11-task fixture eval with
`VOX_BACKEND=needle` and no `llama-server`; see
[docs/NEEDLE-BENCH.md](docs/NEEDLE-BENCH.md) for measured accuracy, latency,
planner matrix, ASR fixtures, and caveats.

## Limitations

- KDE Plasma 6 on Wayland only.
- Free gateway quota is shared per anonymous user; set `KILO_API_KEY` for
  higher limits.
- Screen grounding relies on OCR; free gateway vision was unavailable during
  development.
- Local LFM3-Omni-2B passes the clean eval fixture reliably with the compact
  local prompt and batched few-shot examples, but cold prompts are slow, voice
  ASR is weak, and noisy real-desktop OCR or `click_text` failures can still
  make it loop.
- While running, VoxNotch controls the mouse and keyboard and listens on the
  microphone; stop it on sensitive sessions.
- Needle refuses questions, deictic references ("click the second one"), and
  non-tool chat by design; use Kilo or Local for those. Its startup is
  ~1.5–2.1 s (engine load), and existing voice fixtures are synthetic espeak,
  so Whistle accuracy on real voices is not yet measured. Spoken replies
  (TTS) are deferred.

See [docs/SPEC.md](docs/SPEC.md) for architecture, tool API, latency
measurements, local-model benchmark, test evidence, and design notes, and
[docs/SPEC-NEEDLE.md](docs/SPEC-NEEDLE.md) for the Needle backend.
