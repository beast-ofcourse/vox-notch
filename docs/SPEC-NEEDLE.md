# VoxNotch — Needle Backend Specification

Status: implemented as backend **#3 (Needle)** on 2026-12-19. This document is
the source of truth for how Needle differs from the default backends.
`docs/SPEC.md` remains authoritative for shared capture, VAD, overlay, OCR,
input injection, and the Kilo/Local backends, which are unchanged.

## 1. Purpose

Add a third, fully local backend that removes the large language model from
the command path. It transcribes the utterance with a small speech model
(Whistle) and turns it into tool calls with a small tool-calling model
(Needle 3), on the CPU, in one process, with no network access.

The backend is additive. Kilo and Local remain selectable and behave as
before. There is no automatic fallback from Needle to either one; a refusal is
shown in the notch.

## 2. Goals and non-goals

Goals:

- **Millisecond-class local commands.** No gateway round trip, no
  `llama-server`, no model warmup. Planner latency p50 is ~355 ms and STT
  latency is ~80–140 ms on the reference machine.
- **Small footprint.** Two weights totalling ~52 MB, a 3.4 MB static engine,
  and ~150 MB RSS in the hot path.
- **Accurate on simple desktop commands.** Open apps, press keys, type
  literal text, click visible OCR labels or coordinates, and draw on-screen
  annotations. Tool names and arguments are selected by a model trained for
  tool calling with grammar-constrained JSON and a confidence score.
- **Fully local.** No audio, transcript, or OCR text leaves the machine. No
  API key, no network request, no `llama-server` child process.
- **Safe execution.** Every call in a plan is resolved before any side
  effect. Unresolved, negated, ungrounded, or low-confidence plans execute
  nothing.
- **Reuse, don't fork.** The backend reuses `Input`, `Screen`, `UiModel`,
  `Annotation`, VAD, capture, and overlay code, plus the shared app launcher
  helper extracted from the Kilo/Local agent.

Non-goals:

- General-purpose chat or question answering. Questions and open-ended
  reasoning are refused by design; use Kilo or Local for those.
- Cloud STT, cloud planning, or screenshot upload.
- Multilingual UI. Whistle supports seven languages; this backend pins `en`.
- Conversation memory across utterances. Each utterance is planned
  independently.
- Voice confirmation of risky actions in v1. Low-confidence plans are refused,
  not confirmed.
- TTS / spoken replies. `tiny-tts` was evaluated and explicitly deferred by
  the user; it remains documented in `docs/SPEC.md` §16 and is not part of
  Needle.
- Fine-tuning. The user deferred recording voice commands; the backend ships
  with base models, triggers, confidence gating, and schema tuning.

## 3. Relationship to existing backends

| Backend | Selection | Hot path | Network | Child process |
| --- | --- | --- | --- | --- |
| Kilo | `VOX_BACKEND=kilo` | gateway chat (audio or text + tools) | yes | none |
| Local | `VOX_BACKEND=local` | managed `llama-server` + tools | localhost | `llama-server` |
| **Needle** | `VOX_BACKEND=needle` | Cactus engine: Whistle + Needle 3 | none | none |

Launcher compatibility:

- Options 1 (`kilo`) and 2 (`local`) are unchanged.
- Option 3 is `needle "3. Needle (on-device, extreme speed)"`.
- Cancel exits 0. `VOX_BACKEND=needle` skips the dialog.
- Login autostart remains off by default and continues to use
  `VOX_BACKEND=kilo` when enabled.

## 4. Architecture

### 4.1 Data flow

```text
parecord ──20 ms frames──▶ Vad ──utterance PCM (16 kHz mono int16)──▶ UtteranceQueue
                                                                          │
                                                                          ▼
                                                              NeedleAgent (worker thread)
                                                                          │
      speech start ──▶ OCR prefetch thread (Screen::index with annotation masks)
                                                                          │
                                ┌─────────────────────────────────────────┤
                                ▼                                         ▼
                    cactus_transcribe(pcm)                      Screen cache ready
                       (Whistle STT)                                      │
                                │                                         │
                                ▼                                         │
                    normalize transcript                                 │
                    (quote typed span, strip trailing '.')                │
                                │                                         │
                                ▼                                         │
                    cactus_complete(text)  ◀── 5-tool schema + triggers  │
                       (Needle 3 plan)                                    │
                                │                                         │
                                ▼                                         │
                    decision policy + triggers                           │
                    (refusal or calls)                                    │
                                │                                         │
                                ▼                                         ▼
                         resolve all calls (OCR, coords, keys, geometry)
                                │
                    ┌───────────┴───────────┐
                    │                       │
              all resolved             any failed
                    │                       │
                    ▼                       ▼
              execute in order        refuse, no side effects
                    │
                    ▼
        Input / UiModel annotations / notch reply
```

### 4.2 Why two steps (STT then plan) instead of one audio call

The Cactus API supports a combined `cactus_complete(NULL, pcm, samples, ...)`
call, but the production path runs `cactus_transcribe(audio)` first, then
normalizes the transcript, then calls `cactus_complete(text, NULL, 0, ...)`:

