#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "agent.hpp"
#include "audio.hpp"
#include "config.hpp"
#include "input.hpp"
#include "kilo.hpp"
#include "local_llm.hpp"
#include "overlay.hpp"
#include "screen.hpp"
#include "ui.hpp"
#include "utterance_queue.hpp"
#include "util.hpp"

namespace {

int instance_lock_fd = -1;

// Held for process lifetime so only one live listener runs.
bool claim_single_instance() {
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    std::string dir = (runtime && *runtime) ? runtime : "/tmp";
    std::string path = dir + "/vox-notch-" + std::to_string(getuid()) + ".lock";
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        klog("WARN lock open failed: %s", path.c_str());
        return true;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return false;
    }
    instance_lock_fd = fd;
    return true;
}

void print_usage() {
    fprintf(stderr,
            "vox-notch - minimal voice computer-use assistant (Kilo gateway + KDE/Wayland)\n"
            "\n"
            "Usage: vox-notch [options]\n"
            "  (no options)         listen continuously on the microphone and execute voice tasks\n"
            "  --once <wav>         run one utterance WAV through VAD + agent, show overlay, exit\n"
            "  --realtime           with --once: replay the WAV at real time to measure voice latency\n"
            "  --wavs <a.wav,b.wav> replay several WAV utterances back-to-back, then exit\n"
            "  --task <text>        run a text task (no audio), show overlay, exit\n"
            "  --stt <wav>          transcribe a WAV through the Kilo gateway and exit\n"
            "  --vad <wav>          run only the VAD on a WAV and print detected segments\n"
            "  --ocr                print the OCR text lines of the current screen and exit\n"
            "  --linger <ms>        keep the overlay visible after the reply in one-shot modes (default 600)\n"
            "  --help               show this help\n"
            "\n"
            "Environment: KILO_BASE_URL, KILO_API_KEY (optional), KILO_MODEL, KILO_STT_MODEL, KILO_MAX_STEPS,\n"
            "             KILO_TIMEOUT_S (0 or unset = no request timeout), VOX_LLAMA_SERVER, VOX_LLAMA_MODEL,\n"
            "             VOX_LLAMA_MMPROJ (optional managed local llama.cpp server)\n");
}

void feed_silence(Vad& vad, int frames) {
    int16_t z[kFrameSamples] = {0};
    for (int i = 0; i < frames; ++i) vad.feed(z);
}

// Replays a 16 kHz WAV through the VAD, handing every detected utterance to the agent.
int replay_wav(Agent& agent, UiModel& ui, Vad& vad, const std::string& path, bool realtime) {
    std::vector<int16_t> pcm;
    std::string err;
    if (!decode_wav_16k(path, pcm, err)) {
        klog("ERROR %s: %s", path.c_str(), err.c_str());
        return -1;
    }
    klog("REPLAY file=%s samples=%zu dur_ms=%.0f%s", path.c_str(), pcm.size(),
         pcm.size() * 1000.0 / kSampleRate, realtime ? " realtime" : "");
    int segments = 0;
    size_t pos = 0;
    while (pos + kFrameSamples <= pcm.size()) {
        Vad::Kind ev = vad.feed(pcm.data() + pos);
        pos += kFrameSamples;
        if (realtime) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (ev == Vad::Kind::Started) {
            klog("VAD speech_start");
            ui.set_phase(Phase::Hearing);
            agent.prefetch_on_speech();
        } else if (ev == Vad::Kind::Ended) {
            auto utt = vad.take_utterance();
            klog("VAD speech_end dur_ms=%.0f", utt.size() * 1000.0 / kSampleRate);
            ui.set_phase(Phase::Thinking, "understanding…");
            agent.run_audio(utt);
            ui.set_phase(Phase::Listening, "");
            ++segments;
        }
    }
    // Flush a trailing utterance that is still open at end of file.
    int16_t z[kFrameSamples] = {0};
    for (int i = 0; i < 30; ++i) {
        Vad::Kind ev = vad.feed(z);
        if (ev == Vad::Kind::Ended) {
            auto utt = vad.take_utterance();
            klog("VAD speech_end dur_ms=%.0f", utt.size() * 1000.0 / kSampleRate);
            ui.set_phase(Phase::Thinking, "understanding…");
            agent.run_audio(utt);
            ui.set_phase(Phase::Listening, "");
            ++segments;
        }
    }
    return segments;
}

