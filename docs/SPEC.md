# VoxNotch — Specification

A minimal, fast, voice-driven computer-use assistant for KDE Plasma 6 on Wayland,
written in C++20. It listens continuously, understands speech and acts on the
desktop through tools, and shows every AI reply in a notch overlay at the top
center of the screen.

## 1. Goals

- **Continuous, hands-free voice loop.** Always listening, including while a
  task is still running; an utterance ends when the speaker stops, and the
  next utterance is captured, queued and executed immediately after the
  current task finishes.
- **Blazingly fast.** Streamed tool calls execute as they arrive, so simple
  tasks complete in **one** model round trip, ~2 s from end of speech. A local
  OCR screen snapshot is captured while the user speaks and attached before
  the model plans; voice utterances are transcribed and planned by the same
  text agent (the path the eval covers), falling back to direct audio if
  transcription fails.
- **Visible computer use.** Mouse movement is animated across the screen in
  software before each click; keyboard typing and shortcuts are injected as
  real input devices; app launches are real desktop launches.
- **Minimal footprint.** One C++ binary, vendored JSON header, no runtime
  dependencies beyond what a KDE desktop already ships (GTK4 for the overlay,
  `parecord`, `ffmpeg`, `tesseract`, `libcurl`, `gtk-launch`/`xdg-open`).
- **Three backends.** Choose **Kilo** (cloud, fast), **Local** (on-device
  `llama-server`), or optional **Needle** (fully local Cactus engine: Whistle
  STT + Needle 3 tool calling) in the launch dialog. Kilo uses the
  OpenAI-compatible gateway at `https://ai-gateway.kilo.ai/api/v1`, free
  models without an API key, optional `KILO_API_KEY` for higher limits. Local
  launches and stops the configured `llama-server` with the app. Needle is
  specified separately in `docs/SPEC-NEEDLE.md`.
- **Reply in the notch.** A top-center, rounded-bottom dark pill rendered as a
  Wayland overlay layer, never stealing keyboard focus.

## 2. Non-goals

- Windows, macOS, X11-only desktops, GNOME, or multi-monitor layouts.
- General-purpose chat UI, conversation history, wake-word training.
- Cloud screenshot upload. Screens are read locally via KWin capture + OCR;
  no pixels leave the machine. Only the microphone utterance WAV (base64
  inside the chat request) and the local OCR text are sent to the gateway.
- Being a sandboxed security boundary. The tool acts with the user's desktop
  privileges and can press any key or click anywhere; run it only on a desktop
  you are willing to let it control. The overlay is non-interactive and cannot
  be used to hijack input.

## 3. Architecture

```
 microphone ──parecord──▶ LiveCapture ──20 ms PCM frames──▶ Vad
                       (capture thread, stays live during tasks)
                                                            │ utterance (16 kHz mono WAV)
                                                            ▼
                                                   UtteranceQueue (bounded FIFO)
                                                            │ next task, one at a time
                                                            ▼
                              KiloClient.transcribe(audio) ──▶ Agent.run_text(transcript)
                              KiloClient.chat(OCR + task + tools) ◀──┐
                                  (persistent HTTP, SSE streaming)        │
                                                            │ tool_calls │ tool results
                                                            │ (executed mid-stream)
                                                            ▼            │
                                                       Agent loop ───────┘
                                                            │
                 ┌──────────────────┬───────────────────────┼─────────────────────┐
                 ▼                  ▼                       ▼                     ▼
              launch()          Input (uinput)         Screen (KWin         Overlay (GTK4 +
         gtk-launch/xdg-open  pointer + keyboard    ScreenShot2 + OCR)     gtk4-layer-shell)
                              animated cursor,       tesseract --psm 6      notch pill, polled
                              keys, type()           snapshot during       from UiModel
                                                     speech, attached first
```

### Source layout

| File | Responsibility |
| --- | --- |
| `src/main.cpp` | CLI modes, continuous live listener + task worker wiring, replay/VAD/OCR/STT modes |
| `src/config.hpp` | Environment configuration |
| `src/util.hpp` | Timestamped logging, base64, string helpers |
| `src/proc.hpp` | `fork`/`exec` capture helper with timeouts and non-blocking I/O |
| `src/http.{hpp,cpp}` | Reusable libcurl easy handle: keep-alive connections and streaming writes |
| `src/kilo.{hpp,cpp}` | Kilo gateway client, SSE parsing with in-stream tool dispatch, retries, audio STT |
| `src/utterance_queue.hpp` | Bounded thread-safe FIFO between capture and task worker |
| `src/audio.{hpp,cpp}` | WAV encoder, WAV decode via `ffmpeg`, `parecord` capture, energy VAD with relative endpointing |
| `src/input.{hpp,cpp}` | `/dev/uinput` virtual pointer + keyboard, cursor animation, keymap |
| `src/screen.{hpp,cpp}` | KWin ScreenShot2 over GDBus, PNG for OCR, tesseract TSV parser, text matcher |
| `src/agent.{hpp,cpp}` | System prompt, tool schema, tool execution, agent loop |
| `src/launcher.{hpp,cpp}` | Shared app/URL launch helper used by Kilo/Local and Needle |
| `src/session_log.{hpp,cpp}` | Append-only JSONL session recorder (transcripts, plans, tools, timings) |
| `src/overlay.{hpp,cpp}` | GTK4 + layer-shell notch window, CSS, UI update tick |
| `src/ui.hpp` | Thread-safe UI model shared between worker and GTK main loop |
| `src/needle_plan.{hpp,cpp}` | Needle 5-tool schema, triggers, transcript normalization, decision policy |
| `src/needle.{hpp,cpp}` | Cactus engine wrapper, NeedleAgent, STT/plan/bench/plan CLI modes |
| `tests/eval_window.cpp` | Fullscreen GTK fixture that records clicks, typed text, Return and Ctrl+S markers |
| `tests/eval-local.sh` | Local-model benchmark runner: suites, repeated runs, strict checks, JSON output |
| `tests/eval-needle.sh` | Same strict fixture eval for the Needle backend (no `llama-server`) |
| `tests/needle_plan.cpp` | Pure Needle logic/unit tests |
| `tests/needle_matrix.cpp` | Real-engine 30-case planner matrix gate |
| `tests/eval_report.py` | Accuracy, latency and stability summary for eval runs |
| `scripts/analyze-sessions.py` | Aggregates JSONL sessions into latency/tool/refusal findings |
| `docs/SPEC-NEEDLE.md` | Needle backend specification and measurements |

## 4. Fast path