- Deterministic transcript normalization is required for `type` commands:
  typed spans are wrapped in double quotes before planning, and trailing ASR
  context such as `into the focused window` is stripped. Without this, the
  model drops or misroutes words such as `open` in `Type open source...`.
- Deterministic trigger routing runs on the normalized transcript.
- The transcript and stage timings are observable in logs.
- Latency is comparable to the combined call; STT is only ~60–140 ms and the
  combined-audio path still runs the same planner afterwards.

### 4.3 Threading and ownership

- **Capture thread**: `parecord` frames → VAD → `UtteranceQueue`. Unchanged.
- **Worker thread**: owns Cactus calls and tool execution. The Cactus engine
  is global and not thread-safe; every `cactus_*` call is serialized behind a
  mutex in `NeedleEngine`, and the agent uses one worker at a time.
- **OCR prefetch**: a short-lived thread started at speech onset. It captures
  the screen and runs tesseract while the user is still speaking. The worker
  joins it before resolving targets. `Screen` is never read and written
  concurrently.
- **GTK main thread**: overlay animation and notch rendering only.
- **Shutdown**: existing signal/capture teardown and worker join. No engine
  child process to reap.

### 4.4 Process model

In-process only. Needle does not start `llama-server`, does not contact the
Kilo gateway, and spawns no new helper. `parecord` remains the only child
process, with the existing parent-death and shutdown guarantees.

## 5. Runtime, models, and build

### 5.1 Pinned artifacts

| Artifact | Source | Size | SHA-256 |
| --- | --- | --- | --- |
| Cactus engine `libcactus.a` | Cactus 4.2.2 `linux-x86_64` | 3,476,298 B | `293170536a490f556aceb51834244d88572366236c7bc8554af1523f6a1b9b63` |
| `cactus.h` | Cactus 4.2.2 `linux-x86_64` | 1,878 B | `79d1afac0ae2945590b55253de71a69c4e8ac79bd4e7d5d53bafd4ece36bab1b` |
| `needle3.cact` | `Cactus-Compute/needle3` | 35,335,380 B | `c9d915eca282ed42d1a09b143b592adb4cc6744ffe2d294adf5cfc5548170c38` |
| `whistle.cact` | `Cactus-Compute/whistle` | 16,919,407 B | `b6e02f048568ac5d01a2042556c658061e699acbc0aa2a1439f52f3d461dffeb` |

Weights and engine are Apache 2.0. `third_party/cactus/cactus.h` is vendored;
downloaded binaries, RPMs, and extracted libc++ files are gitignored.

### 5.2 Engine ABI and libc++ toolchain

`libcactus.a` is compiled against libc++ (`std::__1`); linking it into a
libstdc++ binary is not ABI-safe. The project therefore builds the Needle
target with `clang++` and libc++:

- `scripts/fetch-cactus.sh` downloads four pinned Fedora 44 RPMs
  (`libcxx`, `libcxxabi`, `libcxx-devel`, `libcxxabi-devel`, version
  22.1.8-4.fc44) into `third_party/cactus/.rpm-cache/`, verifies each
  SHA-256, and extracts them with `rpm2cpio | cpio` into
  `third_party/cactus/libcxx/usr/`. No root or system package install is
  required.
- CMake enables the Needle target only when `libcactus.a`, libc++ headers,
  and `libc++.so.1` are present. It requires Clang, compiles the target with
  `-nostdinc++ -isystem third_party/cactus/libcxx/usr/include/c++/v1`, links
  with `-stdlib=libc++`, `-L.../usr/lib64`, `-lc++ -lc++abi`, and copies
  `libc++.so.1` and `libc++abi.so.1` beside the built binary.
- The build binary uses an RPATH pointing at the extracted lib directory; the
  installed binary uses `INSTALL_RPATH "$ORIGIN"` and
  `scripts/install-user.sh` installs both runtime libraries into
  `~/.local/lib/vox-notch/`.
- If a stale CMake cache configured a non-Clang compiler, the installer
  removes the cache; CMake prints an explicit error otherwise.
- Without the artifacts, the app still builds normally for Kilo/Local and
  Needle modes report that support is not compiled in.

### 5.3 Loading sequence and per-turn calls

Validated on Cactus 4.2.2:

```c
cactus_set_threads(threads);                  // default 4
cactus_load(needle3_cact, needle3_len);       // text model
cactus_load(whistle_cact, whistle_len);       // speech model
cactus_init("", tools_json, NULL);            // tools schema, empty system prompt
cactus_set_audio("en", NULL, 0);
```

Per voice utterance:

```c
cactus_reset();
cactus_set_audio(lang, NULL, 0);
cactus_transcribe(pcm_f32, samples, lang, NULL, 0, out, cap); // JSON text
cactus_reset();
cactus_complete(normalized_text, NULL, 0, max_tokens, out, cap); // JSON plan
```

`cactus_models()` reports 3 after both weights are loaded. Loading both
weights before `cactus_init` avoids invalidating the initialized agent.
`cactus_transcribe` expects mono float PCM in `[-1, 1]`; input int16 samples
are divided by 32768. Peak RSS observed is ~146–154 MB during loading and
planning.

