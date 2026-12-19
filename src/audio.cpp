#include "audio.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "proc.hpp"

std::string make_wav(const std::vector<int16_t>& pcm, int rate) {
    const uint32_t data_bytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
    const uint32_t riff_size = 36 + data_bytes;
    const uint32_t byte_rate = static_cast<uint32_t>(rate) * 2;
    std::string w;
    w.reserve(44 + data_bytes);
    auto put32 = [&](uint32_t v) { w.append(reinterpret_cast<const char*>(&v), 4); };
    auto put16 = [&](uint16_t v) { w.append(reinterpret_cast<const char*>(&v), 2); };
    w.append("RIFF", 4);
    put32(riff_size);
    w.append("WAVEfmt ", 8);
    put32(16);
    put16(1);
    put16(1);
    put32(static_cast<uint32_t>(rate));
    put32(byte_rate);
    put16(2);
    put16(16);
    w.append("data", 4);
    put32(data_bytes);
    w.append(reinterpret_cast<const char*>(pcm.data()), data_bytes);
    return w;
}

bool decode_wav_16k(const std::string& path, std::vector<int16_t>& out, std::string& err) {
    ProcResult pr = run_capture({"ffmpeg", "-v", "error", "-i", path, "-f", "s16le", "-ac", "1",
                                 "-ar", "16000", "-"},
                                "", 30000);
    if (pr.exit_code != 0 || pr.out.size() < 2) {
        err = "ffmpeg decode failed: " + (pr.err.empty() ? "exit " + std::to_string(pr.exit_code) : pr.err);
        return false;
    }
    size_t n = pr.out.size() / 2;
    out.resize(n);
    std::memcpy(out.data(), pr.out.data(), n * 2);
    return true;
}

bool LiveCapture::start(std::string& err) {
    stop();
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        err = std::string("pipe: ") + std::strerror(errno);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        err = std::string("fork: ") + std::strerror(errno);
        close(p[0]);
        close(p[1]);
        return false;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() == 1) _exit(1);
        int out = fcntl(p[1], F_DUPFD, 3);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        if (out >= 0) dup2(out, STDOUT_FILENO);
        close(p[0]);
        close(p[1]);
        if (out >= 0) close(out);
        if (devnull >= 0) close(devnull);
        execlp("parecord", "parecord", "--raw", "--format=s16le", "--rate=16000", "--channels=1",
               "--latency-msec=20", static_cast<char*>(nullptr));
        _exit(127);
    }
    close(p[1]);
    pid_ = pid;
    fd_ = p[0];
    return true;
}

void LiveCapture::stop() {
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
    if (pid_ > 0) {
        kill(pid_, SIGTERM);
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
        pid_ = -1;
    }
}

bool LiveCapture::read_frame(int16_t out[kFrameSamples]) {
    uint8_t* dst = reinterpret_cast<uint8_t*>(out);
    size_t need = kFrameSamples * sizeof(int16_t);
    size_t got = 0;
    while (got < need) {
        ssize_t n = read(fd_, dst + got, need - got);
        if (n > 0) {
            got += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

void Vad::reset() {
    pr_pos_ = 0;
    pr_count_ = 0;
    noise_ = 30.0;
    speech_run_ = 0;
    active_ = false;
    silence_run_ = 0;
    soft_run_ = 0;
    speech_level_ = 0.0;
    last_level_ = 0.0;
    quiet_run_ = 0;
    voiced_samples_ = 0;
    voiced_frames_ = 0;
    utt_.clear();
}

void Vad::push_preroll(const int16_t* frame) {
    std::memcpy(preroll_[pr_pos_], frame, kFrameSamples * sizeof(int16_t));
    pr_pos_ = (pr_pos_ + 1) % kPrerollFrames;
    if (pr_count_ < kPrerollFrames) ++pr_count_;
}

std::vector<int16_t> Vad::take_utterance() { return std::move(utt_); }

Vad::Kind Vad::feed(const int16_t* frame) {
    double sum = 0.0;
    for (int i = 0; i < kFrameSamples; ++i) sum += static_cast<double>(frame[i]) * frame[i];
    double rms = std::sqrt(sum / kFrameSamples);
    last_rms_ = rms;
    double th = threshold();

    if (!active_) {
        if (rms < th) {
            noise_ += 0.02 * (rms - noise_);
            noise_ = std::clamp(noise_, 15.0, 500.0);
            speech_run_ = 0;
            if (++quiet_run_ >= 100) last_level_ = 0.0;
            push_preroll(frame);
            return Kind::None;
        }
        quiet_run_ = 0;
        // After the user speaks, ignore quieter background voices until the
        // room has been quiet for a while or the user speaks up again.
        if (last_level_ > 0.0 && rms < last_level_ * kSpeechLevelRatio) {
            speech_run_ = 0;
            push_preroll(frame);
            return Kind::None;
        }
        push_preroll(frame);
        ++speech_run_;
        if (speech_run_ < kOnsetFrames) return Kind::None;
        active_ = true;
        silence_run_ = 0;
        soft_run_ = 0;
        speech_level_ = rms;
        utt_.clear();
        utt_.reserve(kSampleRate * 3);
        int n = std::min(pr_count_, kPrerollFrames);
        for (int i = 0; i < n; ++i) {
            int idx = (pr_pos_ - n + i + kPrerollFrames * 2) % kPrerollFrames;
            utt_.insert(utt_.end(), preroll_[idx], preroll_[idx] + kFrameSamples);
        }
        voiced_samples_ = utt_.size();
        voiced_frames_ = speech_run_;
        return Kind::Started;
    }

    utt_.insert(utt_.end(), frame, frame + kFrameSamples);
    // A background voice can stay above the absolute noise threshold even
    // after the user stops. Only energy comparable to the user's own speech
    // keeps the utterance open; quieter speech-like frames run a second,
    // longer hangover that is trimmed off the final utterance.
    double speech_floor = std::max(th, speech_level_ * kSpeechLevelRatio);
    if (rms > speech_floor) {
        silence_run_ = 0;
        soft_run_ = std::max(0, soft_run_ - 4);
        voiced_samples_ = utt_.size();
        ++voiced_frames_;
        speech_level_ = speech_level_ * 0.9 + rms * 0.1;
    } else if (rms > th) {
        ++soft_run_;
    } else {
        ++silence_run_;
    }
    if (silence_run_ >= kSilenceFrames || soft_run_ >= kSoftFrames ||
        utt_.size() >= static_cast<size_t>(kMaxSamples)) {
        size_t keep = std::min(utt_.size(), voiced_samples_ + static_cast<size_t>(kTailFrames) * kFrameSamples);
        utt_.resize(keep);
        active_ = false;
        speech_run_ = 0;
        silence_run_ = 0;
        soft_run_ = 0;
        pr_count_ = 0;
        pr_pos_ = 0;
        if (voiced_frames_ < kMinVoicedFrames) {
            utt_.clear();
            voiced_frames_ = 0;
            return Kind::None;
        }
        last_level_ = speech_level_;
        return Kind::Ended;
    }
    return Kind::None;
}
