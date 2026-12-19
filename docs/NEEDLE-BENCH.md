# Needle Backend Benchmarks

Measured 2026-12-19 on the reference machine:

- AMD Ryzen 5 7520U (4 cores / 8 threads, Zen 2), Radeon 610M, 14 GB RAM
- Fedora 44, KDE Plasma 6 Wayland, CPU only, 4 Cactus threads
- Cactus 4.2.2, Needle 3 (`needle3.cact`), Whistle (`whistle.cact`)
- Clang 22.1.8 with libc++ 22.1.8 headers/runtime extracted from Fedora RPMs
- Weights at the time of measurement: `/tmp/opencode/cactus-spike`; the
  default runtime directory is `~/.local/share/vox-notch/models`

No number below is copied from a model card. Fixture voice audio is synthetic
espeak-ng; real-voice recordings were deferred by the user.

## 1. Planner matrix (real engine + production policy)

```bash
VOX_NEEDLE_DIR=... ./build/vox-needle-matrix
```

| Metric | Result |
| --- | --- |
| Cases passed | **30/30 (100%)** |
| Refusal cases correct | 7/7 |
| Planner p50 | 291.7–355.6 ms (two runs) |
| Planner p95 | 483.6–768.5 ms (two runs) |
| Accepted-call confidence range | 0.1361 – 0.8060 |
| Refused-call confidence range | 0.0291 – 0.5681 |

All accepted calls matched the expected tool names and normalized arguments
(including multi-call plans and `point at 500,300`). Refusals covered questions,
deictic references, `scroll down`, `close this window`, ungrounded asks,
`type the answer`, and `find the cheapest flight`.

## 2. Strict end-to-end text eval

```bash
VOX_NEEDLE_DIR=... RUNS=3 ./tests/eval-needle.sh
```

Same 11 tasks and strict side-effect checks as `tests/eval-local.sh`, using the
fullscreen GTK fixture, real `/dev/uinput` input, and `--task` text through the
Needle plan → resolve → execute path. No `llama-server` is started.

| Group | Tasks | Passed runs | Median agent | p95 agent |
| --- | --- | --- | --- | --- |
| mouse | 5 | 15/15 | 822 ms | 1495 ms |
| keyboard | 5 | 15/15 | 796 ms | 958 ms |
| mixed | 1 | 3/3 | 862 ms | 924 ms |
| **overall** | **11** | **33/33** | **816 ms** | **1297 ms** |

All 11 tasks were stable across 3 runs (100% strict reliability), with no tool
loops. `agent_ms` starts after engine load and includes OCR snapshot, planning,
resolution, and input; wall time per run is about 2.6–3.8 s including the
~1.3–2.6 s engine load and fixture startup.

## 3. Stage benchmarks

### 3.1 Audio fixture through STT + planner

```bash
VOX_NEEDLE_DIR=... VOX_NEEDLE_BENCH_N=20 \
  ./build/vox-notch --needle-bench tests/fixtures/open_calculator.wav
```

| Stage | p50 | p95 | n |
| --- | --- | --- | --- |
| load | 2615.3 ms | 2615.3 ms | 1 |
| STT | 107.2 ms | 256.1 ms | 20 |
| plan | 291.5 ms | 627.5 ms | 20 |
| audio → call | 403.2 ms | 869.4 ms | 20 |

The plan p95 here includes one slow outlier; the 30-case matrix above is the
more stable planner distribution (p95 483.6 ms).

### 3.2 Planner only

```bash
VOX_NEEDLE_DIR=... VOX_NEEDLE_BENCH_N=20 ./build/vox-notch --needle-bench
```

| Stage | p50 | p95 | n |
| --- | --- | --- | --- |
| load | 1330.7 ms | 1330.7 ms | 1 |
| plan | 268.5 ms | 277.4 ms | 20 |

Planner latency varies with input length and call count; the matrix (30 mixed
commands) and this single short command bracket the observed range.

### 3.3 Full voice path (VAD → Whistle → planner → refusal)