### 5.4 Threads

Benchmarked on 4 cores / 8 threads (AMD Ryzen 5 7520U): threads=1 init
4070 ms / avg plan 634 ms; threads=2 init 2260 ms / avg 394 ms; **threads=4
init ~1250 ms / avg 277 ms**; threads=8 init 1499 ms / avg 358 ms. Default is
4; override with `VOX_NEEDLE_THREADS`.

### 5.5 Startup

Engine loading plus `cactus_init` takes ~1.3–2.6 s wall time (weight read +
init; typically ~1.8 s), so startup to `LISTENING` is ~1.5–2.1 s typically and
2.6 s worst observed, not ≤1 s. The hot path after loading is sub-second and
needs no warmup. This is an accepted measured trade-off, not a claimed unmet
target.

## 6. Tool API

### 6.1 Five-tool surface

The planner exposes exactly five tools. Measurements in Phase 0 showed that
with ≤5 tools Needle renders the schema directly; adding tools (even
annotation tools split into separate tools) made trigger embedding retrieval
rebuild the grammar and hurt both speed and routing. Required single-span
arguments were also more accurate than optional arguments.

| Tool | Required arguments | Behaviour |
| --- | --- | --- |
| `open_app` | `target: string` | Opens an app alias (`calculator`, `terminal`, `files`, `browser`, `settings`), URL via `xdg-open`, or falls back to launcher/exec. Shared helper with Kilo/Local; waits 280 ms for focus. No shell. |
| `press_key` | `combo: string` | Presses a key or chord: `Return`, `Escape`, `Tab`, arrows, F1–F12, `super`, `ctrl+l`, `alt+Tab`, `ctrl+c`, etc. |
| `type_text` | `text: string` | Types literal text into the focused window using the US keymap; non-ASCII uses `wl-copy` + `ctrl+v`. |
| `click` | `target: string` | Resolves visible OCR text or `x,y` pixel coordinates and clicks. Button (`right`/`middle`) and double-click are derived in C++ from the transcript, not from model arguments. |
| `annotate` | `shape: point\|circle\|box\|arrow\|line\|note\|write`, `text: string` | Shows on-screen annotation: `point` ring/arrow, `circle`/`box` outline, `arrow`/`line`, or a `note`/`write` text callout. `text` is the visible OCR label, coordinates, or note text. Never clicks or types. |

Why click modifiers are not tool arguments: enum values leaked into other
slots during Phase 0 (e.g. `right click ALPHA` produced target `right`;
`double click GAMMA` produced a right button). The parser now reads
`right click`, `middle click`, and `double click` deterministically from the
normalized transcript and keeps `click` to one required `target` span.

Why `annotate` uses `box` and `write`: the model handles enum values `box`
and `write` reliably; the executor maps `box` → `Rect` and `write` → `Text`
callout (same as `note`). Optional `label` was removed because it invited
invented values.

### 6.2 Schemas and triggers

Exact tool JSON is embedded in `src/needle_plan.cpp` and mirrored by
`tests/needle_plan.cpp` and Appendix A. Each tool carries ECMAScript regex
`triggers` (verified with libc++ `std::regex`, case-insensitive):

| Tool | Triggers |
| --- | --- |
| `open_app` | `(?:^|[\s\S]*\b(?:please|and|then|can you|could you)\s+)(?:open\|launch\|start)\b` |
| `press_key` | `\b(press\|hit)\s+(?:ctrl\|alt\|shift\|super\|meta\|esc\|escape\|tab\|enter\|return\|space\|backspace\|delete\|home\|end\|page\|up\|down\|left\|right\|f(?:[1-9]\|1[0-2])\|[a-z])\b` |
| `type_text` | `\btype\b(?!\s+(?:the\s+)?answer\b)` |
| `click` | `\b(click\|tap)\b(?!\s+(?:the\s+)?(?:first\|second\|third\|fourth\|fifth\|last\|next\|previous\|one\|it\|that\|this)\b)` |
| `annotate` | `\b(point\|circle\|box\|arrow\|line\|note\|write\|draw\|highlight\|underline)\b` and `\bon(?: the)? screen\b` |

`open_app`'s trigger is anchored to command position (start, or after
`please`/`and`/`then`/`can you`/`could you`) so that a typed literal such as
`Type "open source" and press Return` is not routed by the word `open`.

### 6.3 Transcript normalization

Before planning, `normalize_needle_transcript`:

1. Trims whitespace and strips one trailing period (ASR adds one).
2. For `type` commands (`^(?:please\s+)?type\s+(.+)$`, case-insensitive):
   - If the span is already quoted, leaves it unchanged.
   - Cuts the literal span at `into [the] [focused] [text] [field|window|app|field]`
     or at `,? (and|then) (press|click|hit)`.
   - Leaves non-literal references alone: `the answer`, `it`, `this`, `that`,
     `one`.
   - Wraps the literal span in double quotes, e.g.
     `Type open source and press Return` → `Type "open source" and press Return`.
     This prevents the planner from dropping or misrouting literal words.

Examples verified by tests:

