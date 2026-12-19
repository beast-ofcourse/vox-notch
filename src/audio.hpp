#pragma once

#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

constexpr int kSampleRate = 16000;
constexpr int kFrameSamples = 320;  // 20 ms at 16 kHz

std::string make_wav(const std::vector<int16_t>& pcm, int rate = kSampleRate);
bool decode_wav_16k(const std::string& path, std::vector<int16_t>& out, std::string& err);

// Continuous 16 kHz mono PCM stream from the default PulseAudio/PipeWire source.
class LiveCapture {
public:
    ~LiveCapture() { stop(); }
    bool start(std::string& err);
    void stop();
    bool read_frame(int16_t out[kFrameSamples]);

private:
    pid_t pid_ = -1;
    int fd_ = -1;
};

// Energy VAD with adaptive noise floor, pre-roll, hangover and relative
// speech-level endpointing for background chatter.
class Vad {
public:
    enum class Kind { None, Started, Ended };

    Kind feed(const int16_t* frame);
    std::vector<int16_t> take_utterance();
    double last_rms() const { return last_rms_; }
    void reset();

private:
    static constexpr int kPrerollFrames = 8;      // 160 ms
    static constexpr int kSilenceFrames = 14;     // 280 ms hangover
    static constexpr int kSoftFrames = 35;        // 700 ms of speech-like but quiet audio
    static constexpr int kOnsetFrames = 2;        // 40 ms above threshold
    static constexpr int kTailFrames = 4;         // 80 ms kept after last voiced frame
    static constexpr int kMinVoicedFrames = 6;    // 120 ms of actual speech
    static constexpr int kMaxSamples = kSampleRate * 15;
    static constexpr double kSpeechLevelRatio = 0.25;

    void push_preroll(const int16_t* frame);
    double threshold() const { return noise_ * 3.2 > 120.0 ? noise_ * 3.2 : 120.0; }

    int16_t preroll_[kPrerollFrames][kFrameSamples]{};
    int pr_pos_ = 0;
    int pr_count_ = 0;
    double noise_ = 30.0;
    double last_rms_ = 0.0;
    int speech_run_ = 0;
    bool active_ = false;
    int silence_run_ = 0;
    int soft_run_ = 0;
    double speech_level_ = 0.0;
    double last_level_ = 0.0;
    int quiet_run_ = 0;
    size_t voiced_samples_ = 0;
    int voiced_frames_ = 0;
    std::vector<int16_t> utt_;
};