```bash
VOX_BACKEND=needle VOX_NEEDLE_DIR=... \
  ./build/vox-notch --once tests/fixtures/qa_math.wav --realtime
```

Three runs (from VAD end to reply, `AGENT done total_ms`):

| Run | STT | Plan | Total from VAD end | Reply |
| --- | --- | --- | --- | --- |
| 1 | 66 ms | 230 ms | 297 ms | `Not sure: type "two plus two".` |
| 2 | 66 ms | 235 ms | 302 ms | same refusal |
| 3 | 86 ms | 232 ms | 319 ms | same refusal |

An earlier run measured 389 ms (STT 79 ms, plan 308 ms). No click or typing is
performed. The VAD end-of-speech hangover (~280 ms) is not included in these
numbers; add it when comparing to acoustic end of speech.

## 4. ASR fixtures (Whistle)

```bash
VOX_NEEDLE_DIR=... ./build/vox-notch --needle-stt tests/fixtures/<name>.wav
```

| Fixture | STT | Transcript |
| --- | --- | --- |
| `open_calculator.wav` | 152 ms | `Open Calculator.` |
| `qa_math.wav` | 159 ms | `What is two plus two?` |
| `type_hello.wav` | 201 ms | `Type the low world into the focused window.` |
| `click_press_me.wav` | 273 ms | `Click Vermont on Martin's breast meat.` |

These are espeak-ng synthetic voices, which Whistle handles poorly; the numbers
measure latency, not real-world ASR quality. Earlier runs measured 66–138 ms
for the same fixtures, so short-command STT is roughly 70–270 ms depending on
fixture and CPU state.

## 5. Annotations (fixture window)

Each command ran through `VOX_BACKEND=needle ./build/vox-notch --task ...`:

| Spoken command | Planner call | Reply | Side effects |
| --- | --- | --- | --- |
| `point at ALPHA` | `annotate(shape="point", text="ALPHA")` | Pointed at "ALPHA". | none |
| `draw a box around BETA` | `annotate(shape="box", text="BETA")` | Drew a box around "BETA". | none |
| `write HELLO on screen` | `annotate(shape="write", text="HELLO")` | Wrote "HELLO" on screen. | none |
| `right click ALPHA` | `click(target="ALPHA")` + transcript modifier `right` | Right-clicked "ALPHA". | one click at ALPHA |

`validation.rules` flagged `mentioned option` for the correct `write` call; the
policy logs but does not veto on rules (see spec §6.4). Previous callouts are
masked from OCR by the existing `UiModel::annotation_masks` path.

## 6. Regression checks (shared code)

| Check | Result |
| --- | --- |
| `./build/vox-selftest` | PASSED |
| `./build/vox-needle-test` | PASSED |
| `./tests/e2e.sh` (local checks) | PASSED (VAD fixture 1 segment; desktop/gateway tests skipped without `KILO_E2E=1`) |
| `RUNS=1 EVAL_TASKS=click_alpha,type_hello,press_ctrl_s ./tests/eval-local.sh` | 3/3 PASSED (17105/4751/5150 ms agent) |
| Kilo `--task "Click the ALPHA button."` on fixture | PASSED, click marker `ALPHA`, reply `Clicked the ALPHA button.` (2556 ms agent) |

## 7. Startup and memory

| Metric | Result |
| --- | --- |
| Engine load + init | 1.33 s, 1.75 s, 2.62 s observed (`--needle-bench` runs) |
| Startup to `LISTENING` | ~1.5–2.1 s typical; 2.6 s worst observed |
| Peak RSS | ~146–154 MB during load/plan |

The original ≤1 s startup target is not met because `cactus_init` and weight
loading dominate; the hot path needs no warmup. Overlapping engine load with
overlay/screen initialization is listed as future work.

## 8. Reproduction notes

- Fetch everything: `./scripts/fetch-cactus.sh`
- Build: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j`
- The 30-case matrix and strict eval need a Wayland session for the eval
  fixture (`vox-needle-matrix` itself needs no display).
- Raw eval JSON is written to `build/eval-needle-results.json`.