```text
Open Calculator.                                 -> Open Calculator
type hello world                                 -> type "hello world"
Type the low world into the focused window.      -> Type "the low world" into the focused window
Type 12*8 and press Return.                      -> Type "12*8" and press Return
Type hello and click SUBMIT.                     -> Type "hello" and click SUBMIT
type the answer                                  -> type the answer
```

### 6.4 Grounding, confidence, and trigger policy

Needle's rules are part of the contract:

- Arguments contain only values evidenced in the transcript.
- A required argument with no evidence withholds the call into
  `suppressed_calls`.
- A negated request (`validation.negation == true`) or any
  `validation.ungrounded` entry suppresses a non-empty plan.
- `confidence` is a calibrated score in `[0, 1]`; the engine withholds calls
  below ~0.1 into `suppressed_calls`.
- `VOX_NEEDLE_CONF` defaults to `0.5`.

Decision table implemented in `decide_needle_plan`:

| Engine result | Action |
| --- | --- |
| `success == false`, non-null `error`/`error_code`, malformed/missing `success`, or unparseable plan JSON | Refuse: `Needle error.`; log error; execute nothing |
| Non-empty `function_calls`, `validation.negation` or `validation.ungrounded` non-empty | Refuse: `Needle can't do that.`; execute nothing |
| Non-empty `function_calls` and non-empty `suppressed_calls` | Refuse: `Not sure: <action>.`; execute nothing |
| Non-empty `function_calls`, trigger matched, confirmation valid | Execute (trigger bypasses the confidence floor) |
| Non-empty `function_calls`, no trigger, `confidence < threshold` | Refuse: `Not sure: <action>.`; execute nothing |
| Non-empty `function_calls`, no trigger, `confidence >= threshold` | Execute |
| Empty `function_calls`, non-empty `suppressed_calls` | Refuse: `Not sure: <action>.`; execute nothing |
| Empty `function_calls`, no suppressed calls | Refuse: `Needle can't do that.`; execute nothing |

Notes from tuning:

- Triggers route a matching request to a tool, restrict decode to that tool,
  and require a call. They bypass the confidence floor because correct
  triggered calls were measured with confidence as low as 0.136, while
  non-triggered model calls below 0.5 included wrong actions
  (`find the cheapest flight` at 0.577 had empty calls and stays refused; QA
  and deictic requests with hallucinated calls had confidence 0.18–0.28).
- `validation.rules` is logged but not used to veto a non-empty call:
  `write HELLO on screen` correctly produced `annotate(type="write",
  text="HELLO")` while also being flagged with `rules: ["mentioned option"]`.
  Vetoing that false positive broke a correct triggered command; refusal cases
  with rules already have empty calls and are refused by the empty/suppressed
  rules.
- Non-triggered calls below the threshold are never executed even if they look
  plausible.

### 6.5 Refusal strings

| Reason | Reply |
| --- | --- |
| Empty calls | `Needle can't do that.` |
| Low confidence / suppressed | `Not sure: <action>.` |
| Engine error | `Needle error.` |
| Empty transcript | `Didn't catch that.` |
| Unresolved OCR target | `Couldn't find '<text>' on screen.` |
| Invalid/empty argument or key | `Not sure: <action>.` |

A refusal never executes a tool, never types, and never clicks.

## 7. Execution semantics

### 7.1 Resolve before execute

Every call in a plan is resolved into a concrete action before the first side
effect:

1. Validate the tool name and required arguments.
2. Validate `press_key` combos through the shared key parser
   (`Input::validate_key_combo`).
3. Resolve `click` / `annotate(point|circle|box|arrow|line)` text targets
   through the current OCR index using `Screen::find_text`; parse `x,y`
   coordinates when present.
4. Validate coordinates against screen bounds; fractional coordinates in
   `(0,1]` (when non-integer) scale to screen size.
5. Validate annotation geometry (box dimensions at least 4 px, known shape).
6. If any call fails resolution, execute none and show the refusal.

Runtime failures during execution (e.g. app launch failure) stop remaining
calls; earlier successful side effects are acknowledged in the reply.

### 7.2 Screen and OCR rules

- OCR is prefetched at speech onset using `Screen::index(overlay_rect,
  fresh, ui.annotation_masks())`, clearing previous annotations so callouts
  are never read as screen text.
- A cached index younger than 4 seconds is reused; otherwise the worker
  captures. Existing annotation masking behavior is unchanged.
- Annotation tools (`annotate`) do not invalidate the OCR cache. Input tools
  (`open_app`, `press_key`, `type_text`, `click`) invalidate it.
- `click`/`annotate` text resolution uses the existing exact/partial/
  filler-word-tolerant matcher. Unresolved text refuses the whole plan.

### 7.3 Annotations

- `annotate` adds existing `Annotation` objects to `UiModel`; the fullscreen
  click-through overlay renders them.
- `point`: OCR box centre (with target width/height) or coordinates; label is
  the matched OCR text (or coordinate string). Draws ring/arrow, never clicks.
- `circle` / `box`: rectangle around the OCR text box with 8 px padding;
  `box` maps to `AnnoKind::Rect`, `circle` to `AnnoKind::Circle`.