int run_vad_only(const std::string& path) {
    std::vector<int16_t> pcm;
    std::string err;
    if (!decode_wav_16k(path, pcm, err)) {
        fprintf(stderr, "vad: %s\n", err.c_str());
        return 1;
    }
    Vad vad;
    int segments = 0;
    size_t start = 0;
    size_t pos = 0;
    auto process = [&](const int16_t* f) {
        size_t t_ms = pos * 1000 / kSampleRate;
        Vad::Kind ev = vad.feed(f);
        pos += kFrameSamples;
        if (ev == Vad::Kind::Started) start = t_ms;
        if (ev == Vad::Kind::Ended) {
            auto utt = vad.take_utterance();
            ++segments;
            printf("SEGMENT %d start_ms=%zu end_ms=%zu dur_ms=%.0f\n", segments, start, t_ms,
                   utt.size() * 1000.0 / kSampleRate);
        }
    };
    while (pos + kFrameSamples <= pcm.size()) process(pcm.data() + pos);
    int16_t z[kFrameSamples] = {0};
    for (int i = 0; i < 40; ++i) process(z);
    printf("SEGMENTS %d\n", segments);
    return 0;
}

int run_stt_only(KiloClient& kilo, const std::string& path) {
    std::vector<int16_t> pcm;
    std::string err;
    if (!decode_wav_16k(path, pcm, err)) {
        fprintf(stderr, "stt: %s\n", err.c_str());
        return 1;
    }
    std::string wav = make_wav(pcm);
    auto [text, ms] = kilo.transcribe_wav(wav, err);
    if (!err.empty() && text.empty()) {
        fprintf(stderr, "stt error: %s\n", err.c_str());
        return 1;
    }
    printf("%s\n", text.c_str());
    klog("STT ms=%ld chars=%zu", ms, text.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);

    std::string mode = "live";
    std::string operand;
    std::vector<std::string> wavs;
    int linger_ms = 600;
    bool realtime = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                fprintf(stderr, "missing value for %s\n", name);
                exit(2);
            }
            return argv[++i];
        };
        if (a == "--help" || a == "-h") {
            print_usage();
            return 0;
        } else if (a == "--once") {
            mode = "once";
            operand = need("--once");
        } else if (a == "--wavs") {
            mode = "wavs";
            std::string list = need("--wavs");
            size_t s = 0;
            while (s <= list.size()) {
                size_t c = list.find(',', s);
                if (c == std::string::npos) c = list.size();
                std::string item = trim(list.substr(s, c - s));
                if (!item.empty()) wavs.push_back(item);
                if (c == list.size()) break;
                s = c + 1;
            }
        } else if (a == "--task") {
            mode = "task";
            operand = need("--task");
        } else if (a == "--stt") {
            mode = "stt";
            operand = need("--stt");
        } else if (a == "--vad") {
            mode = "vad";
            operand = need("--vad");
        } else if (a == "--ocr") {
            mode = "ocr";
        } else if (a == "--linger") {
            linger_ms = atoi(need("--linger").c_str());
        } else if (a == "--realtime") {
            realtime = true;
        } else {
            fprintf(stderr, "unknown option: %s\n", a.c_str());
            print_usage();
            return 2;
        }
    }

    if (mode == "live" && !claim_single_instance()) {
        klog("ALREADY running");
        return 0;
    }

    if (mode == "vad") return run_vad_only(operand);

    if (mode == "ocr") {
        Screen screen;
        std::string err;
        if (!screen.init(err)) {
            fprintf(stderr, "ocr: %s\n", err.c_str());
            return 1;
        }
        const ScreenIndex& idx = screen.index({}, true);
        fprintf(stderr, "ocr: %dx%d lines=%zu ms=%ld\n", idx.w, idx.h, idx.lines.size(), idx.ms);
        for (const auto& l : idx.lines) {
            printf("%4d,%4d %4dx%-3d  %s\n", l.x, l.y, l.w, l.h, l.text.c_str());
        }
        return 0;
    }

    Config cfg = Config::from_env();
    KiloClient kilo(cfg);
    LocalLlm local_llm(cfg.llm);
    if (mode == "stt") {
        std::string llm_err;
        if (!local_llm.start(llm_err)) {
            klog("ERROR local model: %s", llm_err.c_str());
            fprintf(stderr, "stt: %s\n", llm_err.c_str());
            return 1;
        }
        return run_stt_only(kilo, operand);
    }

    // Fork from the main thread so the server's parent-death signal tracks the
    // process lifetime, and let it load while the UI initializes.
    std::string llm_launch_err;
    bool llm_launched = local_llm.launch(llm_launch_err);

    UiModel ui;
    Screen screen;
    std::string err;
    if (!screen.init(err)) {
        klog("ERROR screen: %s", err.c_str());
        return 1;
    }
    ui.set_screen(screen.width(), screen.height());

    Input input;
    if (!input.init(screen.width(), screen.height(), err)) {
        klog("ERROR input: %s", err.c_str());
        return 1;
    }

    Overlay overlay(ui);
    if (!overlay.init()) {
        klog("ERROR overlay init failed");
        input.shutdown();
        return 1;
    }

    if (!cfg.llm.server.empty()) {
        if (!llm_launched) {
            klog("ERROR local model: %s", llm_launch_err.c_str());
            ui.set_reply("Local model failed to start. See llama-server.log.");
            ui.set_phase(Phase::Listening, "");
        } else {
            ui.set_phase(Phase::Loading, "starting local model…");
        }
    }

    klog("START mode=%s model=%s screen=%dx%d", mode.c_str(), cfg.model.c_str(), screen.width(), screen.height());
    Agent agent(cfg, kilo, input, screen, ui);

    auto quit_after_linger = [&] {
        if (linger_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(linger_ms));
        ui.request_quit();
    };

    auto wait_local_model = [&]() -> bool {
        if (cfg.llm.server.empty()) return true;
        if (!llm_launched) return false;
        std::string llm_err;
        if (local_llm.wait_ready(llm_err)) return true;
        klog("ERROR local model: %s", llm_err.c_str());
        ui.set_reply("Local model failed to start. See llama-server.log.");
        ui.set_phase(Phase::Listening, "");
        return false;
    };

    UtteranceQueue queue(8);
    std::thread worker;
    if (mode == "live") {
        worker = std::thread([&] {
            if (!wait_local_model()) return;
            agent.warmup();
            ui.set_phase(Phase::Listening, "");
            klog("LISTEN ready");
            std::thread listener([&] {
                std::string cap_err;
                for (;;) {
                    LiveCapture cap;
                    if (!cap.start(cap_err)) {
                        klog("ERROR capture: %s", cap_err.c_str());
                        std::this_thread::sleep_for(std::chrono::milliseconds(500));
                        continue;
                    }
                    // Skip the stream's startup transient so it cannot trip the VAD.
                    int16_t warmup[kFrameSamples];
                    bool warmed = true;
                    for (int i = 0; i < 10; ++i) {
                        if (!cap.read_frame(warmup)) {
                            warmed = false;
                            break;
                        }
                    }
                    if (warmed) klog("CAPTURE ready");
                    Vad vad;
                    int16_t frame[kFrameSamples];
                    while (cap.read_frame(frame)) {
                        Vad::Kind ev = vad.feed(frame);
                        if (ev == Vad::Kind::Started) {
                            klog("VAD speech_start");
                            ui.set_phase(Phase::Hearing);
                            agent.prefetch_on_speech();
                        } else if (ev == Vad::Kind::Ended) {
                            auto utt = vad.take_utterance();
                            klog("VAD speech_end dur_ms=%.0f", utt.size() * 1000.0 / kSampleRate);
                            if (!queue.push(std::move(utt)))
                                klog("WARN utterance dropped (queue full or closing)");
                        }
                    }
                    klog("WARN capture stream ended; restarting");
                    cap.stop();
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }
            });
            listener.detach();
            std::vector<int16_t> utt;
            while (queue.pop(utt)) agent.run_audio(utt);
        });
    } else {
        worker = std::thread([&] {
            if (!wait_local_model()) {
                quit_after_linger();
                return;
            }
            ui.set_phase(Phase::Listening, "");
            if (mode == "task") {
                agent.run_text(operand);
            } else if (mode == "once") {
                Vad vad;
                int n = replay_wav(agent, ui, vad, operand, realtime);
                klog("REPLAY done segment_count=%d", n);
            } else if (mode == "wavs") {
                for (size_t i = 0; i < wavs.size(); ++i) {
                    if (i > 0) {
                        Vad gap;
                        feed_silence(gap, 20);
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    }
                    Vad vad;
                    int n = replay_wav(agent, ui, vad, wavs[i], false);
                    klog("REPLAY done file=%s segment_count=%d", wavs[i].c_str(), n);
                }
            }
            klog("WORKER finished");
            quit_after_linger();
        });
    }

    overlay.run();
    ui.request_quit();
    queue.close();
    if (mode == "live") {
        local_llm.stop();
        klog("EXIT");
        // Detached live threads may still be blocked in capture or network I/O;
        // process teardown closes the uinput devices and kills parecord.
        _exit(0);
    }
    if (worker.joinable()) worker.join();
    local_llm.stop();
    input.shutdown();
    klog("EXIT");
    return 0;
}
