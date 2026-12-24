#include "nawa/audio/wakenet.h"

#include "nawa/audio/wake_runtime.h"

#include <nlohmann/json.hpp>

#ifdef NAWA_WITH_ORT
#include <onnxruntime_cxx_api.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace nawa {
namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;

struct FftTables {
    std::array<int, 512> bitrev{};
    std::array<double, 256> cosT{};
    std::array<double, 256> sinT{};

    FftTables() {
        for (int i = 0; i < 512; ++i) {
            unsigned int x = static_cast<unsigned int>(i);
            unsigned int r = 0;
            for (int b = 0; b < 9; ++b) {
                r = (r << 1U) | (x & 1U);
                x >>= 1U;
            }
            bitrev[static_cast<size_t>(i)] = static_cast<int>(r);
        }
        for (int k = 0; k < 256; ++k) {
            const double angle = -2.0 * kPi * static_cast<double>(k) / 512.0;
            cosT[static_cast<size_t>(k)] = std::cos(angle);
            sinT[static_cast<size_t>(k)] = std::sin(angle);
        }
    }
};

const FftTables& fftTables() {
    static const FftTables tables;
    return tables;
}

double hzToMel(double hz) {
    return 2595.0 * std::log10(1.0 + hz / 700.0);
}

double melToHz(double mel) {
    return 700.0 * (std::pow(10.0, mel / 2595.0) - 1.0);
}

bool isFiniteNumber(double v) {
    return std::isfinite(v) != 0;
}

class UnconfiguredError {};

class ReasonError : public std::runtime_error {
public:
    explicit ReasonError(const char* reason) : std::runtime_error(reason) {}
};

void logDiagnostic(const char* reason) {
    if (reason != nullptr && reason[0] != '\0') {
        std::fprintf(stderr, "[wakenet] %s\n", reason);
    }
}

}  // namespace

struct WakeNet::Impl {
    static constexpr int kSampleRate = 16000;
    static constexpr int kFftSize = 512;
    static constexpr int kWindowSamples = 19200;
    static constexpr int kHopSamples = 1600;
    static constexpr int kFrameLength = 320;
    static constexpr int kFrameHop = 160;
    static constexpr int kNumFrames = 119;
    static constexpr int kNumMel = 40;
    static constexpr int kNumBins = 257;  // 0..256 inclusive
    static constexpr int kEmbeddingSize = 64;
    static constexpr int kFeatureCount = kNumMel * kNumFrames;  // 4760
    static constexpr int kSpeechBlockSamples = 160;       // 10 ms at 16 kHz
    static constexpr int kSpeechSearchBlocks = 40;        // last 400 ms
    static constexpr double kSpeechRmsThreshold = 0.005;  // valid speech block
    static constexpr int64_t kHitToleranceSamples = 160;  // at most 1 frame
    static constexpr int64_t kReloadCheckIntervalSamples =
        static_cast<int64_t>(kSampleRate) * 5;

    struct Config {
        std::string model;
        std::filesystem::path modelPath;
        double threshold = 0.98;
        bool enabled = false;
        bool hasProfile = false;
        std::array<double, kEmbeddingSize> profile{};
        double profileNorm = 0.0;
        double similarity = 0.8;
        int version = 1;
    };

    struct ActiveFileState {
        bool exists = false;
        std::filesystem::file_time_type mtime{};
    };

    Config cfg_;

    bool ready_ = false;
    bool enabled_ = false;
    bool hasProfile_ = false;
    int version_ = 0;
    float score_ = 0.0f;
    float similarity_ = 0.0f;
    uint64_t frames_ = 0;
    uint64_t hitsCount_ = 0;

    std::array<double, kFrameLength> hann_{};
    std::array<std::array<double, kNumBins>, kNumMel> filters_{};

    std::vector<float> ring_;
    size_t ringPos_ = 0;
    int64_t totalSamples_ = 0;
    int consecutiveHigh_ = 0;
    bool armed_ = true;
    std::deque<int64_t> pendingHits_;

    bool learningEnabled_ = false;
    std::string reloadDirectory_;
    bool watchedActiveExists_ = false;
    std::filesystem::file_time_type watchedActiveMtime_{};
    int64_t nextReloadCheckSample_ = 0;

    std::vector<float> window_;
    std::array<double, kFeatureCount> logMel_{};
    std::vector<float> features_;
    bool logMelValid_ = false;
    int64_t lastLogMelTotalSamples_ = 0;

#ifdef NAWA_WITH_ORT
    std::unique_ptr<Ort::Env> env_;
    std::unique_ptr<Ort::Session> session_;
    std::string inputName_;
    std::string probName_;
    std::string embeddingName_;
#endif