1. A dedicated capture thread runs
   `parecord --raw --format=s16le --rate=16000 --channels=1 --latency-msec=20`
   continuously for the life of the process; the first 200 ms after each
   capture start are discarded so the stream's startup transient cannot trip
   the VAD. Capture never stops for a task and is restarted (after 200 ms)
   only if the stream ends. The child sets `PR_SET_PDEATHSIG(SIGKILL)` so it
   cannot outlive VoxNotch.
2. VAD keeps an 8-frame (160 ms) pre-roll, requires 2 consecutive frames (40 ms)
   above an adaptive threshold (`max(3.2 × noise_floor, 120)`), ends after
   280 ms of silence, 700 ms of speech-like audio that is quieter than 25% of
   the user's own recent speech level, or 15 s. It trims to the last
   speech-level frame + 80 ms and discards utterances with fewer than 6 such
   frames (120 ms). After an utterance, quieter background voices are ignored
   for onset until the room is quiet for 2 s or the user speaks up again.
   Each finished utterance is pushed into `UtteranceQueue` (capacity 8; drops
   the oldest with a `WARN` if full).
3. A single task worker pops utterances FIFO and runs the agent one at a time.
   Speech captured while a task is still running is queued and starts right
   after that task finishes; the notch switches to `HEARING…` while the next
   utterance is being captured, then `THINKING…`/`ACTING` for the task.
4. When VAD reports speech start, a background thread captures the screen and
   runs OCR (`Agent::prefetch_on_speech`), so the snapshot is ready by the time
   the utterance ends. Utterances spoken mid-task skip prefetch because the
   running task owns `Screen`.
5. The task worker joins that prefetch (or runs OCR synchronously if none was
   started, e.g. a typed `--task` or a queued mid-task utterance), formats the
   visible text as `x,y: text` lines (up to 2400 chars), and sends it with the
   request: **first**, followed by the task text. Voice utterances are first
   transcribed (`KiloClient::transcribe_wav`) and then run through the same
   text path; if transcription fails the utterance is attached as an
   `input_audio` content part instead. Requests also carry the tool schema and
   `reasoning: {enabled: false}`,
   `temperature: 0`, `max_tokens: 420`. Requests go through one persistent
   libcurl easy handle, reusing TCP/TLS connections and DNS results across
   steps and tasks. For local models, `Agent::run_loop` prepends short batched
   tool-call examples before the real user message (see §13).
6. Responses stream as SSE. `KiloClient` parses each chunk and dispatches a
   tool call as soon as its arguments form a complete JSON object, so actions
   execute while the rest of the reply is still streaming. Independent calls
   (including the final `done`) are requested in the same reply, so the common
   case is a single gateway round trip. `done(reply)` ends the task and
   displays `reply` in the overlay.
7. For rounds after the first, a background thread speculatively captures the
   changed screen and runs OCR while the model thinks, hiding the OCR cost for
   `look`/`click_text` after actions. It is joined before any non-`done` tool
   runs; answer-only `done` replies display immediately and the prefetch joins
   in the background before the next queued task starts.

There is no separate STT call on the fast path. `--stt` exists only as an
optional diagnostic.

### Model

Default: `nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free`.

- Free (no auth required at the gateway), accepts audio, images and tools.
- `reasoning: {enabled: false}` is essential: it removes multi-second
  reasoning latency while keeping tool-call accuracy.
- Overridable with `KILO_MODEL`; the client automatically drops the
  `reasoning` field if a model rejects it and retries once on transient
  gateway errors.

## 5. Tool API

All tools take a JSON object. The model returns standard OpenAI `tool_calls`.

| Tool | Arguments | Behavior |
| --- | --- | --- |
| `launch` | `target: string` | Opens an app alias (`calculator`, `terminal`, `files`, `browser`, `settings`) via `gtk-launch`, a URL via `xdg-open`, or falls back to `execvp`. Waits 280 ms for the window to take focus. No shell is involved. |
| `key` | `combo: string` | Presses a key or chord: `Return`, `Escape`, `Tab`, arrows, F1–F12, `super`, `ctrl+l`, `alt+Tab`, `ctrl+c`, etc. |
| `type` | `text: string` | Types literal text into the focused window using the US keymap; non-ASCII text uses `wl-copy` + `ctrl+v`. |
| `click` | `x, y: number`, `button?: left\|right\|middle`, `clicks?: 1\|2` | Animates the cursor from its current position to logical desktop pixel `(x, y)` (45–150 ms smoothstep, 4–18 steps), then clicks. Fractional coordinates in `(0,1]` are treated as screen fractions and scaled. |
| `click_text` | `text: string` | Runs OCR on the current screen (overlay masked out), matches the text with exact/partial token matching and filler-word stripping, then animates the cursor there and clicks. |
| `look` | none | Returns the active OCR text lines with logical `(x,y)` centers and screen size. |
| `point` | `text?: string`, `x?: number`, `y?: number`, `label?: string` | Points at visible text (OCR match, box size included) or at `(x,y)` with an animated ring, pulse and an arrow to an optional label callout. Never clicks. |
| `draw` | `shape: circle\|rect\|arrow\|line`, `x, y, x2, y2: number`, `label?: string` | Draws a circle/rectangle around the box `(x,y)-(x2,y2)` or an arrow/line between the points, with an optional label callout. |
| `note` | `text: string`, `x?: number`, `y?: number` | Shows a short text callout on screen (default top-center). This is an on-screen note, not typing into an app. |
| `scroll` | `dy: number` | Scrolls at the pointer (`REL_WHEEL`, positive = down, clamped to ±25 notches). |
| `done` | `reply: string` | Finishes the task; `reply` is shown in the notch overlay. Used directly for questions and small talk. |

The loop runs at most `KILO_MAX_STEPS` (default 6) model steps. After every
tool execution the cached OCR index is invalidated; the next `look` or
`click_text` re-captures and re-runs OCR. Annotation tools (`point`, `draw`,
`note`) do not invalidate it: they change nothing on screen that matters to
OCR, and their callouts are masked out of later snapshots.

### System prompt contract

- Questions/math/small talk: call `done(reply)` only, never open apps.
- Computer tasks: put actions and `done` in one reply, in order.
- Never invent coordinates; use `look`/`click_text` first.
- Finish every task with `done`.

## 6. Input injection

Two virtual devices are created through `/dev/uinput` at startup and destroyed
on exit:

- **Absolute pointer**: `ABS_X 0..width-1`, `ABS_Y 0..height-1` (logical
  compositor pixels, 1536×864 on the 1.25-scaled 1920×1080 test display),
  `BTN_LEFT/RIGHT/MIDDLE`, `REL_WHEEL/REL_HWHEEL`.