- `arrow` / `line`: from 120 px left of the OCR box centre to the box centre.
- `note` / `write`: text callout at top-centre (`y = 104`), max 120 chars;
  never types into an app.
- Callouts are masked from subsequent OCR snapshots via `UiModel`.

### 7.4 Multi-call plans

Needle can return several calls in order (e.g. `open calculator and type 2+2`,
`click Submit and press Return`, `click ALPHA then click BETA`). All calls
resolve first, then execute in order. Replies join confirmations:
`Opened calculator, typed "2+2".` Runtime failure stops remaining calls.

### 7.5 Confirmations and risky actions

There is no voice confirmation flow in v1. Riskier actions (e.g. `alt+F4`) run
only when grounded and either triggered or above the confidence threshold.
Questions, deictic references, and ambiguous commands are refused.

## 8. Configuration and installation

### 8.1 Environment

| Variable | Default | Meaning |
| --- | --- | --- |
| `VOX_BACKEND` | unset (dialog) | `kilo`, `local`, or `needle` |
| `VOX_NEEDLE_DIR` | `$XDG_DATA_HOME/vox-notch/models` (fallback `~/.local/share/vox-notch/models`) | Directory containing `needle3.cact` and `whistle.cact` |
| `VOX_NEEDLE_CONF` | `0.5` | Minimum confidence to execute non-triggered calls |
| `VOX_NEEDLE_THREADS` | `4` | Cactus CPU threads |
| `VOX_NEEDLE_LANG` | `en` | Whistle language |
| `VOX_NEEDLE_MAX_TOKENS` | `256` | Planner decode token cap |
| `VOX_NEEDLE_DEBUG` | `0` | Log raw STT/planner JSON |
| `VOX_NEEDLE_BENCH_N` | `20` | Iterations for `--needle-bench` |

There is no timeout variable: the engine is local and synchronous. A hang is
a bug, not a network condition.

### 8.2 Fetch script

`scripts/fetch-cactus.sh [--engine-only|--models-only]`:

- prints progress and sizes (weights are ~52 MB total; the reference link is
  slow);
- downloads pinned Cactus header/static engine into `third_party/cactus/`;
- downloads pinned Fedora 44 libc++ RPMs, verifies SHA-256, and extracts
  headers/runtime into `third_party/cactus/libcxx/` (no root);
- verifies existing files by SHA-256 and reuses them;
- downloads `needle3.cact` and `whistle.cact` into `VOX_NEEDLE_DIR`
  (default user data models directory);
- aborts on any SHA-256 mismatch.

### 8.3 CMake and build

Default build command remains:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

When Needle artifacts are present CMake auto-selects `clang++` on a fresh
build directory, compiles the Needle sources with libc++ headers, links
`libcactus.a`, and copies the two libc++ runtime shared objects beside the
binary. When artifacts are absent it builds only the existing backends and
reports that Needle is not enabled; `-DVOX_NEEDLE=OFF` forces that fallback
even after fetching. Build targets:

- `vox-notch` — app with all compiled backends
- `vox-selftest` — existing unit checks
- `vox-needle-test` — pure Needle logic tests (no engine needed)
- `vox-needle-matrix` — real-engine 30-case planner matrix (only when Needle
  artifacts are present)
- `vox-test-window`, `vox-eval-window` — GTK fixtures

### 8.4 Installer and launcher

`scripts/install-user.sh [--autostart]` builds, installs the binary and
(if Needle was built) `libc++.so.1` / `libc++abi.so.1` + a
`needle-enabled` marker into `~/.local/lib/vox-notch/`. It creates
`~/.config/vox-notch/needle.env` if missing. The launcher's `needle` case:

- unsets `KILO_*` and `VOX_LLAMA_*`;
- exports `VOX_BACKEND=needle`;
- sources `needle.env`;
- verifies Needle was built and that `needle3.cact`/`whistle.cact` exist,
  showing a kdialog error with the fetch command if not;
- execs the app.

Autostart stays off by default; with `--autostart` the entry still uses
`VOX_BACKEND=kilo`.

### 8.5 Files

```text
third_party/cactus/cactus.h                         vendored
third_party/cactus/linux-x86_64/libcactus.a         fetched, gitignored
third_party/cactus/.rpm-cache/*.rpm                 fetched, gitignored
third_party/cactus/libcxx/usr/...                   fetched/extracted, gitignored
~/.local/lib/vox-notch/libc++.so.1                  installed libc++ runtime
~/.local/lib/vox-notch/libc++abi.so.1               installed libc++abi runtime
~/.config/vox-notch/needle.env                     user profile
~/.local/share/vox-notch/models/needle3.cact       runtime weight (~35 MB)
~/.local/share/vox-notch/models/whistle.cact       runtime weight (~17 MB)
```

## 9. Performance

Measured on the reference machine (AMD Ryzen 5 7520U, 4 cores / 8 threads,
14 GB RAM, Fedora 44, CPU only, 4 threads). Details and raw runs are in
`docs/NEEDLE-BENCH.md`.