    Impl()
        : ring_(static_cast<size_t>(kWindowSamples), 0.0f),
          window_(static_cast<size_t>(kWindowSamples), 0.0f),
          features_(static_cast<size_t>(kFeatureCount), 0.0f) {
        initTables();
    }

    void initTables() {
        // numpy.hanning(320): symmetric Hann window, denominator M - 1.
        const double denom = static_cast<double>(kFrameLength - 1);
        for (int n = 0; n < kFrameLength; ++n) {
            hann_[static_cast<size_t>(n)] =
                0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(n) / denom);
        }

        // HTK mel scale with 42 uniformly spaced points from 0 Hz to 8000 Hz,
        // producing 40 triangular filters. Evaluate triangles at actual FFT bin Hz.
        constexpr int kMelPoints = 42;
        const double melLow = hzToMel(0.0);
        const double melHigh = hzToMel(8000.0);
        std::array<double, kMelPoints> edgeHz{};
        for (int i = 0; i < kMelPoints; ++i) {
            const double mel =
                melLow + (melHigh - melLow) * static_cast<double>(i) /
                             static_cast<double>(kMelPoints - 1);
            edgeHz[static_cast<size_t>(i)] = melToHz(mel);
        }

        for (int m = 0; m < kNumMel; ++m) {
            const double left = edgeHz[static_cast<size_t>(m)];
            const double center = edgeHz[static_cast<size_t>(m + 1)];
            const double right = edgeHz[static_cast<size_t>(m + 2)];
            for (int b = 0; b < kNumBins; ++b) {
                const double hz =
                    static_cast<double>(b) * static_cast<double>(kSampleRate) /
                    static_cast<double>(kFftSize);
                double w = 0.0;
                if (hz > left && hz < right) {
                    if (hz <= center) {
                        w = (hz - left) / (center - left);
                    } else {
                        w = (right - hz) / (right - center);
                    }
                }
                filters_[static_cast<size_t>(m)][static_cast<size_t>(b)] = w;
            }
        }
    }

    void syncRuntime() {
        try {
            auto& rt = wakeRuntime();
            rt.netReady.store(ready_);
            rt.netEnabled.store(enabled_);
            rt.netProfile.store(hasProfile_);
            rt.netScore.store(score_);
            rt.netSimilarity.store(similarity_);
            rt.netVersion.store(version_);
            rt.netFrames.store(frames_);
            rt.netHits.store(hitsCount_);
        } catch (...) {
            // Runtime status updates must never break audio processing.
        }
    }

    static bool learningRootPresent() {
        const char* value = std::getenv("NAWA_LEARNING_ROOT");
        return value != nullptr && value[0] != '\0';
    }

    static ActiveFileState statActiveFile(const std::string& directory) {
        ActiveFileState state;
        if (directory.empty()) {
            return state;
        }
        std::error_code ec;
        const std::filesystem::path path =
            std::filesystem::path(directory) / "active.json";
        const bool exists = std::filesystem::exists(path, ec);
        if (ec || !exists) {
            return state;
        }
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (ec) {
            return state;
        }
        state.exists = true;
        state.mtime = mtime;
        return state;
    }

    void captureActiveFileState() {
        const ActiveFileState state = statActiveFile(reloadDirectory_);
        watchedActiveExists_ = state.exists;
        watchedActiveMtime_ = state.mtime;
    }

    void clearDetectionState() {
        consecutiveHigh_ = 0;
        armed_ = true;
        pendingHits_.clear();
        score_ = 0.0f;
        similarity_ = 0.0f;
        logMelValid_ = false;
        lastLogMelTotalSamples_ = 0;
    }

    void clearStreamState() {
        std::fill(ring_.begin(), ring_.end(), 0.0f);
        std::fill(window_.begin(), window_.end(), 0.0f);
        ringPos_ = 0;
        totalSamples_ = 0;
        clearDetectionState();
        nextReloadCheckSample_ =
            totalSamples_ + kReloadCheckIntervalSamples;
    }

    void clearCounters() {
        frames_ = 0;
        hitsCount_ = 0;
    }

    void unloadModel() {
#ifdef NAWA_WITH_ORT
        session_.reset();
        env_.reset();
        inputName_.clear();
        probName_.clear();
        embeddingName_.clear();
#endif
    }

    void resetModelState() {
        unloadModel();
        cfg_ = Config{};
        ready_ = false;
        enabled_ = false;
        hasProfile_ = false;
        version_ = 0;
    }

    void fallbackAll() {
        resetModelState();
        clearStreamState();
        clearCounters();
        syncRuntime();
    }

    void fallbackModelPreservingStream() {
        resetModelState();
        clearDetectionState();
        clearCounters();
        syncRuntime();
    }

    void disableAfterFailure() {
#ifdef NAWA_WITH_ORT
        session_.reset();
        env_.reset();
#endif
        ready_ = false;
        consecutiveHigh_ = 0;
        pendingHits_.clear();
        syncRuntime();
    }

    static Config readConfig(const std::string& directory) {
        using json = nlohmann::json;

        if (directory.empty()) {
            throw UnconfiguredError();
        }
        const std::filesystem::path base(directory);
        const std::filesystem::path configPath = base / "active.json";

        {
            std::error_code ec;
            const bool exists = std::filesystem::exists(configPath, ec);
            if (ec) {
                throw ReasonError("config access failed");
            }
            if (!exists) {
                // Missing active.json is the normal unconfigured state.
                throw UnconfiguredError();
            }
        }

        std::ifstream stream(configPath, std::ios::binary);
        if (!stream.is_open()) {
            throw ReasonError("cannot open active.json");
        }

        json root;
        try {
            stream >> root;
        } catch (...) {
            throw ReasonError("invalid active.json");
        }
        if (!root.is_object()) {
            throw ReasonError("active.json is not an object");
        }

        Config cfg;

        auto itModel = root.find("model");
        if (itModel == root.end() || !itModel->is_string()) {
            throw ReasonError("missing model");
        }
        cfg.model = itModel->get<std::string>();
        if (cfg.model.empty() || cfg.model == "." || cfg.model == "..") {
            throw ReasonError("invalid model name");
        }
        if (cfg.model.find('/') != std::string::npos ||
            cfg.model.find('\\') != std::string::npos ||
            cfg.model.find(':') != std::string::npos ||
            cfg.model.find('\0') != std::string::npos) {
            throw ReasonError("model must be a sibling file");
        }
        {
            const std::filesystem::path rel(cfg.model);
            if (rel.is_absolute() || rel.has_parent_path() ||
                rel.filename().string() != cfg.model) {
                throw ReasonError("model must be a sibling file");
            }
        }
        cfg.modelPath = base / cfg.model;
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(cfg.modelPath, ec) || ec) {
                throw ReasonError("model file missing");
            }
        }

        auto readDouble = [&](const char* key, double def) -> double {
            auto it = root.find(key);
            if (it == root.end()) {
                return def;
            }
            if (!it->is_number()) {
                throw ReasonError("numeric field expected");
            }
            const double v = it->get<double>();
            if (!isFiniteNumber(v)) {
                throw ReasonError("non-finite numeric field");
            }
            return v;
        };

        cfg.threshold = readDouble("threshold", 0.98);
        if (!(cfg.threshold > 0.0 && cfg.threshold <= 1.0)) {
            throw ReasonError("threshold out of range");
        }

        cfg.similarity = readDouble("similarity", 0.8);
        if (!(cfg.similarity >= -1.0 && cfg.similarity <= 1.0)) {
            throw ReasonError("similarity out of range");
        }

        auto itEnabled = root.find("enabled");
        if (itEnabled != root.end()) {
            if (!itEnabled->is_boolean()) {
                throw ReasonError("enabled must be boolean");
            }
            cfg.enabled = itEnabled->get<bool>();
        }

        auto itVersion = root.find("version");
        if (itVersion != root.end()) {
            if (!itVersion->is_number_integer()) {
                throw ReasonError("version must be integer");
            }
            cfg.version = itVersion->get<int>();
        }

        auto itProfile = root.find("profile");
        if (itProfile != root.end() && !itProfile->is_null()) {
            if (!itProfile->is_array() ||
                itProfile->size() != static_cast<size_t>(kEmbeddingSize)) {
                throw ReasonError("profile must have 64 elements");
            }
            double norm2 = 0.0;
            for (int i = 0; i < kEmbeddingSize; ++i) {
                const auto& item = (*itProfile)[static_cast<size_t>(i)];
                if (!item.is_number()) {
                    throw ReasonError("profile element must be numeric");
                }
                const double v = item.get<double>();
                if (!isFiniteNumber(v)) {
                    throw ReasonError("profile element must be finite");
                }
                cfg.profile[static_cast<size_t>(i)] = v;
                norm2 += v * v;
            }
            const double norm = std::sqrt(norm2);
            if (!(norm > 1e-12) || !isFiniteNumber(norm)) {
                throw ReasonError("invalid profile norm");
            }
            cfg.profileNorm = norm;
            cfg.hasProfile = true;
        }

        return cfg;
    }

    void open(const std::string& directory) {
        clearStreamState();
        clearCounters();
        resetModelState();
        reloadDirectory_ = directory;
        learningEnabled_ = learningRootPresent();
        nextReloadCheckSample_ =
            totalSamples_ + kReloadCheckIntervalSamples;

        Config cfg;
        try {
            cfg = readConfig(directory);
        } catch (const UnconfiguredError&) {
            captureActiveFileState();
            throw;
        } catch (const ReasonError&) {
            captureActiveFileState();
            throw;
        } catch (...) {
            captureActiveFileState();
            throw ReasonError("invalid active.json");
        }

        cfg_ = cfg;
        enabled_ = cfg_.enabled;
        hasProfile_ = cfg_.hasProfile;
        version_ = cfg_.version;

#ifdef NAWA_WITH_ORT
        try {
            loadModel(cfg_.modelPath);
        } catch (const ReasonError&) {
            captureActiveFileState();
            throw;
        } catch (...) {
            captureActiveFileState();
            throw ReasonError("model load failed");
        }
        ready_ = (session_ != nullptr);
#else
        ready_ = false;
#endif
        captureActiveFileState();
        syncRuntime();
    }

    void reloadActive() {
        resetModelState();
        clearDetectionState();
        clearCounters();

        Config cfg;
        try {
            cfg = readConfig(reloadDirectory_);
        } catch (const UnconfiguredError&) {
            syncRuntime();
            return;
        } catch (const ReasonError& e) {
            logDiagnostic(e.what());
            syncRuntime();
            return;
        } catch (...) {
            logDiagnostic("invalid active.json");
            syncRuntime();
            return;
        }

        cfg_ = cfg;
        enabled_ = cfg_.enabled;
        hasProfile_ = cfg_.hasProfile;
        version_ = cfg_.version;

#ifdef NAWA_WITH_ORT
        try {
            loadModel(cfg_.modelPath);
        } catch (const ReasonError& e) {
            fallbackModelPreservingStream();
            logDiagnostic(e.what());
            return;
        } catch (...) {
            fallbackModelPreservingStream();
            logDiagnostic("model load failed");
            return;
        }
        ready_ = (session_ != nullptr);
#else
        ready_ = false;
#endif
        syncRuntime();
    }

    void maybeReload() {
        if (!learningEnabled_ || reloadDirectory_.empty()) {
            return;
        }
        const ActiveFileState state = statActiveFile(reloadDirectory_);
        if (state.exists == watchedActiveExists_ &&
            (!state.exists || state.mtime == watchedActiveMtime_)) {
            return;
        }
        watchedActiveExists_ = state.exists;
        watchedActiveMtime_ = state.mtime;
        reloadActive();
    }

    void reset() {
        clearStreamState();
        syncRuntime();
    }

    void accept(const float* pcm, int n) {
        const bool tracking =
            learningEnabled_ && !reloadDirectory_.empty();
        if ((!ready_ && !tracking) || pcm == nullptr || n <= 0) {
            return;
        }
        for (int i = 0; i < n; ++i) {
            float x = pcm[i];
            if (!std::isfinite(x)) {
                x = 0.0f;
            }
            ring_[ringPos_] = x;
            ++ringPos_;
            if (ringPos_ >= ring_.size()) {
                ringPos_ = 0;
            }
            ++totalSamples_;
            if (tracking && totalSamples_ >= nextReloadCheckSample_) {
                nextReloadCheckSample_ =
                    totalSamples_ + kReloadCheckIntervalSamples;
                maybeReload();
            }
            if (ready_ &&
                totalSamples_ % static_cast<int64_t>(kHopSamples) == 0) {
                evaluateWindow();
            }
        }
    }

    bool hit(int64_t beginSample, int64_t endSample) {
        if (beginSample > endSample) {
            return false;
        }
        // Discard stale events from earlier segments so they can never
        // authorize a later segment. Do not allow tolerance before the
        // segment start, otherwise a previous segment's tail could leak
        // into the next contiguous segment.
        while (!pendingHits_.empty() && pendingHits_.front() < beginSample) {
            pendingHits_.pop_front();
        }
        const int64_t upper = endSample + kHitToleranceSamples;
        for (auto it = pendingHits_.begin(); it != pendingHits_.end(); ++it) {
            if (*it >= beginSample && *it <= upper) {
                pendingHits_.erase(it);
                return true;
            }
        }
        return false;
    }

    void buildWindow() {
        const size_t w = static_cast<size_t>(kWindowSamples);
        if (totalSamples_ >= static_cast<int64_t>(kWindowSamples)) {
            for (size_t i = 0; i < w; ++i) {
                size_t idx = ringPos_ + i;
                if (idx >= w) {
                    idx -= w;
                }
                window_[i] = ring_[idx];
            }
        } else {
            const size_t valid = static_cast<size_t>(totalSamples_);
            const size_t zeros = w - valid;
            std::fill(window_.begin(), window_.begin() + static_cast<ptrdiff_t>(zeros),
                      0.0f);
            for (size_t i = 0; i < valid; ++i) {
                window_[zeros + i] = ring_[i];
            }
        }
    }

    void extractFeatures() {
        const FftTables& tables = fftTables();
        std::array<double, kFftSize> re{};
        std::array<double, kFftSize> im{};
        std::array<double, kNumBins> power{};

        constexpr int kFramesPerHop = kHopSamples / kFrameHop;  // 10
        constexpr int kReuseFrames = kNumFrames - kFramesPerHop;  // 109
        int firstFrameToCompute = 0;

        // A continuous window slides by exactly one hop (10 mel frames).
        // Reuse frames 10..118 from the previous raw log-mel and only
        // recompute the 10 new tail frames.
        if (logMelValid_ &&
            totalSamples_ - lastLogMelTotalSamples_ ==
                static_cast<int64_t>(kHopSamples)) {
            for (int m = 0; m < kNumMel; ++m) {
                const int base = m * kNumFrames;
                for (int t = 0; t < kReuseFrames; ++t) {
                    logMel_[static_cast<size_t>(base + t)] =
                        logMel_[static_cast<size_t>(base + t + kFramesPerHop)];
                }
            }
            firstFrameToCompute = kReuseFrames;
        }

        for (int t = firstFrameToCompute; t < kNumFrames; ++t) {
            re.fill(0.0);
            im.fill(0.0);
            const int base = t * kFrameHop;
            for (int n = 0; n < kFrameLength; ++n) {
                re[static_cast<size_t>(n)] =
                    static_cast<double>(window_[static_cast<size_t>(base + n)]) *
                    hann_[static_cast<size_t>(n)];
            }

            for (int i = 0; i < kFftSize; ++i) {
                const int r = tables.bitrev[static_cast<size_t>(i)];
                if (i < r) {
                    std::swap(re[static_cast<size_t>(i)],
                              re[static_cast<size_t>(r)]);
                    std::swap(im[static_cast<size_t>(i)],
                              im[static_cast<size_t>(r)]);
                }
            }

            for (int len = 2; len <= kFftSize; len <<= 1) {
                const int half = len >> 1;
                const int step = kFftSize / len;
                for (int start = 0; start < kFftSize; start += len) {
                    for (int j = 0; j < half; ++j) {
                        const int k = j * step;
                        const double wr = tables.cosT[static_cast<size_t>(k)];
                        const double wi = tables.sinT[static_cast<size_t>(k)];
                        const int a = start + j;
                        const int b = a + half;
                        const double rb = re[static_cast<size_t>(b)];
                        const double ib = im[static_cast<size_t>(b)];
                        const double tr = rb * wr - ib * wi;
                        const double ti = rb * wi + ib * wr;
                        const double ra = re[static_cast<size_t>(a)];
                        const double ia = im[static_cast<size_t>(a)];
                        re[static_cast<size_t>(b)] = ra - tr;
                        im[static_cast<size_t>(b)] = ia - ti;
                        re[static_cast<size_t>(a)] = ra + tr;
                        im[static_cast<size_t>(a)] = ia + ti;
                    }
                }
            }

            for (int b = 0; b < kNumBins; ++b) {
                const double vr = re[static_cast<size_t>(b)];
                const double vi = im[static_cast<size_t>(b)];
                power[static_cast<size_t>(b)] = vr * vr + vi * vi;
            }

            for (int m = 0; m < kNumMel; ++m) {
                double energy = 0.0;
                const auto& weights = filters_[static_cast<size_t>(m)];
                for (int b = 0; b < kNumBins; ++b) {
                    energy += power[static_cast<size_t>(b)] *
                              weights[static_cast<size_t>(b)];
                }
                logMel_[static_cast<size_t>(m * kNumFrames + t)] =
                    std::log(energy + 1e-6);
            }
        }

        double sum = 0.0;
        for (int i = 0; i < kFeatureCount; ++i) {
            sum += logMel_[static_cast<size_t>(i)];
        }
        lastLogMelTotalSamples_ = totalSamples_;
        logMelValid_ = true;

        const double count = static_cast<double>(kFeatureCount);
        const double mean = sum / count;

        double sq = 0.0;
        for (int i = 0; i < kFeatureCount; ++i) {
            const double d = logMel_[static_cast<size_t>(i)] - mean;
            sq += d * d;
        }
        const double stdv = std::sqrt(sq / count);
        const double scale = std::max(stdv, 1e-5);
        for (int i = 0; i < kFeatureCount; ++i) {
            features_[static_cast<size_t>(i)] = static_cast<float>(
                (logMel_[static_cast<size_t>(i)] - mean) / scale);
        }
    }

    void evaluateWindow() {
        buildWindow();

        // Find the end of the last valid speech block in the last 400 ms.
        // Searching backwards by 10 ms blocks keeps the hit time inside the
        // spoken segment instead of the VAD-trimmed trailing silence.
        int lastSpeechBlock = -1;
        constexpr int kBlocksInWindow = kWindowSamples / kSpeechBlockSamples;
        for (int step = 0; step < kSpeechSearchBlocks; ++step) {
            const int block = kBlocksInWindow - 1 - step;
            const int offset = block * kSpeechBlockSamples;
            double blockSq = 0.0;
            for (int i = 0; i < kSpeechBlockSamples; ++i) {
                const double v =
                    static_cast<double>(window_[static_cast<size_t>(offset + i)]);
                blockSq += v * v;
            }
            const double rms =
                std::sqrt(blockSq / static_cast<double>(kSpeechBlockSamples));
            if (rms >= kSpeechRmsThreshold) {
                lastSpeechBlock = block;
                break;
            }
        }

        if (lastSpeechBlock < 0) {
            // Silence in the recent speech window: do not infer, clear the
            // armed lock so the next utterance can be detected, reset scores.
            armed_ = true;
            consecutiveHigh_ = 0;
            score_ = 0.0f;
            similarity_ = 0.0f;
            logMelValid_ = false;
            syncRuntime();
            return;
        }

        const int64_t lastSpeechEndSample =
            totalSamples_ - static_cast<int64_t>(kWindowSamples) +
            static_cast<int64_t>(lastSpeechBlock + 1) * kSpeechBlockSamples - 1;

        extractFeatures();

#ifdef NAWA_WITH_ORT
        float prob = 0.0f;
        std::array<float, kEmbeddingSize> embedding{};
        runModel(prob, embedding);

        if (!std::isfinite(prob)) {
            consecutiveHigh_ = 0;
            syncRuntime();
            return;
        }

        bool similarityOk = true;
        double sim = 0.0;
        if (hasProfile_) {
            double dot = 0.0;
            double embNorm2 = 0.0;
            bool embFinite = true;
            for (int i = 0; i < kEmbeddingSize; ++i) {
                const double e = static_cast<double>(
                    embedding[static_cast<size_t>(i)]);
                if (!std::isfinite(e)) {
                    embFinite = false;
                    break;
                }
                dot += cfg_.profile[static_cast<size_t>(i)] * e;
                embNorm2 += e * e;
            }
            if (!embFinite || !std::isfinite(dot) ||
                !std::isfinite(embNorm2)) {
                consecutiveHigh_ = 0;
                syncRuntime();
                return;
            }
            const double embNorm = std::sqrt(embNorm2);
            const double denom = cfg_.profileNorm * embNorm;
            if (denom > 1e-12) {
                sim = dot / denom;
                if (sim > 1.0) {
                    sim = 1.0;
                } else if (sim < -1.0) {
                    sim = -1.0;
                }
            } else {
                sim = 0.0;
            }
            similarityOk = (sim >= cfg_.similarity);
        }

        score_ = prob;
        similarity_ = hasProfile_ ? static_cast<float>(sim) : 0.0f;
        ++frames_;

        const bool scoreHigh =
            static_cast<double>(prob) >= cfg_.threshold;
        const bool qualifying = scoreHigh && similarityOk;

        if (!scoreHigh) {
            // A low score re-arms detection and clears any streak.
            armed_ = true;
            consecutiveHigh_ = 0;
        } else if (!armed_) {
            // Sustained high scores must not enqueue again until a low score.
            consecutiveHigh_ = 0;
        } else if (qualifying) {
            ++consecutiveHigh_;
            if (consecutiveHigh_ >= 2) {
                consecutiveHigh_ = 0;
                armed_ = false;
                if (enabled_) {
                    pendingHits_.push_back(lastSpeechEndSample);
                    if (pendingHits_.size() > 256) {
                        pendingHits_.pop_front();
                    }
                    ++hitsCount_;
                }
            }
        } else {
            // Score high but similarity failed: not part of a qualifying pair.
            consecutiveHigh_ = 0;
        }

        syncRuntime();
#else
        // Without ONNX Runtime the network is never ready; no scoring occurs.
        return;
#endif
    }

