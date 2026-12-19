#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "audio.hpp"
#include "screen.hpp"
#include "session_log.hpp"
#include "utterance_queue.hpp"

static int failures = 0;
#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            ++failures;                                                       \
        } else {                                                              \
            printf("ok   %s\n", #cond);                                       \
        }                                                                     \
    } while (0)

namespace {

void append_silence(std::vector<int16_t>& pcm, double seconds) {
    size_t n = static_cast<size_t>(seconds * kSampleRate);
    pcm.insert(pcm.end(), n, 0);
}

void append_noise(std::vector<int16_t>& pcm, double seconds, double rms) {
    // Deterministic pseudo-noise.
    uint32_t state = 12345;
    size_t n = static_cast<size_t>(seconds * kSampleRate);
    for (size_t i = 0; i < n; ++i) {
        state = state * 1664525u + 1013904223u;
        double u = (static_cast<double>(state >> 8) / 16777216.0) * 2.0 - 1.0;
        pcm.push_back(static_cast<int16_t>(u * rms * std::sqrt(3.0)));
    }
}

void append_tone(std::vector<int16_t>& pcm, double seconds, double amp, double freq = 220.0) {
    size_t n = static_cast<size_t>(seconds * kSampleRate);
    for (size_t i = 0; i < n; ++i) {
        double t = static_cast<double>(i) / kSampleRate;
        pcm.push_back(static_cast<int16_t>(amp * std::sin(2.0 * M_PI * freq * t)));
    }
}

int run_vad(const std::vector<int16_t>& pcm, std::vector<size_t>& durations) {
    Vad vad;
    durations.clear();
    size_t pos = 0;
    while (pos + kFrameSamples <= pcm.size()) {
        if (vad.feed(pcm.data() + pos) == Vad::Kind::Ended)
            durations.push_back(vad.take_utterance().size());
        pos += kFrameSamples;
    }
    int16_t z[kFrameSamples] = {0};
    for (int i = 0; i < 40; ++i)
        if (vad.feed(z) == Vad::Kind::Ended) durations.push_back(vad.take_utterance().size());
    return static_cast<int>(durations.size());
}

}  // namespace