- **Keyboard**: all evdev key codes 1..255, US QWERTY mapping with explicit
  letter/key tables (evdev codes are scan-order, not alphabetic), Shift
  handling for uppercase/symbols, and modifier combinations.

Software cursor position is tracked by `Input` (starts at screen center) so
every click visibly travels from the previous location. KWin draws the cursor
and delivers events to native Wayland and XWayland windows; verified clicks,
typing, combinations and Escape on X11 and Qt/KDE apps.

## 7. Screen perception

- **Capture**: `org.kde.KWin.ScreenShot2.CaptureActiveScreen` on
  `/org/kde/KWin/ScreenShot2`, passing a `memfd` through
  `GUnixFDList`. Returns raw RGBA at logical resolution (~20 ms D-Bus + read).
- `include-cursor: true` is supported for verification.
- **OCR**: raw RGBA → PNG via `ffmpeg` → `tesseract --psm 6 tsv`. TSV words
  with confidence ≥ 35 are grouped by `(block, paragraph, line)`, merged into
  lines, and sorted top-to-bottom. The overlay rectangle is painted black
  before OCR so the assistant never reads its own reply.
- **Initial snapshot**: an OCR pass is prefetched when speech starts and
  attached to every task's first model request. `click_text` and `look` reuse
  that cached snapshot while it is valid; any action tool invalidates it.
- **Matching**: tokens are lowercased alphanumeric; filler words (`the`,
  `button`, `says`, `click`, …) are stripped from the query; lines are scored
  by exact token runs first, then partial token matches, then missing tokens;
  the bounding box of the matched words becomes the click target.