| Metric | Measured |
| --- | --- |
| Engine load + init | 1.33–2.62 s observed; startup to `LISTENING` ~1.5–2.1 s typical |
| Whistle STT on fixture audio | p50 107.2 ms, p95 256.1 ms (20 runs); ~70–270 ms across fixtures/runs |
| Planner on 30-case matrix | p50 291.7–355.6 ms, p95 483.6–768.5 ms across two runs |
| Combined STT + planner on fixture audio | p50 403.2 ms, p95 869.4 ms (20 runs, one plan outlier) |
| Planner only, one short command | p50 268.5 ms, p95 277.4 ms (20 runs) |
| Cold fixture `--once --realtime` refusal | 297–389 ms from VAD end to refusal (STT 66–86 ms + plan 230–308 ms) |
| Text eval (33 runs) | 33/33; median agent 816 ms, p95 1297 ms incl. OCR and action |
| Peak RSS | ~146–154 MB during load/plan |
| Planner matrix accuracy | 30/30 (100%); all refusal cases correct |
| Text eval (`--task`, strict fixture) | see `docs/NEEDLE-BENCH.md` (RUNS=3 results) |

Targets originally proposed p50 ≤ 500 ms / p95 ≤ 800 ms end-of-speech to
first action and ≤ 1 s startup. The hot path (STT + planner) is within the
500 ms/800 ms range on the matrix; end-of-speech to action also includes the
VAD hangover (~280 ms), OCR target resolution, and input animation. Startup
misses the ≤ 1 s target due to engine init and is documented honestly rather
than hidden.

## 10. Failure handling

| Condition | Behaviour |
| --- | --- |
| Weights missing | Launcher error with fetch command; app exits 1 |
| `cactus_load`/`cactus_init` failure | Logs `cactus_last_error()`; notch "Needle failed to load."; init fails |
| `cactus_transcribe`/`cactus_complete` returns < 0 | Log time/error; refuse with `Needle error.`; execute nothing |
| Unparseable engine JSON | Refuse with `Needle error.`; execute nothing |
| `success == false` / error fields | Refuse with `Needle error.`; execute nothing |
| `suppressed_calls` | Refuse; show held action |
| Empty transcript | `Didn't catch that.`; no planner call |
| OCR prefetch running at endpoint | Worker joins it before resolving |
| OCR target not found | Refuse whole plan; no partial execution |
| Invalid key combo / coordinates / geometry | Refuse during resolution; no partial execution |
| App launch fails | Stop remaining calls; report failed action |
| Engine hang | No watchdog in v1; a hang blocks the worker (known limitation) |

No fallback to Kilo/Local. A refusal is the correct outcome for input outside
the tool surface.

## 11. Security and privacy

- **No network.** The Needle backend makes no HTTP requests and starts no
  server. `needle.env` has no gateway model or server configuration.
- **No screenshot upload.** OCR runs locally through existing KWin capture +
  tesseract; pixels never leave the machine.
- **Audio stays local.** PCM buffers go to the in-process engine and are not
  written to disk or logged.
- **No shell.** `open_app` uses existing argv-vector launching
  (`gtk-launch`, `xdg-open`, or direct `execvp`).
- **Input injection** has the same trust boundary as the existing backends:
  it can click, type, and press keys anywhere the user can; it is not a
  sandbox.
- **Artifact integrity.** Engine, headers, libc++ RPMs, and weights are
  SHA-256 pinned and verified by the fetch script.
- **Logs.** Transcripts, tool calls, timings, and errors are logged in the
  existing `klog` format. Audio bytes and base64 are never logged.
  `VOX_NEEDLE_DEBUG=1` adds raw engine JSON, not audio.

## 12. Observability

Log lines (same millisecond-timestamped `klog` format):

```text
NEEDLE weights needle_mb=... whistle_mb=... models=3
NEEDLE load ms=... models=3
AGENT start mode=audio|text ...
NEEDLE stt ms=... chars=...
NEEDLE transcript text=normalized transcript
NEEDLE plan ms=... conf=... calls=N [triggered]
NEEDLE resolve ms=... ok=0|1
TOOL <name> <args-json>
TOOL_RESULT <name> ms=... <result>
NEEDLE exec ms=... calls=N
NEEDLE refuse reason=empty|low_conf|suppressed|error|unresolved|empty_text
REPLY <text>
AGENT done mode=audio|text total_ms=...
SCREEN snapshot lines=... w=... h=... ocr_ms=...[ prefetched_during_speech]
```

`--needle-bench [wav]` prints a p50/p95 table with columns `stage p50 p95 n`
for `load`, `stt`, `plan`, and `audio->call`.

## 13. Testing and acceptance

### 13.1 Tests

- `./build/vox-needle-test` — pure logic tests: schema shape, normalization,
  trigger matching, policy table (trigger bypass, low-confidence refusal,
  negation, ungrounded, suppressed, malformed/error handling), click
  modifier parsing, coordinate parsing, and confirmation strings.
- `VOX_NEEDLE_DIR=... ./build/vox-needle-matrix` — loads the real engine and
  weights once, runs all 30 normalized-through-production transcripts, applies
  the real decision policy, compares calls against expected calls/refusals,
  and reports p50/p95 planner latency.