int main() {
    // 1. WAV container
    {
        std::vector<int16_t> pcm(1600, 1234);
        std::string wav = make_wav(pcm);
        CHECK(wav.size() == 44 + 3200);
        CHECK(wav.compare(0, 4, "RIFF") == 0);
        CHECK(wav.compare(8, 8, "WAVEfmt ") == 0);
        uint32_t riff_size = 0, data_size = 0;
        std::memcpy(&riff_size, wav.data() + 4, 4);
        std::memcpy(&data_size, wav.data() + 40, 4);
        CHECK(riff_size == 36 + 3200);
        CHECK(data_size == 3200);
    }

    // 2. VAD finds two separate utterances and trims trailing silence.
    {
        std::vector<int16_t> pcm;
        append_silence(pcm, 0.30);
        append_tone(pcm, 0.60, 6000);
        append_silence(pcm, 0.55);
        append_tone(pcm, 0.40, 5000);
        append_silence(pcm, 0.60);
        std::vector<size_t> durs;
        int n = run_vad(pcm, durs);
        CHECK(n == 2);
        if (n == 2) {
            double d0 = durs[0] * 1000.0 / kSampleRate;
            double d1 = durs[1] * 1000.0 / kSampleRate;
            printf("     utterance durations: %.0f ms, %.0f ms\n", d0, d1);
            CHECK(d0 > 650 && d0 < 950);
            CHECK(d1 > 450 && d1 < 750);
        }
    }

    // 3. VAD ignores steady background noise until loud speech arrives.
    {
        std::vector<int16_t> pcm;
        append_noise(pcm, 1.0, 55.0);
        append_tone(pcm, 0.45, 3500);
        append_noise(pcm, 0.6, 55.0);
        std::vector<size_t> durs;
        int n = run_vad(pcm, durs);
        CHECK(n == 1);
        if (n == 1) {
            double d = durs[0] * 1000.0 / kSampleRate;
            printf("     noisy utterance duration: %.0f ms\n", d);
            CHECK(d > 450 && d < 800);
        }
    }

    // 4. Background chatter after the user stops is trimmed and ends quickly.
    {
        std::vector<int16_t> pcm;
        append_silence(pcm, 0.30);
        append_tone(pcm, 0.60, 6000);
        append_tone(pcm, 3.0, 500);
        append_silence(pcm, 0.60);
        std::vector<size_t> durs;
        int n = run_vad(pcm, durs);
        CHECK(n == 1);
        if (n == 1) {
            double d = durs[0] * 1000.0 / kSampleRate;
            printf("     utterance with background chatter: %.0f ms\n", d);
            CHECK(d > 550 && d < 1300);
        }
    }

    // 5. A quieter continuation of the same speaker is not cut off.
    {
        std::vector<int16_t> pcm;
        append_silence(pcm, 0.20);
        append_tone(pcm, 0.40, 6000);
        append_tone(pcm, 0.80, 3000);
        append_silence(pcm, 0.50);
        std::vector<size_t> durs;
        int n = run_vad(pcm, durs);
        CHECK(n == 1);
        if (n == 1) {
            double d = durs[0] * 1000.0 / kSampleRate;
            printf("     quieter continuation duration: %.0f ms\n", d);
            CHECK(d > 1050 && d < 1500);
        }
    }

    // 6. Very short blips are discarded.
    {
        std::vector<int16_t> pcm;
        append_silence(pcm, 0.2);
        append_tone(pcm, 0.06, 7000);
        append_silence(pcm, 0.6);
        std::vector<size_t> durs;
        CHECK(run_vad(pcm, durs) == 0);
    }

    // 7. OCR text matching on a synthetic index.
    {
        ScreenIndex idx;
        OcrLine l;
        l.parts = {{"Build", 150, 540, 40, 18}, {"auto", 195, 540, 38, 18}, {"Deploy", 240, 540, 50, 18}};
        l.text = "Build auto Deploy";
        l.x = 150; l.y = 540; l.w = 140; l.h = 18;
        idx.lines.push_back(l);
        TextMatch m = Screen::find_text(idx, "Deploy");
        CHECK(m.found && m.text == "Deploy" && m.x == 265 && m.y == 549);
        TextMatch m2 = Screen::find_text(idx, "build auto");
        CHECK(m2.found && m2.x == 191 && m2.y == 549);
        TextMatch m3 = Screen::find_text(idx, "missing");
        CHECK(!m3.found);
        TextMatch m4 = Screen::find_text(idx, "Dep");
        CHECK(m4.found && m4.text == "Deploy");
        TextMatch m5 = Screen::find_text(idx, "says build auto");
        CHECK(m5.found && m5.text == "Build auto");
        TextMatch m6 = Screen::find_text(idx, "button Deploy");
        CHECK(m6.found && m6.text == "Deploy");
    }

    // 8. Session log writes parseable JSONL and flushes every event.
    {
        std::string dir = "/tmp/vox-session-test-" + std::to_string(getpid());
        setenv("VOX_SESSION_DIR", dir.c_str(), 1);
        SessionLog log;
        std::string err;
        CHECK(log.open("test", "unit-model", &err));
        log.event("alpha", {{"n", 1}});
        log.event("beta", {{"text", "hello"}});
        std::string path = log.path();
        log.close();
        std::ifstream f(path);
        std::string line;
        int lines = 0;
        bool parsed = true;
        while (std::getline(f, line)) {
            nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.contains("kind") || !j.contains("seq")) parsed = false;
            ++lines;
        }
        CHECK(lines == 4);
        CHECK(parsed);
        std::filesystem::remove_all(dir);
        unsetenv("VOX_SESSION_DIR");
    }

    // 9. Utterance queue preserves order, drops the oldest item when full, and
    //    unblocks a waiting consumer when closed.
    {
        UtteranceQueue q(2);
        std::vector<int16_t> out;
        CHECK(q.push({1, 2}));
        CHECK(q.push({3, 4}));
        CHECK(!q.push({5, 6}));
        CHECK(q.pop(out));
        CHECK((out == std::vector<int16_t>{3, 4}));
        CHECK(q.pop(out));
        CHECK((out == std::vector<int16_t>{5, 6}));
        q.close();
        CHECK(!q.push({7, 8}));
        CHECK(!q.pop(out));
    }

    printf(failures ? "SELFTEST FAILED (%d)\n" : "SELFTEST PASSED\n", failures);
    return failures ? 1 : 0;
}
