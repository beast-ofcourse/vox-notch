# VoxNotch

**Voice-driven computer use for KDE Plasma 6 on Wayland — minimal, fast, C++20.**

VoxNotch listens continuously, sends each spoken request directly to an
audio-capable model, performs real mouse and keyboard actions, and shows the
reply in a top-center notch overlay.

- **Fast:** ~1.6–2.3 s from end of speech to a completed action for common
  tasks; simple tasks finish in a single model round trip.
- **Direct audio:** the utterance WAV goes straight to the model with the tool
  schema — no separate speech-to-text call.
- **Visible:** the cursor animates across the screen before every click; typing
  and shortcuts use real `/dev/uinput` devices.
- **Local vision:** screen capture and OCR stay on-device; screenshots are
  never uploaded.
- **Minimal:** one C++20 binary, vendored JSON header, and dependencies that
  ship with a KDE Plasma desktop.

## Requirements

- Fedora/KDE Plasma 6 Wayland session (`KWin` ScreenShot2 D-Bus API)
- C++20 compiler, CMake ≥ 3.16, `pkg-config`
- `gtk4` development files and the `gtk4-layer-shell` runtime library
- `gio-2.0` development files
- `curl`, `ffmpeg`, `tesseract`, `parecord`, `paplay`, `gtk-launch`,
  `xdg-open`, `wl-copy`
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

- Launch from the app launcher or run `vox-notch`; stop with the **Stop
  VoxNotch** launcher entry or `vox-notch-stop`.
- The notch shows `● LISTENING` when ready. Example requests: "Open
  calculator", "What is two plus two?", "Type hello world into the terminal",
  "Click the button that says PRESS ME".
- Optional settings go in `~/.config/vox-notch/env`; restart after editing.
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

Only one live listener runs at a time; a second launch exits quietly.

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

Logs go to stderr with millisecond timestamps (`+ 1527ms TOOL launch ...`).

## How it works

- **Ears:** `parecord` streams 16 kHz mono PCM in 20 ms frames; an energy VAD
  with adaptive noise floor segments utterances.
- **Brain:** the WAV is sent as `input_audio` with the tool schema and
  `reasoning: {enabled: false}`. Actions and the final `done(reply)` are
  batched into one reply.
- **Hands:** a virtual pointer and keyboard on `/dev/uinput`; clicks animate
  the cursor smoothly to target coordinates.
- **Eyes:** KWin ScreenShot2 returns raw RGBA in ~20 ms; OCR runs via `ffmpeg`
  and `tesseract --psm 6`, prefetched while the model thinks.
- **Face:** a GTK4 + `gtk4-layer-shell` overlay pill on the top-center overlay
  layer that never takes keyboard focus and is masked out of OCR.

## Tests

```bash
./build/vox-selftest
./tests/e2e.sh
```

`tests/e2e.sh` runs local checks by default. Full desktop and gateway E2E tests
open KCalc, create a fixture window, and send real input:

```bash
KILO_E2E=1 ./tests/e2e.sh
```

## Limitations

- KDE Plasma 6 on Wayland only.
- Free gateway quota is shared per anonymous user; set `KILO_API_KEY` for
  higher limits.
- Screen grounding relies on OCR; free gateway vision was unavailable during
  development.
- No viable offline model yet; LFM3-Omni-2B was benchmarked and rejected.
- While running, VoxNotch controls the mouse and keyboard and listens on the
  microphone; stop it on sensitive sessions.

See [docs/SPEC.md](docs/SPEC.md) for architecture, tool API, latency
measurements, local-model benchmark, test evidence, and design notes.