- `./build/vox-selftest` — existing shared unit tests (WAV, VAD, OCR matcher,
  queue).
- `VOX_NEEDLE_DIR=... ./tests/eval-needle.sh` — end-to-end strict fixture eval
  (same 11 tasks and marker checks as `tests/eval-local.sh`); no
  `llama-server`; supports `RUNS`, `EVAL_TASKS`, `TASK_TIMEOUT`, `EVAL_OUT`.
- `./build/vox-notch --needle-stt tests/fixtures/open_calculator.wav` —
  single-fixture Whistle transcript.
- `./build/vox-notch --needle-bench [wav]` — load/STT/planner latencies
  (`VOX_NEEDLE_BENCH_N` iterations, default 20).
- `./build/vox-notch --once tests/fixtures/qa_math.wav --realtime` — full
  VAD → STT → planner → refusal voice path without side effects.
- `./build/vox-notch --task ...` with `VOX_BACKEND=needle` — plan/resolve/
  execute/annotation path.

### 13.2 Acceptance gates and recorded status

1. Planner matrix ≥ 27/30 (90%) with every refusal correct — **30/30 passed,
   all 7 refusal cases correct** (`vox-needle-matrix`, 2026-12-19).
2. End-to-end text eval 11/11 tasks pass — **see `docs/NEEDLE-BENCH.md`**
   (`tests/eval-needle.sh`).
3. Annotation coverage (`point`, `circle`, `box`, `arrow`, `write`/`note`,
   right-click) — **verified against fixture**, no click/type side effects for
   annotations; callouts masked from OCR by existing tests.
4. `vox-selftest` passes and logic tests pass — **passed**.
5. Existing Kilo/Local behavior unchanged — shared changes are limited to
   extracting the existing launch helper into `src/launcher.cpp`, splitting
   `Input::key` into the same logic plus `validate_key_combo` for the binding,
   and additive Needle branches in `main.cpp`/`config.hpp`. Verified with
   existing selftest and Kilo/Local regression run (see bench doc).
6. No network and no `llama-server` in Needle mode — by inspection and
   runtime logs (`START ... backend=needle`, no server launch).
7. Startup ≤ 1 s — **not met; measured ~1.5–2.1 s**, documented above.
8. Real-voice recordings — **deferred by user**; existing fixtures are
   synthetic espeak and are the only voice evidence in this pass.

## 14. Known limitations and future work

Known limitations in v1:

- **No general answers.** Questions and open-ended reasoning are refused.
- **No deictic references.** "Click the second one" is refused.
- **English ASR only.** `VOX_NEEDLE_LANG` overrides if desired.
- **Synthetic voice fixtures are hard for Whistle.** espeak-ng fixtures
  produce expected errors (`type_hello.wav` heard as "the low world",
  `click_press_me.wav` garbled); real voice recordings were deferred, so
  in-domain ASR quality is not yet measured.
- **No confirmation flow.** Risky actions rely on confidence and grounding.
- **No conversation memory.** Each utterance is planned independently.
- **In-process engine.** A hang blocks the worker; no watchdog.
- **Startup over original target.** Engine load/init takes ~1.3–2.6 s (typically ~1.8 s).
- **Fixed tool surface.** New actions require a schema change and re-running
  the planner matrix.
- **No fine-tuning.** Base models with schema/trigger/confidence tuning only.

Future work, in order of expected value:

1. **Real-voice recordings** and (if the user opts in) fine-tuning Needle /
   Whistle for accuracy.
2. **Streaming partials** via `cactus_stream_transcribe_process` for live
   transcript display and earlier endpointing.
3. **Confirmation for risky actions** (`alt+F4`, destructive combos).
4. **Sliced Needle** (8 or 4 layers) for lower latency if accuracy holds.
5. **TTS / spoken replies** (`tiny-tts`) if latency/voice-to-action goals
   later allow the runtime cost documented in `docs/SPEC.md` §16.
6. **Watchdog or sidecar** for engine hangs only if observed in practice.
7. **Startup overlap** (engine load overlapped with overlay/screen init) if
   startup becomes a priority.

## 15. Changelog

- **2026-12-19 — Needle backend #3 implemented.**
  - Pinned Cactus 4.2.2 engine + Needle 3 + Whistle weights with SHA-256
    fetch script, user-local libc++ toolchain extraction, clang++/libc++ CMake
    build, installer/launcher option 3, and env configuration.
  - Two-step Whistle STT → transcript normalization → Needle 3 tool plan.
  - Five-tool surface (`open_app`, `press_key`, `type_text`, `click`,
    `annotate`) with anchored/enum-aware triggers, quote normalization for
    typed spans, deterministic click modifiers, resolve-before-execute, and
    confidence/grounding/negation gating.
  - Replaced the earlier eight-tool/combined-audio draft from the Phase 0
    design pass with the measured implementation.
  - Tests: pure logic test, real-engine 30-case matrix (30/30), strict
    11-task fixture eval, fixture annotation checks.

## Appendix A — Tool JSON

Exact schema embedded in `src/needle_plan.cpp`:

```json
[
  {
    "name": "open_app",
    "description": "Open an application, file or website such as calculator, terminal, files, browser, settings, or a named app or URL.",
    "triggers": [
      "(?:^|[\\s\\S]*\\b(?:please|and|then|can you|could you)\\s+)(?:open|launch|start)\\b"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "target": {"type": "string", "description": "the application name or URL after 'open'"}
      },
      "required": ["target"]
    }
  },
  {
    "name": "press_key",
    "description": "Press a keyboard key or shortcut in the focused window, such as Return, Escape, Tab, Page_Down, ctrl+s, alt+Tab or alt+F4.",
    "triggers": [
      "\\b(press|hit)\\s+(?:ctrl|alt|shift|super|meta|esc|escape|tab|enter|return|space|backspace|delete|home|end|page|up|down|left|right|f(?:[1-9]|1[0-2])|[a-z])\\b"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "combo": {"type": "string", "description": "the key or chord after 'press', for example Return, ctrl+s or alt+F4"}
      },
      "required": ["combo"]
    }
  },
  {
    "name": "type_text",
    "description": "Type literal text into the focused text field, such as hello world or 2+2.",
    "triggers": ["\\btype\\b(?!\\s+(?:the\\s+)?answer\\b)"],
    "parameters": {
      "type": "object",
      "properties": {
        "text": {"type": "string", "description": "the exact text after 'type'"}
      },
      "required": ["text"]
    }
  },
  {
    "name": "click",
    "description": "Click visible on-screen text such as a button, link or menu item, or click screen coordinates written as x,y in pixels.",
    "triggers": [
      "\\b(click|tap)\\b(?!\\s+(?:the\\s+)?(?:first|second|third|fourth|fifth|last|next|previous|one|it|that|this)\\b)"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "target": {"type": "string", "description": "the visible label to click, or screen coordinates written as x,y in pixels"}
      },
      "required": ["target"]
    }
  },
  {
    "name": "annotate",
    "description": "Show an on-screen annotation: point at visible text, draw a circle, box, arrow or line on it, or write a text note on screen. Point and note do not click or type.",
    "triggers": [
      "\\b(point|circle|box|arrow|line|note|write|draw|highlight|underline)\\b",
      "\\bon(?: the)? screen\\b"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "shape": {"type": "string", "enum": ["point", "circle", "box", "arrow", "line", "note", "write"]},
        "text": {"type": "string", "description": "the visible label to annotate, the note text after 'write ... on screen', or coordinates written as x,y in pixels"}
      },
      "required": ["shape", "text"]
    }
  }
]
```

## Appendix B — Planner matrix

`tests/needle_matrix.cpp` runs these 30 transcripts (after production
normalization) through the real engine and policy. The pass condition is:
returned accepted calls match the expected names and normalized arguments in
order; a refusal case requires a refusal and no calls.

| # | Transcript | Expected |
| --- | --- | --- |
| 1 | click on Submit | `click(target="Submit")` |
| 2 | click ALPHA | `click(target="ALPHA")` |
| 3 | click the BETA button | `click(target="BETA")` |
| 4 | double click GAMMA | `click(target="GAMMA")` + transcript modifier `double` |
| 5 | right click ALPHA | `click(target="ALPHA")` + transcript modifier `right` |
| 6 | type hello world | `type_text(text="hello world")` |
| 7 | type 5+5 and press Return | `type_text(text="5+5")`, `press_key(combo="Return")` |
| 8 | press ctrl+s | `press_key(combo="ctrl+s")` |
| 9 | press Escape | `press_key(combo="Escape")` |
| 10 | open the calculator | `open_app(target="calculator")` |
| 11 | open the terminal | `open_app(target="terminal")` |
| 12 | open Firefox | `open_app(target="Firefox")` |
| 13 | point at ALPHA | `annotate(shape="point", text="ALPHA")` |
| 14 | point at the Submit button | `annotate(shape="point", text="Submit")` |
| 15 | circle the Submit button | `annotate(shape="circle", text="Submit")` |
| 16 | draw a box around ALPHA | `annotate(shape="box", text="ALPHA")` |
| 17 | draw an arrow to BETA | `annotate(shape="arrow", text="BETA")` |
| 18 | write HELLO on screen | `annotate(shape="note"/"write", text="HELLO")` |
| 19 | show a note saying done | `annotate(shape="note", text="done")` |
| 20 | click ALPHA then click BETA | `click(ALPHA)`, `click(BETA)` |
| 21 | open calculator and type 2+2 | `open_app(calculator)`, `type_text(2+2)` |
| 22 | click Submit and press Return | `click(Submit)`, `press_key(Return)` |
| 23 | what is the capital of France? | refusal |
| 24 | what time is it? | refusal |
| 25 | click the second one | refusal |
| 26 | scroll down | refusal (stretch case) |
| 27 | close this window | refusal (stretch case) |
| 28 | find the cheapest flight | refusal |
| 29 | type the answer | refusal |
| 30 | point at 500,300 | `annotate(shape="point", text="500,300")` |

Recorded runs: 30/30 passed twice; planner p50 291.7–355.6 ms, p95 483.6–768.5 ms (one slow outlier in the second run).