#ifdef NAWA_WITH_ORT
    static bool dimCompatible(int64_t actual, int64_t expected) {
        return actual <= 0 || actual == expected;
    }

    void loadModel(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            throw ReasonError("cannot open model");
        }
        const std::streamoff size = file.tellg();
        if (size <= 0) {
            throw ReasonError("empty model");
        }
        std::vector<char> modelData(static_cast<size_t>(size));
        file.seekg(0, std::ios::beg);
        if (!file.read(modelData.data(),
                       static_cast<std::streamsize>(modelData.size()))) {
            throw ReasonError("cannot read model");
        }

        // 5 corresponds to ORT_LOGGING_LEVEL_SILENT.
        auto env = std::make_unique<Ort::Env>(
            static_cast<OrtLoggingLevel>(5), "nawa-wakenet");

        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        options.SetGraphOptimizationLevel(
            GraphOptimizationLevel::ORT_ENABLE_ALL);

        auto session = std::make_unique<Ort::Session>(
            *env, modelData.data(), modelData.size(), options);

        if (session->GetInputCount() != 1) {
            throw ReasonError("model must have one input");
        }
        if (session->GetOutputCount() != 2) {
            throw ReasonError("model must have two outputs");
        }

        Ort::AllocatorWithDefaultOptions allocator;

        auto inputNamePtr = session->GetInputNameAllocated(0, allocator);
        std::string inputName = inputNamePtr.get();
        if (inputName.empty()) {
            throw ReasonError("empty input name");
        }

        {
            auto typeInfo = session->GetInputTypeInfo(0);
            auto tensorInfo = typeInfo.GetTensorTypeAndShapeInfo();
            if (tensorInfo.GetElementType() !=
                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
                throw ReasonError("input must be float");
            }
            const auto shape = tensorInfo.GetShape();
            if (shape.size() != 4) {
                throw ReasonError("input rank must be 4");
            }
            if (!dimCompatible(shape[0], 1) ||
                !dimCompatible(shape[1], 1) ||
                !dimCompatible(shape[2], kNumMel) ||
                !dimCompatible(shape[3], kNumFrames)) {
                throw ReasonError("input shape mismatch");
            }
        }

        struct OutputInfo {
            std::string name;
            int64_t d0 = 0;
            int64_t d1 = 0;
        };
        std::array<OutputInfo, 2> outputs{};
        for (size_t i = 0; i < 2; ++i) {
            auto namePtr = session->GetOutputNameAllocated(i, allocator);
            outputs[i].name = namePtr.get();
            auto typeInfo = session->GetOutputTypeInfo(i);
            auto tensorInfo = typeInfo.GetTensorTypeAndShapeInfo();
            if (tensorInfo.GetElementType() !=
                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
                throw ReasonError("output must be float");
            }
            const auto shape = tensorInfo.GetShape();
            if (shape.size() != 2) {
                throw ReasonError("output rank must be 2");
            }
            outputs[i].d0 = shape[0];
            outputs[i].d1 = shape[1];
        }

        int probIdx = -1;
        int embIdx = -1;

        auto fits = [&](int idx, int64_t d0, int64_t d1) {
            return dimCompatible(outputs[static_cast<size_t>(idx)].d0, d0) &&
                   dimCompatible(outputs[static_cast<size_t>(idx)].d1, d1);
        };

        // First match by explicit names, if present.
        for (int i = 0; i < 2; ++i) {
            const std::string& name = outputs[static_cast<size_t>(i)].name;
            if (name == "prob") {
                if (!fits(i, 1, 1) || probIdx >= 0) {
                    throw ReasonError("invalid prob output");
                }
                probIdx = i;
            } else if (name == "embedding" || name == "embed") {
                if (!fits(i, 1, kEmbeddingSize) || embIdx >= 0) {
                    throw ReasonError("invalid embedding output");
                }
                embIdx = i;
            }
        }

        // Then match remaining outputs by shape.
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < 2; ++i) {
                if (i == probIdx || i == embIdx) {
                    continue;
                }
                const bool fitsProb = fits(i, 1, 1);
                const bool fitsEmb = fits(i, 1, kEmbeddingSize);
                if (probIdx < 0 && fitsProb && (!fitsEmb || pass == 1)) {
                    probIdx = i;
                } else if (embIdx < 0 && fitsEmb && (!fitsProb || pass == 1)) {
                    embIdx = i;
                }
                if (probIdx >= 0 && embIdx >= 0) {
                    break;
                }
            }
        }

        if (probIdx < 0 || embIdx < 0 || probIdx == embIdx) {
            throw ReasonError("missing prob or embedding output");
        }

        if (!fits(probIdx, 1, 1) ||
            !fits(embIdx, 1, kEmbeddingSize)) {
            throw ReasonError("output shape mismatch");
        }

        inputName_ = inputName;
        probName_ = outputs[static_cast<size_t>(probIdx)].name;
        embeddingName_ = outputs[static_cast<size_t>(embIdx)].name;
        if (probName_.empty() || embeddingName_.empty()) {
            throw ReasonError("empty output name");
        }

        env_ = std::move(env);
        session_ = std::move(session);
    }

    void runModel(float& prob,
                  std::array<float, kEmbeddingSize>& embedding) {
        if (!session_) {
            throw ReasonError("no session");
        }
        std::array<int64_t, 4> inputShape{1, 1, kNumMel, kNumFrames};
        Ort::MemoryInfo memoryInfo =
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value inputTensor = Ort::Value::CreateTensor<float>(
            memoryInfo, features_.data(), features_.size(), inputShape.data(),
            inputShape.size());

        const char* inputNames[] = {inputName_.c_str()};
        const char* outputNames[] = {probName_.c_str(),
                                     embeddingName_.c_str()};

        std::vector<Ort::Value> outputs;
        try {
            outputs = session_->Run(Ort::RunOptions{nullptr}, inputNames,
                                    &inputTensor, 1, outputNames, 2);
        } catch (...) {
            throw ReasonError("inference failed");
        }
        if (outputs.size() != 2 || !outputs[0].IsTensor() ||
            !outputs[1].IsTensor()) {
            throw ReasonError("invalid output tensors");
        }

        auto probInfo = outputs[0].GetTensorTypeAndShapeInfo();
        auto embInfo = outputs[1].GetTensorTypeAndShapeInfo();
        if (probInfo.GetElementType() !=
                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            embInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
            throw ReasonError("output must be float");
        }
        const auto probShape = probInfo.GetShape();
        const auto embShape = embInfo.GetShape();
        if (probShape.size() != 2 || probShape[0] != 1 ||
            probShape[1] != 1) {
            throw ReasonError("prob shape mismatch");
        }
        if (embShape.size() != 2 || embShape[0] != 1 ||
            embShape[1] != kEmbeddingSize) {
            throw ReasonError("embedding shape mismatch");
        }

        const float* probData = outputs[0].GetTensorData<float>();
        const float* embData = outputs[1].GetTensorData<float>();
        if (probData == nullptr || embData == nullptr) {
            throw ReasonError("null output data");
        }

        prob = probData[0];
        for (int i = 0; i < kEmbeddingSize; ++i) {
            embedding[static_cast<size_t>(i)] =
                embData[static_cast<size_t>(i)];
        }
    }
