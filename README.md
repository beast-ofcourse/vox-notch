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
- **Direct audio:** the utterance WAV goes straight to the model with the tool
  schema — no separate speech-to-text call.
- **Visible:** the cursor animates across the screen before every click; typing
  and shortcuts use real `/dev/uinput` devices.
- **Local vision:** screen capture and OCR stay on-device; only the utterance
  audio and OCR text are sent, never screenshots.
- **Minimal:** one C++20 binary, vendored JSON header, and dependencies that
  ship with a KDE Plasma desktop.

## Requirements

- Fedora/KDE Plasma 6 Wayland session (`KWin` ScreenShot2 D-Bus API)
- C++20 compiler, CMake ≥ 3.16, `pkg-config`
- `gtk4` development files and the `gtk4-layer-shell` runtime library
- `gio-2.0` development files
- `libcurl` runtime, `ffmpeg`, `tesseract`, `parecord`, `paplay`, `gtk-launch`,
  `xdg-open`, `wl-copy`, `kdialog`
- `/dev/uinput` writable by the user (granted by `systemd-logind` on an active
  local seat)

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Artifacts: `build/vox-notch`, `build/vox-selftest`, `build/vox-test-window`.

## Install

```bash
./scripts/install-user.sh
```

Installs for the current user without root and adds **VoxNotch** and **Stop
VoxNotch** to the KDE app launcher. Autostart at login is **off** by default
(enable with `--autostart`; rerun without it to disable).

- Launch from the app launcher or run `vox-notch`; pick **1. Kilo (cloud,
  fast)** or **2. Local (on-device)** in the dialog (Cancel starts nothing).
  Stop with the **Stop VoxNotch** launcher entry or `vox-notch-stop`.
- The notch shows `● LISTENING` when ready. Example requests: "Open
  calculator", "What is two plus two?", "Type hello world into the terminal",
  "Click the button that says PRESS ME".
- Settings:
  - `~/.config/vox-notch/env` — shared options (`KILO_API_KEY`,
    `KILO_MAX_STEPS`, `KILO_TIMEOUT_S`).
  - `~/.config/vox-notch/kilo.env` — gateway URL and model.
  - `~/.config/vox-notch/local.env` — local `llama-server` and model paths.

  Restart VoxNotch after editing.
- If `VOX_LLAMA_SERVER` is set in `local.env`, choosing Local starts
  `llama-server` with the optimized settings and stopping VoxNotch (or a
  crash) kills the server. Login autostart uses Kilo without a dialog.
- Logs: `~/.local/state/vox-notch/vox-notch.log`.
- If the notch never reacts, make sure the correct input device is the default
  in KDE System Settings → Sound.

## Usage

```bash
./build/vox-notch                # continuous voice listening
./build/vox-notch --task "Open calculator and calculate 12 times 8."
./build/vox-notch --once tests/fixtures/open_calculator.wav
./build/vox-notch --wavs a.wav,b.wav
./build/vox-notch --stt tests/fixtures/qa_math.wav
./build/vox-notch --vad tests/fixtures/qa_math.wav
./build/vox-notch --ocr
```

| Option | Description |
| --- | --- |
| `--task <text>` | Run one text task and exit |
| `--once <wav>` | Run one utterance WAV through VAD and the agent |
| `--wavs <a,b>` | Replay several WAV utterances |
| `--stt <wav>` | Transcribe a WAV via the gateway |
| `--vad <wav>` | Print VAD segments |
| `--ocr` | Print OCR text lines and coordinates |
| `--linger <ms>` | Keep the overlay visible after a reply (default 600) |

Only one live listener runs at a time; a second launch exits without starting
another backend.

To skip the dialog, for example when scripting, set `VOX_BACKEND=kilo` or
`VOX_BACKEND=local`:

```bash
VOX_BACKEND=local vox-notch --task "What is 2 + 2?"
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
| `VOX_BACKEND` | ask in dialog | Install launcher only: `kilo` or `local` skips the dialog (autostart uses `kilo`) |

The installed launcher loads shared `env`, then `kilo.env` or `local.env`;
profile values override shared ones. `VOX_BACKEND=kilo` or
`VOX_BACKEND=local` skips the launch dialog; CLI options such as `--task` skip
it too and use only shared `env` unless `VOX_BACKEND` is set. With Local
selected, `KILO_BASE_URL` points to the local server and VoxNotch starts `llama-server` with
`-c 4096 --jinja --temp 0 --reasoning off -t 4 -tb 4 -dev Vulkan0 -ngl 99`,
shows `LOADING MODEL…` in the notch while it loads, and kills it when the
app stops or crashes.

Logs go to stderr with millisecond timestamps (`+ 1527ms TOOL launch ...`).

## How it works

- **Ears:** `parecord` streams 16 kHz mono PCM in 20 ms frames to a dedicated
  capture thread; an energy VAD with adaptive noise floor segments utterances
  and pushes them into a small FIFO while a worker thread runs tasks one by
  one. Speech during a task is kept and runs immediately after the current one.
- **Brain:** each request starts with the OCR screen snapshot, then the WAV as
  `input_audio` (or the typed task), plus the tool schema and
  `reasoning: {enabled: false}` over one reusable HTTP connection. Responses
  stream as SSE; each tool call executes as soon as its arguments complete, so
  actions overlap the rest of the model reply. Actions and the final
  `done(reply)` are normally batched into one reply.
- **Hands:** a virtual pointer and keyboard on `/dev/uinput`; clicks animate
  the cursor smoothly to target coordinates.
- **Eyes:** KWin ScreenShot2 returns raw RGBA in ~20 ms; OCR runs via `ffmpeg`
  and `tesseract --psm 6`. The snapshot is prefetched as soon as you start
  speaking and attached to the first request; later rounds prefetch again
  while the model thinks.
- **Face:** a GTK4 + `gtk4-layer-shell` overlay pill on the top-center overlay
  layer that never takes keyboard focus and is masked out of OCR.

## Tests

```bash
./build/vox-selftest
./tests/e2e.sh
```

`tests/e2e.sh` runs local checks by default. The full desktop and gateway E2E
tests open KCalc, create a fixture window, send real input, and play a second
request while the first task is still running to verify continuous listening
and queued execution:

```bash
KILO_E2E=1 ./tests/e2e.sh
```

## Limitations

- KDE Plasma 6 on Wayland only.
- Free gateway quota is shared per anonymous user; set `KILO_API_KEY` for
  higher limits.
- Screen grounding relies on OCR; free gateway vision was unavailable during
  development.
- Local LFM3-Omni-2B (managed with the `VOX_LLAMA_*` variables) works for
  basic tasks but cold prompts are slow and tool calling is less reliable than
  the gateway.
- While running, VoxNotch controls the mouse and keyboard and listens on the
  microphone; stop it on sensitive sessions.

See [docs/SPEC.md](docs/SPEC.md) for architecture, tool API, latency
measurements, local-model benchmark, test evidence, and design notes.