- **Vision models**: the gateway's free vision path was unavailable during
  development (provider-side "content safety screening is temporarily
  unavailable" for every image). The design is OCR-first and local; image
  grounding can be added behind a flag if the gateway recovers.

## 8. Overlay

- GTK4 window on the Wayland overlay layer via `gtk4-layer-shell`
  (`layer=overlay`, anchor TOP, centered, no keyboard interaction, namespace
  `vox-notch`, exclusive zone 0, 680 px minimum width).
- Dark rounded-bottom pill with a phase dot/label and one-line/wrapped reply:
  - `● LISTENING` green — idle, showing the last reply.
  - `● HEARING…` blue — speech detected, utterance being collected.
  - `● THINKING…` amber — request in flight (shows "understanding…"/"deciding…").
  - `● ACTING` purple — shows the current action, e.g. `launch "calculator"`.
- The worker thread updates `UiModel` (mutex-protected); the GTK main loop
  polls at 40 Hz and updates labels/classes and the overlay rectangle used for
  OCR masking. The window never takes focus.
- While a task runs, the always-on capture thread still switches the dot to
  `HEARING…` when it detects speech for the next queued request; the task
  worker then takes over the phase on the next `THINKING…`/`ACTING` step.
- **Annotation layer**: a second, fullscreen GTK4 layer-shell window
  (`layer=overlay`, all four edges anchored, no keyboard, exclusive zone 0,
  namespace `vox-notch-annotations`) with an empty input region
  (`gdk_surface_set_input_region`) so it is click-through. A
  `GtkDrawingArea` paints points, circles, rectangles, arrows, lines and text
  callouts with Cairo/Pango, with a short reveal animation and a pulse on
  points. It is hidden when there are no annotations and cleared when the
  next utterance starts. Its callout rectangles are excluded from OCR.

## 9. Configuration

The installed launcher asks for the backend when started without arguments:
`1. Kilo (cloud, fast)`, `2. Local (on-device)`, or `3. Needle (on-device,
extreme speed)` (`kdialog --menu`; Needle is specified in
`docs/SPEC-NEEDLE.md`). It sources shared `env`, then the selected profile:
`kilo.env` (gateway URL and model; local `VOX_LLAMA_*` variables are unset so
no server starts), `local.env` (local server/model paths plus the local
endpoint/model), or `needle.env` (optional Needle settings). Cancel exits 0
without starting VoxNotch. `VOX_BACKEND=kilo|local|needle` skips the dialog;
passing CLI options also skips it and uses only shared `env` unless
`VOX_BACKEND` is set. Login autostart launches with `VOX_BACKEND=kilo`, so it
never prompts.

| Env var | Default | Meaning |
| --- | --- | --- |
| `KILO_BASE_URL` | `https://ai-gateway.kilo.ai/api/v1` | Gateway base URL |
| `KILO_API_KEY` | unset | Optional Bearer token for higher limits/paid models |
| `KILO_MODEL` | `nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free` | Main model (audio + tools) |
| `KILO_STT_MODEL` | same as `KILO_MODEL` | Model used by `--stt` |
| `KILO_MAX_STEPS` | `6` | Agent loop limit |
| `KILO_TIMEOUT_S` | unset | Optional request timeout in seconds; unset waits indefinitely (good for slow links and local inference) |
| `PULSE_SOURCE` | system default | Set to `kilo_test.monitor` for E2E replay through a null sink |
| `VOX_LLAMA_SERVER` | unset | Path to `llama-server`; enables the managed local backend |
| `VOX_LLAMA_MODEL` | unset | Local GGUF model path (required when `VOX_LLAMA_SERVER` is set) |
| `VOX_LLAMA_MMPROJ` | unset | Local multimodal projector GGUF |
| `VOX_LLAMA_DEVICE` | `Vulkan0` | Local compute device (`none` uses CPU with `-ngl 0`) |
| `VOX_LLAMA_NGL` | `99` | Layers offloaded to the local device |
| `VOX_LLAMA_PORT` | `8080` | Local server port and health-check port |
| `VOX_LLAMA_LOG` | `$XDG_STATE_HOME/vox-notch/llama-server.log` | Local server log |
| `VOX_WARMUP` | `1` | Prefill the static prompt prefix into the local model's KV cache at startup (`0` disables) |
| `VOX_BACKEND` | unset (launcher asks) | Installed launcher: `kilo`, `local`, or `needle` skips the dialog (autostart uses `kilo`) |
| `VOX_SESSION_DIR` | `<repo>/sessions` | JSONL session log directory; falls back to `$XDG_STATE_HOME/vox-notch/sessions` |

### Managed local llama.cpp server

When `VOX_LLAMA_SERVER` is set, the app forks `llama-server` from the main
thread during startup, before overlay initialization, so it loads while the
UI comes up. The server runs with `-c 4096 --jinja --temp 0 --reasoning off
-t 4 -tb 4 -dev Vulkan0 -ngl 99` plus the configured model/mmproj (see §13).
The notch shows `LOADING MODEL…` until `GET /health` returns `ok`, then
switches to `LISTENING`. An already healthy listener on the configured port
is reused instead of spawning a second server.

The child sets `PR_SET_PDEATHSIG(SIGKILL)` for its parent thread; because it is
forked from the main thread, it is killed by the kernel if VoxNotch exits
abnormally (SIGTERM, SIGKILL or crash). Normal shutdown calls `stop()`:
SIGTERM, up to 1.5 s for graceful exit, then SIGKILL. `vox-notch-stop` waits
for the app to exit before notifying, so the local server is gone as well.

### CLI modes

| Command | Purpose |
| --- | --- |
| `vox-notch` (installed launcher) | Asks Kilo, Local, or Needle, then continuous listening; `VOX_BACKEND=kilo\|local\|needle` skips the dialog |
| `vox-notch --task "text"` | Text task, one-shot |
| `vox-notch --once file.wav` | One utterance WAV → VAD → agent |
| `vox-notch --once file.wav --realtime` | Same, replaying the WAV at real time to measure voice latency |
| `vox-notch --wavs a.wav,b.wav` | Several WAV utterances back-to-back |
| `vox-notch --stt file.wav` | Transcribe a WAV via the gateway |
| `vox-notch --vad file.wav` | Print VAD speech segments |
| `vox-notch --ocr` | Print OCR text lines and rectangles |
| `--linger <ms>` | Keep the overlay after the reply (default 600) |

### User install

`scripts/install-user.sh [--autostart]` installs for the current user
without root:

- binary: `~/.local/lib/vox-notch/vox-notch`; launchers:
  `~/.local/bin/vox-notch` (when called without arguments shows the backend
  dialog; loads shared `~/.config/vox-notch/env` plus `kilo.env` or
  `local.env`, logs a live session to `~/.local/state/vox-notch/vox-notch.log`,
  rotating at 1 MiB) and `~/.local/bin/vox-notch-stop` (`pkill -x vox-notch` +
  desktop notification).
- config profiles: `env` (shared options), `kilo.env` (gateway URL/model),
  `local.env` (local server/model paths), `needle.env` (optional Needle
  settings); created on install if missing and never overwritten by reinstall.
- app launcher entries `vox-notch.desktop` (VoxNotch) and
  `vox-notch-stop.desktop` (Stop VoxNotch), icon
  `vox-notch.svg`. Login autostart (`~/.config/autostart/vox-notch.desktop`)
  is off by default, enabled only with `--autostart`, runs with
  `VOX_BACKEND=kilo` (no dialog), and is removed otherwise.
- one live listener per user via a non-blocking `flock` on
  `$XDG_RUNTIME_DIR/vox-notch-<uid>.lock`; a second live launch logs
  `ALREADY running` and exits 0. One-shot CLI modes do not take the lock.
- session JSONL under `sessions/` in the source tree (gitignored) or
  `VOX_SESSION_DIR`; each event is flushed immediately. Records contain the
  backend/model, task or transcript, normalized transcript, STT/planner/tool
  timings, confidence, tool arguments/results, refusals, and replies. They do
  not contain audio, screenshots, API keys, or the full screen OCR text.
  `scripts/analyze-sessions.py` aggregates them into harness findings.

## 10. Failure handling

| Failure | Behavior |
| --- | --- |
| Free-tier rate limit (`PROMOTION_MODEL_LIMIT_REACHED`) | Fast, friendly overlay reply: "Kilo free limit reached. Set KILO_API_KEY or try again later." Logs the raw gateway error. |
| Other gateway error | Shown in overlay as `Model error: <message>`; transient errors are retried once after 180 ms; dropped `reasoning` is retried automatically. |
| Transport failure / non-JSON | libcurl error or HTTP status/body detail surfaced the same way; malformed stream events reported as `malformed stream event`. |
| `launch` failure | `gtk-launch` exit code checked; falls back to `execvp`; error returned to the model as tool result. |
| `click_text` text absent | Returns OCR lines (up to ~900 chars) as the tool result so the model can retry with another label; nothing is clicked. |
| OCR/capture failure | `look` returns empty/error text; the session continues. |
| Microphone capture ends | Capture thread restarts `parecord` after 200 ms; queued utterances and the running task are unaffected. |
| Utterance queue full (>8 pending) | Oldest pending utterance is dropped and `WARN utterance dropped (queue full or closing)` is logged; the running task is unaffected. |
| Local `llama-server` fails to launch or exits | Startup error is logged; overlay shows "Local model failed to start. See llama-server.log."; one-shot modes exit after linger. |
| VoxNotch stops or crashes | Child processes (`llama-server`, `parecord`) set `PR_SET_PDEATHSIG(SIGKILL)`; normal exit tries SIGTERM then SIGKILL after 1.5 s for the local model. Live capture/task threads are left running until `_exit` terminates the process immediately, closing uinput fds. |
| Second live launch | Single-instance `flock` makes it log `ALREADY running` and exit 0 without touching the running listener or backend. |
| Backend dialog cancelled | Installed launcher exits 0; nothing starts. |
| Local backend unconfigured | Launcher shows an error dialog pointing at `local.env` and exits 1. |
| Unknown tool or bad arguments | Error string returned to the model; the loop continues. |

## 11. Security and privacy

- No shell invocation anywhere: `fork` + `execvp` with argv arrays; URLs and
  app targets are passed as single arguments. `gtk-launch` uses desktop IDs.
- Tool arguments and gateway responses are treated as untrusted: types are
  validated, coordinates clamped to the screen, clicks limited to 1–2, scroll
  limited to ±25.
- Only the microphone utterance is uploaded to the gateway. Screenshots stay
  local; no image is sent.
- Rate-limit/error strings are trimmed before display.
- Session logs are local files and gitignored by default. They contain what
  you said and which tools ran, but not audio, screenshots, or credentials;
  delete them like any other local log when they are no longer useful.
- The virtual devices exist only while the process runs; execution stops on
  process exit.

## 12. Latency budget and measurements

Test machine: Fedora 44, KDE Plasma 6 Wayland, 1920×1080 at 1.25 scale
(logical 1536×864), `nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free` with
reasoning disabled, gateway over the network.

| Stage | Measured |
| --- | --- |
| `parecord` first audio frame | ~90 ms after start |
| VAD end-of-speech hangover | 280 ms (by design) |
| Audio + tools → tool calls | 1.51–1.79 s (one round trip, includes `launch`/`type`/`done`) |
| Text + tools → tool calls | 0.79–1.43 s typical; outliers 3–4.3 s observed |
| `launch` (gtk-launch + 280 ms focus settle) | 369–375 ms (was 5.3 s before launcher fix) |
| `type` ("hello world 123", 15 chars) | 33–92 ms |
| Animated click (incl. cursor travel) | 60–170 ms |
| KWin capture (D-Bus + raw read) | ~20 ms |
| OCR full screen (`--psm 6`) | 0.66–2.1 s depending on machine load (prefetched while user speaks; later rounds under LLM wait) |
| Frame encode (ffmpeg PNG/JPEG) | ~90–115 ms |
| **Voice "Open calculator" → launched + reply** | **~4.3–4.8 s** when the model splits launch and done across two round trips; tool execution overlaps streaming |
| **Voice "What is two plus two?" → reply "4"** | **~1.6 s** |
| **Voice "Click the button that says PRESS ME" → clicked + reply** | **3.53 s** (two model round trips; OCR snapshot hidden while speaking, click step 62 ms) |
| **Text "Open calculator and calculate 12 times 8" → KCalc shows 96 + reply** | **~3.9 s** one-shot including ~1.6 s synchronous OCR (2.24 s agent loop; one round trip with 3 batched calls) |

### Voice-path latency (local backend)

The eval measures text tasks; real voice adds endpointing, audio encoding and
prompt prefill after the user stops speaking. Measured on the test machine
(Ryzen 5 7520U, Vulkan RADV, LFM3-Omni-2B Q4_K_M):

- `llama-server` prefill runs at ~108–143 tok/s and generation at ~11 tok/s,
  so prompt tokens are expensive: every 100 new prompt tokens cost ~0.8 s.
- The static prefix (system prompt + few-shot examples + tool schema) is
  ~1.5 k tokens, i.e. ~14 s of cold prefill. `Agent::warmup()` prefills it
  once at startup, before listening. Subsequent requests reuse it from the KV
  cache.
- `llama-server` defaults to four parallel slots (`-np -1`). With one user,
  consecutive requests land on different slots and lose the KV prefix, so the
  managed server and the eval harness start it with `-np 1`.
- Thread count 8 was slower than 4 on this CPU (8.7 vs 11.1 tok/s
  generation); KV-cache quantization (`q8_0`) and flash attention were
  neutral. The remaining limits are generation speed and per-utterance prompt
  tokens.
- VAD hangover was reduced from 360 to 280 ms; the WAV replay keeps 80 ms of
  tail after the last voiced frame.
- `--once <wav> --realtime` replays at real time so the log timestamps show
  true post-speech latency instead of instant file replay.

## 13. Local backend benchmark (llama.cpp, LFM3-Omni-2B)

Goal: an offline alternative that accepts audio and supports tool calling.
Benchmarked `LiquidAI/LFM3-Omni-2B-GGUF` (`LFM3-Omni-2B-Q4_K_M.gguf`, 1.1 GB
+ `mmproj-LFM3-Omni-2B-Q8_0.gguf`, 484 MB) with `llama-server` b12679
(`af5c583`) on the test machine (Ryzen 5 7520U 4C/8T, 14 GB shared RAM,
Radeon 610M iGPU, Vulkan RADV).

```bash
llama-server -m LFM3-Omni-2B-Q4_K_M.gguf -mm mmproj-LFM3-Omni-2B-Q8_0.gguf \
  --host 127.0.0.1 --port 8080 -c 4096 --jinja --temp 0 \
  -dev Vulkan0 -ngl 99 --reasoning off
KILO_BASE_URL=http://127.0.0.1:8080/v1 KILO_MODEL=lfm3 ./build/vox-notch ...
```

CPU mode uses `-dev none -ngl 0`. The app can launch this server itself and
show `LOADING MODEL…` while it loads when `VOX_LLAMA_SERVER`,
`VOX_LLAMA_MODEL` and optionally `VOX_LLAMA_MMPROJ` are set in the env file
(see §9); it always kills the server when the app stops. `KILO_TIMEOUT_S`
stays unset so slow requests are not cut off.

| Measurement | CPU (`-ngl 0`) | Vulkan0 (`-ngl 99`) |
| --- | --- | --- |
| Cold prompt processing (789–976 tokens) | 12.4–15.2 s (~65 tok/s) | 5.5–6.5 s (~143–151 tok/s) |
| Cached prompt continuation | 0.4–0.5 s | 0.4–0.5 s |
| Token generation | ~18–20 tok/s | ~11 tok/s |
| Warm text model round trip | 0.9–1.8 s | 1.2–2.3 s |
| Cold first task (QA) | 12.4 s | 6.9–7.2 s |
| Raw ASR fixture (`--stt`) | 1.5 s | 1.1–2.2 s |

Tool calling and accuracy findings:

- The 8-tool schema works, but `tool_choice: "required"` biases the small
  model toward the wrong tool (QA calls `look`/`launch`). `"auto"` is correct
  only with a short LFM-specific system prompt: QA → `done`, "Open calculator"
  → `launch`, "Type hello world" → `type`.
- With the app's gateway prompt and `"auto"`, QA returned the literal text
  `done("4")` instead of a tool call, and "Open calculator" called `launch`
  then needed a second round trip to finish.
- `espeak-ng` ASR fixture errors: "Open calculator." correct; `qa_math.wav`
  heard as "One is two plus two."; `type_hello.wav` as "I, the low world,
  into the focused window."; `click_press_me.wav` as "Click my button, that
  says press me.".
- Voice E2E with the LFM-specific prompt: "Open calculator" misheard as
  arithmetic and looped typing `type("5 * 4")` until `KILO_MAX_STEPS`
  (9.9–13.5 s, no completion); "Type hello world" called `look` then replied
  with OCR text instead of typing; "Click … PRESS ME" emitted an invalid
  coordinate (`click(500, 900)`) and never wrote the fixture marker.

### Local-model task evaluation (2026-12-19)

`tests/eval-local.sh` benchmarks the app end-to-end against a controlled
fullscreen GTK fixture (`build/vox-eval-window`). Every attempt gets a fresh
window, runs `vox-notch --task ... --linger 20`, and checks marker files
written by real clicks, typing, Return and Ctrl+S. Checks are strict: missing
actions, extra clicks, extra Return activation, extra text, or wrong click
order fail. `RUNS` repeats each task; the report separates snapshot OCR time
from model/tool time and records per-task stability (`stable` if all repeats
pass, `flaky` if some, `failed` if none).

Suite (11 tasks): mouse 5 (`click_alpha`, `click_gamma`, `click_submit`,
`click_two` ALPHA→BETA, `click_three` GAMMA→ALPHA→BETA), keyboard 5
(`type_hello` "hello world", `type_symbols` "Hello, World! 123",
`type_math_return` `12*8` + Return, `type_sentence_return` "open source" +
Return, `press_ctrl_s`), mixed 1 (`type_then_submit` type "hello" + click
SUBMIT).

Final result — local `LFM3-Omni-2B-Q4_K_M`, `llama-server` started by the
script (Vulkan0, `-c 4096 --jinja --temp 0 --reasoning off`), `RUNS=3`,
`KILO_MAX_STEPS=20`, 33 attempts:

| Group | Pass | Median agent | p95 agent | Stable tasks |
| --- | --- | --- | --- | --- |
| mouse | 15/15 | 5.43 s | 12.98 s (includes cold first task; warm 4.2–8.0 s) | 5/5 |
| keyboard | 15/15 | 5.02 s | 6.88 s | 5/5 |
| mixed | 3/3 | 5.89 s | 6.52 s | 1/1 |
| **overall** | **33/33** | **5.64 s** | **8.90 s** | **11/11** |

Median wall time 6.52 s (≈0.87 s process/UI startup), median OCR snapshot
0.34 s, zero loops and zero screen-capture errors. The 12.98 s cold first task
is mostly empty-prefix prompt prefill; the rest reuse the cached examples.
Per-click work with `click_text` re-OCRs after each click (~0.33 s each), so
the three-click task takes ~8 s in one round trip versus ~4.6 s for one click.

What was wrong with "see first and do task" and what changed:

1. **The gateway prompt contract broke local tool calling.** Attaching the
   snapshot and the long gateway prompt gave `6/27` (22%) on the original
   9-task suite (mouse 0/12, keyboard 3/12, mixed 3/3). The 2B model answered
   with plain text ("Clicked ALPHA"), literal pseudo-calls
   (`click_text("768,523")`), or misread the task; it did not use the snapshot
   to act. A compact local-only system prompt (short tool-use rules, no long
   gateway examples) fixed the format: `21/27` (78%), mouse `11/12`, keyboard
   `7/12`. Remaining failures were planning, not OCR.
2. **The local model plans one action at a time and stops early.** With prose
   instructions, "Type 12*8 and press Return" called `type("12*8")` and then
   `done("... pressed Return")` without ever calling `key("Return")`, or sent
   a second-round click at the wrong button. Appending batched few-shot
   tool-call exchanges in the message history (`type` + `key(Return)` + `done`
   for the keyboard case; `click_text` + `click_text` + `done` for mouse
   clicks) made it emit all calls in one reply. The mouse example also
   switched it from raw coordinates (which once clicked the title line
   instead of GAMMA) to exact-label `click_text`.
3. **Example action count leaks into unrelated tasks.** Two examples that each
   had two actions plus `done` made the model add unrequested actions after
   typing (an extra Return, or a stray SUBMIT click) — invisible if a check
   only compares the final text, but a real side effect. Putting a
   single-action example last (`type("hello")` + `done`) anchors the action
   count; with strict checks the suite went to `33/33` with no extra clicks,
   keys or text. Order and length of the examples matter as much as their
   content for this model.
4. **KWin capture occasionally failed at startup.** One eval attempt died on
   `ScreenShot2 failed` before planning. `Screen::init` now retries capture 4×
   at 100 ms and `Screen::index` retries 3× at 80 ms; the final 33 runs had no
   capture failures.

Remaining limits of this result: the fixture is a clean, high-contrast window
with five OCR lines, so it measures tool planning and input reliability, not
noisy browser OCR or dense screens. Real-desktop OCR failures can still send
the model into `click_text` retry loops; the local prompt is for typed tasks
(voice still pays cold prefill and weak LFM3 ASR); and each additional example
adds cold-prefill tokens. Next local steps: a noisy/dense OCR fixture, a
repeated-failure loop guard, and a split `whisper.cpp` + small text planner.

Verdict from the earlier voice/raw-model benchmark still applies to audio:
LFM3-Omni-2B is slow cold, mangles task phrasing through ASR, and is
prompt-fragile. For clean screen-first text tasks on this hardware it is now
reliable (33/33 strict) but slower than the gateway (`5.64 s` median agent
latency vs `~0.8–2.2 s` gateway loops) because of Vulkan generation speed.

## 14. E2E test plan and evidence

| Test | Method | Observed result |
| --- | --- | --- |
| Unit selftest | `./build/vox-selftest` | `SELFTEST PASSED` — WAV layout, VAD two-utterance segmentation, noise rejection, short-blip rejection, OCR matching including filler words, utterance queue FIFO/drop-oldest/close |
| VAD on fixture | `./build/vox-notch --vad tests/fixtures/open_calculator.wav` | `SEGMENT 1 start_ms=20 end_ms=1660 dur_ms=1400`, `SEGMENTS 1` |
| Voice launch app | `--once tests/fixtures/open_calculator.wav`, espeak-ng audio via gateway | `launch(calculator)` + `done("Opened calculator.")` in one reply; KCalc process/window observed; overlay screenshot shows reply |
| Voice typing | xlog2 X11 event logger focused, `--once tests/fixtures/type_hello.wav` | xlog2 log: `KEY keysym=h…d` spelling `hello world`; `type` + `done` batched; total 2.22 s |
| Voice OCR click | GTK4 fixture window with `PRESS ME` button writing a marker file; `--once click_press_me.wav` | OCR matched `PRESS ME`, animated click at button, marker file written; total 3.55 s |
| Multi-step text task | `--task "Open calculator and calculate 12 times 8."` | Initial OCR snapshot attached; `launch` + `type("12*8")` + `done("96")` in one round trip; reply "96"; agent loop 2.24 s |
| Q&A overlay | `--task "What is 2 + 2?"` | `done("4")` in 0.98 s; screenshot shows notch with `4` |
| Continuous live listening (queued mid-task) | `PULSE_SOURCE=kilo_test.monitor vox-notch`; espeak `open_calculator.wav` followed 100 ms later by `qa_math.wav`, both played while the first task was still running | One process, no capture restart: VAD ended the second utterance at +4710 ms while task 1 was still running (first `AGENT done` at +7626 ms); the queued task started at +7626 ms and replied "4". First snapshot was `prefetched_during_speech` |
| Cursor visibility | KWin capture with `include-cursor: true` after animated click | Cursor arrow visible inside the target X11 window at the clicked coordinates; xlog2 reports root 875,500 for logical 700,400 (×1.25 physical) |
| Rate-limit handling | Exhaust anonymous free quota | Overlay shows concise limit message; raw error logged |
| Focus isolation | Overlay shown during typing/click tests | Keyboard/click events land in the targeted window; overlay never takes focus |
| Local-model eval | `RUNS=3 ./tests/eval-local.sh` with local LFM3-Omni-2B, strict marker checks | 33/33 pass, 11/11 tasks stable, 0 loops; median agent 5.64 s, p95 8.90 s (§13) |

Not yet verified/known limits:

- Free gateway vision (image input) is rejected upstream; text+OCR is used.
- `wl-copy` clipboard path for non-ASCII typing is implemented but not
  exercised E2E.
- Super/Alt+Tab combinations share the same modifier code path as verified
  Ctrl/Shift combos but were not individually asserted E2E.
- The screen recording of actual cursor motion was not captured as video;
  motion is verified by code plus cursor-included screenshots at targets.

## 15. Known limitations and improvement backlog

1. **Free-tier limits.** Anonymous gateway requests hit
   `PROMOTION_MODEL_LIMIT_REACHED` after a session of heavy use; the gateway
   asks users to sign up for a key (about 2 minutes). Set `KILO_API_KEY` or
   wait for the quota window. A background retry/cooldown indicator could be
   added.
2. **OCR is slower than capture.** ~0.7–2.1 s per full-screen pass depending on
   load; prefetch while the user speaks (and while the model thinks on later
   rounds) hides most of it. A cropped/reduced-resolution fast path or a native
   OCR library would cut it further. OCR quality depends on contrast and
   font size (`--psm 6` fixed button labels that `--psm 11` mangled).
3. **No screen grounding for coordinate clicks without OCR text.** Models must
   use `look`/`click_text`; free vision is unavailable upstream.
4. **Single monitor, KDE/KWin specific.** Capture uses KWin ScreenShot2; other
   Wayland compositors need a portal fallback.
5. **Latency variance from the gateway.** Same prompt/model ranges from ~0.8 s
   to 4.3 s occasionally; batching all calls into one reply is the main
   mitigation.
6. **Model prompt sensitivity.** The omni model sometimes answers a typing
   request with `done` containing the text; few-shot prompt examples and
   explicit tool naming reduced but do not eliminate this.
7. **Graceful shutdown.** SIGTERM exits immediately (uinput device and
   `parecord` are cleaned up by fd closure); an explicit signal handler that
   restores listening state/UI could be added.
8. **Placeholder protocol coverage.** Scrolling and non-ASCII paste paths need
   dedicated E2E fixtures.
9. **Offline model quality.** LFM3-Omni-2B on llama.cpp passes the clean
   local task eval (33/33 strict, §13) with a compact prompt and ordered
   batched few-shot examples, but cold prefill is slow, voice ASR mangles
   phrasing, and noisy real-desktop OCR can still trigger retry loops. The
   gateway remains the faster default. Next: evaluate a split `whisper.cpp` +
   small text planner, a noisy/dense OCR eval fixture, and a repeated-failure
   loop guard.

## 16. Deferred: spoken replies (TinyTTS)

Status: **deferred**, not implemented. The notch reply is text-only today.

Plan when picked up: speak the model's final `reply` with
[`tronghieuit/tiny-tts`](https://github.com/tronghieuit/tiny-tts) (Apache-2.0,
~1.6 M parameters, 3.4 MB FP16 ONNX, 44.1 kHz). Research so far:

- The npm package `tiny-tts@5.0.1` runs on Node (`onnxruntime-node`,
  `wavefile`) with a pure-JS G2P (CMU dictionary + small G2P model) and
  auto-downloads `tinytts.onnx` (~6 MB) from Hugging Face. No Python needed.
- Measured on this machine: ~0.4 s to require the package, ~2.7 s ONNX
  session init (with `onnxruntime-node` 1.19), then ~0.2–0.5 s to synthesize a
  short sentence. Startup dominates, so the plan is a persistent Node helper
  fed over stdin/stdout, not a process per reply.
- Playback can use `paplay`/`pw-play` (already available). Synthesis must run
  asynchronously so listening and the next task are not blocked.
- Would add `VOX_TTS=0|1` config, an install-time model/helper setup in
  `scripts/install-user.sh`, and failure handling that silently falls back to
  the text notch.

Why deferred: it adds a Node runtime dependency and ~300 MB of
`onnxruntime-node` install for ~0.2–0.5 s of speech per reply, while the
current priority is the voice-to-action latency and on-screen annotation
work.

## 17. Changelog

- **2026-12-19 — JSONL session records and analysis**
  - Every run appends to `sessions/` (gitignored) or `VOX_SESSION_DIR`:
    backend/model, utterances and transcripts, normalized Needle text,
    STT/plan/resolve/exec/tool timings, confidence, tool calls/results,
    refusals, replies, and totals. No audio, screenshots, or OCR text.
  - `scripts/analyze-sessions.py` aggregates sessions and reports latency,
    tool failures, unresolved targets, and refusal signals for harness
    improvements; `--json-out` writes the full report.
  - Selftest verifies the JSONL format and immediate flush.
- **2026-12-19 — VAD endpointing for background voices and noise**
  - The energy VAD now tracks the user's recent speech level. Audio that is
    speech-like but below 25% of that level no longer holds the utterance
    open; 700 ms of it ends the utterance, and the background tail is trimmed.
  - After an utterance, onset ignores quieter background voices until the room
    has been quiet for 2 s or the user speaks up again.
  - Selftest covers background chatter after speech (800 ms utterance instead
    of the 15 s cap), a quieter continuation of the same speaker (not cut),
    steady noise, and short blips.
- **2026-12-19 — optional Needle backend (#3)**
  - Added a fully local Cactus-based backend: Whistle STT, transcript
    normalization, Needle 3 five-tool planning with triggers/confidence
    gating, resolve-before-execute, and on-screen annotations.
  - Added pinned fetch script (engine + user-local libc++ runtime + weights),
    clang++/libc++ CMake integration, launcher option 3, `needle.env`, tests,
    and the strict fixture eval. Kilo/Local behavior is unchanged. Full detail:
    `docs/SPEC-NEEDLE.md` and `docs/NEEDLE-BENCH.md`.
- **2026-12-19 — stable voice path and no example copycat**
  - Voice utterances are transcribed and then run through the eval-verified
    text agent instead of being sent to the omni model directly; direct audio
    remains as the fallback when transcription fails.
  - The local few-shot set now includes a question→`done` exchange, and the
    local prompt says questions never need typing, clicks, keys or screen
    reads and that example text must not be copied. Reproduced failure:
    "capital of France?" used to call `type("Paris")`; it now answers with
    `done`.
  - STT prompt gained transcript examples ("what is two plus two"), which
    fixed the math fixture transcript.
- **2026-12-19 — on-screen annotations (`point`, `draw`, `note`)**
  - New fullscreen click-through Cairo annotation layer drawn over the desktop:
    animated point rings with pulse and arrow-to-label, circles, rectangles,
    arrows, lines and text callouts.
  - New agent tools `point` (OCR text or coordinates), `draw`
    (circle/rect/arrow/line) and `note` (text callout). Annotation tools do not
    invalidate the OCR cache, and their callouts are masked from later OCR
    snapshots.
  - `Screen::save_png` accepts extra mask rectangles and fills them with the
    surrounding colour instead of black, so masked callouts do not cut text
    lines and confuse OCR line detection.
- **2026-12-19 — voice-path latency: single slot, prefix warmup, shorter hangover**
  - `llama-server` now starts with `-np 1` (app and eval harness). The default
    four slots made consecutive requests miss the KV prefix cache, re-prefilling
    the static prompt at ~110 tok/s.
  - `Agent::warmup()` prefills the static prompt prefix (system + few-shot +
    tools) at live startup; `VOX_WARMUP=0` disables it.
  - VAD end-of-speech hangover 360 → 280 ms.
  - Added `--once <wav> --realtime` for honest voice-latency measurements and
    measured thread/KV-cache/flash-attention variants (only thread count 8
    changed anything, and it was slower).

- **2026-12-19 — local-model eval + screen-first flow fixes**
  - Added `vox-eval-window`, `tests/eval_report.py`, and `tests/eval-local.sh`:
    11 mouse-heavy/keyboard-heavy/mixed tasks with strict side-effect checks,
    repeated runs, per-task stability, median/p95 agent latency, snapshot vs
    model time, JSON results, and self-managed local `llama-server`.
  - Local backend now uses a compact LFM3-specific system prompt and ordered
    batched tool-call examples (keyboard multi-action, mouse multi-click,
    single-action last). This fixed plain-text replies, missing Return keys,
    and unrequested clicks/keys; local eval went from 6/27 to 33/33 strict
    passes with no loops.
  - KWin capture retries on startup and during OCR indexing to avoid
    transient `ScreenShot2` failures.
- **2026-12-19 — screen-first planning**
  - Every task now starts with a local OCR snapshot attached as the first
    content part before the model plans. The snapshot is prefetched when VAD
    detects speech start, so it is ready when speech ends; queued mid-task
    utterances and typed tasks capture it synchronously.
  - `click_text`/`look` reuse the valid snapshot cache; action tools still
    invalidate it. Later agent rounds prefetch OCR of the changed screen while
    the model thinks, joined before non-`done` tools.
  - System prompt updated with snapshot rules and a batched arithmetic example.
- **2026-12-19 — continuous listening and streaming speed pass**
  - Live capture moved to a dedicated thread feeding a bounded
    `UtteranceQueue`; a task worker consumes utterances sequentially while
    capture keeps running. Speech during a task is queued and executed
    immediately after the current task (verified E2E: second utterance ended
    mid-task at +4709 ms, queued task started 1 ms after the first task
    finished at +6581 ms).
  - Replaced per-request `curl` subprocesses with a reusable libcurl easy
    handle in `HttpClient` (keeps HTTP/TLS connections and DNS cache warm);
    `KILO_TIMEOUT_S` remains opt-in with the same extra 2 s slack.
  - `KiloClient` consumes SSE streams and dispatches each tool call as soon as
    its arguments form complete JSON; `Agent` executes tools inside the stream
    callback, overlapping actions with the remaining model generation.
  - Speculative OCR prefetch runs on every agent model round; non-`done` tools
    join it before accessing the screen, while `done` replies display without
    waiting for OCR. The screen cache is invalidated after actions.
  - Live shutdown closes the utterance queue, stops the managed local server,
    and exits via `_exit`; process teardown closes the uinput fds and the
    `parecord` child sets `PR_SET_PDEATHSIG(SIGKILL)` so it cannot outlive
    VoxNotch.
- **2026-12-19 — v0.1**
  - Initial C++20 implementation: live VAD capture, Kilo audio+tools client,
    uinput pointer/keyboard with animated cursor, KWin screenshot + OCR with
    text matching, GTK4 layer-shell notch overlay, agent tool loop.
  - Removed interactive KWin `queryWindowInfo` usage (blocks and prompts);
    replaced launch verification with a 280 ms focus settle.
  - Fixed evdev letter key mapping (scan-order table, not `KEY_A + offset`).
  - Fixed `parecord` pipe direction bug that broke live listening.
  - Fixed `gtk-launch` 5 s hang by waiting on the launcher process with stdio
    detached.
  - Switched OCR to `--psm 6`, added filler-word-tolerant matching and
    speculative OCR prefetch during model latency.
  - Added rate-limit friendly error handling, `--ocr` diagnostic mode, and
    `tests/test_window.cpp` fixture.
  - Removed fixed model request timeouts; `KILO_TIMEOUT_S` is opt-in.
  - Benchmarked LFM3-Omni-2B locally via llama.cpp (CPU and Vulkan): tool
    calling works only with a short prompt and `tool_choice: auto`; ASR and
    multi-step reliability are insufficient, so the gateway stays default
    (§13).
  - Added `scripts/install-user.sh` (user-local install, app launcher entries,
    optional login autostart off by default, env file, log rotation), a
    single-instance lock for live mode, and a 200 ms capture warmup skip so the
    stream startup transient no longer trips the VAD.
  - Added `LocalLlm`: VoxNotch launches the configured local `llama-server`
    with the benchmarked Vulkan flags and kills it on stop/crash
    (`PR_SET_PDEATHSIG(SIGKILL)` plus graceful-then-force `stop()`), with a
    `LOADING MODEL…` overlay phase and an install env template for local
    settings. The `vox-notch-stop` helper now waits for exit; local model
    replies with literal `done("...")` text are unwrapped.
  - Added a launch dialog to the installed `vox-notch` launcher with
    `1. Kilo (cloud, fast)` and `2. Local (on-device)`, backed by shared
    `env` plus `kilo.env`/`local.env` profiles. Cancel exits without starting;
    `VOX_BACKEND=kilo|local` skips the dialog; autostart uses Kilo without a
    prompt.