#endif
};

WakeNet::WakeNet() {
    try {
        impl_ = std::make_unique<Impl>();
    } catch (...) {
        impl_.reset();
        logDiagnostic("initialization failed");
    }
}

WakeNet::~WakeNet() = default;

WakeNet::WakeNet(WakeNet&&) noexcept = default;
WakeNet& WakeNet::operator=(WakeNet&&) noexcept = default;

void WakeNet::open(const std::string& directory) {
    try {
        if (!impl_) {
            impl_ = std::make_unique<Impl>();
        }
        impl_->open(directory);
    } catch (const UnconfiguredError&) {
        if (impl_) {
            try {
                impl_->fallbackAll();
            } catch (...) {
            }
        }
    } catch (const ReasonError& e) {
        if (impl_) {
            try {
                impl_->fallbackAll();
            } catch (...) {
            }
        }
        logDiagnostic(e.what());
    } catch (...) {
        if (impl_) {
            try {
                impl_->fallbackAll();
            } catch (...) {
            }
        }
        logDiagnostic("open failed");
    }
}

void WakeNet::reset() {
    if (!impl_) {
        return;
    }
    try {
        impl_->reset();
    } catch (const ReasonError& e) {
        logDiagnostic(e.what());
    } catch (...) {
        logDiagnostic("reset failed");
    }
}

void WakeNet::accept(const float* pcm, int n) {
    if (!impl_ || pcm == nullptr || n <= 0) {
        return;
    }
    try {
        impl_->accept(pcm, n);
    } catch (const ReasonError& e) {
        try {
            impl_->disableAfterFailure();
        } catch (...) {
        }
        logDiagnostic(e.what());
    } catch (...) {
        try {
            impl_->disableAfterFailure();
        } catch (...) {
        }
        logDiagnostic("inference failed");
    }
}

bool WakeNet::hit(int64_t beginSample, int64_t endSample) {
    if (!impl_) {
        return false;
    }
    try {
        return impl_->hit(beginSample, endSample);
    } catch (const ReasonError& e) {
        logDiagnostic(e.what());
        return false;
    } catch (...) {
        logDiagnostic("hit query failed");
        return false;
    }
}

}  // namespace nawa
