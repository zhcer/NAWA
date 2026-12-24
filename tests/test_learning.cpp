// Independent C++17 test for nawa::learning.
//
// Usage:
//   test_learning                -> unit/regression tests in a temporary directory
//   test_learning input.wav root -> end-to-end acceptance: feed a 16 kHz mono
//                                   PCM16 WAV through observe -> context ->
//                                   feedback and write a positive example under
//                                   root (root is intentionally not cleaned).

#include "nawa/learning.h"
#include "nawa/identity.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

int g_failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        ++g_failures;
        std::cerr << "[FAIL] " << what << "\n";
    } else {
        std::cout << "[ OK ] " << what << "\n";
    }
}

void setRoot(const std::string& value) {
    _putenv_s("NAWA_LEARNING_ROOT", value.c_str());
}

void unsetRoot() {
    _putenv_s("NAWA_LEARNING_ROOT", "");
}

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& prefix) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() /
               (prefix + "_" + std::to_string(stamp));
        std::error_code ec;
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::size_t countFiles(const fs::path& dir) {
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return 0;
    std::size_t count = 0;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (entry.is_regular_file(ec)) ++count;
    }
    return count;
}

std::size_t countFilesWithExt(const fs::path& dir, const std::string& ext) {
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return 0;
    std::size_t count = 0;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (entry.is_regular_file(ec) && entry.path().extension() == ext) {
            ++count;
        }
    }
    return count;
}

std::string readTextFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

std::string eventId(const json& entry) {
    if (!entry.is_object() || !entry.contains("id")) return {};
    const auto& id = entry.at("id");
    if (id.is_string()) return id.get<std::string>();
    if (id.is_number_integer()) return std::to_string(id.get<long long>());
    if (id.is_number_unsigned()) return std::to_string(id.get<unsigned long long>());
    return {};
}

// Return the id of the most recent context entry matching `wantHit`.
std::string lastContextId(const json& arr, bool wantHit) {
    std::string result;
    if (!arr.is_array()) return result;
    for (const auto& entry : arr) {
        if (!entry.is_object()) continue;
        const bool hit = entry.value("hit", false);
        if (hit != wantHit) continue;
        const std::string id = eventId(entry);
        if (!id.empty()) result = id;
    }
    return result;
}

std::string positiveReply(const std::string& id) {
    json response;
    response["learning_event"] = {
        {"id", id},
        {"label", "positive"},
        {"confidence", 0.98},
    };
    return response.dump();
}

std::vector<float> makePcm(std::size_t count, float freq, int sampleRate) {
    std::vector<float> pcm(count);
    const double pi = 3.14159265358979323846;
    for (std::size_t i = 0; i < count; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sampleRate);
        pcm[i] = static_cast<float>(0.5 * std::sin(2.0 * pi * freq * t));
    }
    return pcm;
}

struct WavData {
    int format = 0;
    int channels = 0;
    int sampleRate = 0;
    int bitsPerSample = 0;
    std::vector<std::uint8_t> dataBytes;
    std::vector<float> samples;
};

bool loadPcm16Wav(const fs::path& file, WavData& out, std::string& err) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        err = "cannot open WAV: " + file.string();
        return false;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    if (bytes.size() < 12 || std::string(bytes.begin(), bytes.begin() + 4) != "RIFF" ||
        std::string(bytes.begin() + 8, bytes.begin() + 12) != "WAVE") {
        err = "not a RIFF/WAVE file: " + file.string();
        return false;
    }

    auto u16 = [&](std::size_t off) -> std::uint16_t {
        return static_cast<std::uint16_t>(bytes[off]) |
               static_cast<std::uint16_t>(bytes[off + 1] << 8);
    };
    auto u32 = [&](std::size_t off) -> std::uint32_t {
        return static_cast<std::uint32_t>(bytes[off]) |
               (static_cast<std::uint32_t>(bytes[off + 1]) << 8) |
               (static_cast<std::uint32_t>(bytes[off + 2]) << 16) |
               (static_cast<std::uint32_t>(bytes[off + 3]) << 24);
    };

    bool haveFmt = false;
    bool haveData = false;
    std::size_t offset = 12;
    while (offset + 8 <= bytes.size()) {
        const std::string id(bytes.begin() + offset, bytes.begin() + offset + 4);
        const std::uint32_t chunkSize = u32(offset + 4);
        const std::size_t body = offset + 8;
        if (body + chunkSize > bytes.size()) {
            err = "truncated WAV chunk: " + id;
            return false;
        }
        if (id == "fmt ") {
            if (chunkSize < 16) {
                err = "fmt chunk too small";
                return false;
            }
            out.format = u16(body);
            out.channels = u16(body + 2);
            out.sampleRate = static_cast<int>(u32(body + 4));
            out.bitsPerSample = u16(body + 14);
            haveFmt = true;
        } else if (id == "data") {
            out.dataBytes.assign(bytes.begin() + body,
                                 bytes.begin() + body + chunkSize);
            haveData = true;
            break;
        }
        offset = body + chunkSize + (chunkSize & 1u);
    }

    if (!haveFmt || !haveData) {
        err = "missing fmt or data chunk";
        return false;
    }
    if (out.format != 1 || out.channels != 1 || out.sampleRate != 16000 ||
        out.bitsPerSample != 16) {
        err = "expected PCM16 16k mono WAV";
        return false;
    }
    if (out.dataBytes.size() % 2 != 0) {
        err = "odd data chunk size for PCM16";
        return false;
    }

    out.samples.reserve(out.dataBytes.size() / 2);
    for (std::size_t i = 0; i + 1 < out.dataBytes.size(); i += 2) {
        const std::int16_t s = static_cast<std::int16_t>(
            static_cast<std::uint16_t>(out.dataBytes[i]) |
            static_cast<std::uint16_t>(out.dataBytes[i + 1] << 8));
        out.samples.push_back(static_cast<float>(s) / 32768.0f);
    }
    return true;
}

bool validWavFile(const fs::path& file) {
    std::error_code ec;
    if (!fs::exists(file, ec) || fs::file_size(file, ec) < 44) return false;
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    char head[12] = {};
    in.read(head, sizeof(head));
    if (in.gcount() != static_cast<std::streamsize>(sizeof(head))) return false;
    return std::string(head, 4) == "RIFF" && std::string(head + 8, 4) == "WAVE";
}

int runUnitTests() {
    unsetRoot();
    nawa::identity::close();

    TempDir tmp("nawa_learning_test");
    const fs::path root = fs::absolute(tmp.path / "root");
    const std::vector<float> pcm = makePcm(1600, 440.0f, 16000);

    // 1. Disabled: nothing is written and context is the empty string.
    nawa::learning::clear();
    nawa::learning::observe(pcm.data(), static_cast<int>(pcm.size()), true);
    nawa::learning::feedback(positiveReply("disabled-id"));
    check(nawa::learning::context().empty(),
          "disabled: context returns empty string");
    check(!fs::exists(root), "disabled: no root/inbox created");

    // 2. Enabled: normal audio enters context JSON array.
    const fs::path identityMemory = tmp.path / "identity.db";
    const bool identityOpened = nawa::identity::open(identityMemory.string());
    json identityResponse;
    identityResponse["identity_event"] = {
        {"name", "测试用户"},
        {"aliases", json::array({"测试"})},
        {"confidence", 0.98},
    };
    const bool identityNamed = identityOpened && nawa::identity::apply(identityResponse.dump());
    check(identityNamed && nawa::identity::active(),
          "identity: isolated temp identity named for enabled tests");
    const fs::path inbox = root / nawa::identity::scope() / "inbox";
    setRoot(root.string());
    nawa::learning::clear();
    nawa::learning::observe(pcm.data(), static_cast<int>(pcm.size()), true);
    const std::string ctxText = nawa::learning::context();
    json ctx;
    bool ctxOk = false;
    try {
        ctx = json::parse(ctxText);
        ctxOk = ctx.is_array() && !ctx.empty();
    } catch (...) {
        ctxOk = false;
    }
    check(ctxOk, "enabled: context is a non-empty JSON array");
    std::string id;
    if (ctxOk) {
        const auto& entry = ctx.back();
        check(entry.is_object(), "context entry is an object");
        check(entry.contains("id") && !eventId(entry).empty(),
              "context entry has non-empty id");
        check(entry.contains("hit") && entry.at("hit").is_boolean() &&
                  entry.at("hit").get<bool>() == true,
              "context entry has hit=true");
        check(entry.contains("age_ms") && entry.at("age_ms").is_number() &&
                  entry.at("age_ms").get<double>() >= 0.0,
              "context entry has non-negative numeric age_ms");
        id = lastContextId(ctx, true);
    }
    check(!id.empty(), "obtained pending event id from context");

    // 3. Invalid / rejected feedback must not write.
    if (!id.empty()) {
        // Low confidence.
        {
            json reply;
            reply["learning_event"] = {
                {"id", id}, {"label", "positive"}, {"confidence", 0.1}};
            nawa::learning::feedback(reply.dump());
            check(countFiles(inbox) == 0, "low confidence: no files written");
        }
        // Forged id.
        {
            json reply;
            reply["learning_event"] = {
                {"id", "forged-id-does-not-exist"},
                {"label", "positive"},
                {"confidence", 0.98}};
            nawa::learning::feedback(reply.dump());
            check(countFiles(inbox) == 0, "forged id: no files written");
        }
        // Malformed JSON.
        nawa::learning::feedback("{not valid json");
        check(countFiles(inbox) == 0, "invalid JSON: no files written");
    }

    // 4. Valid complete reply writes inbox/<id>.json and .wav.
    const std::string validReply = positiveReply(id);
    if (!id.empty()) {
        nawa::learning::feedback(validReply);
        const fs::path jsonFile = inbox / (id + ".json");
        const fs::path wavFile = inbox / (id + ".wav");
        check(fs::exists(jsonFile), "valid reply: inbox/<id>.json exists");
        check(fs::exists(wavFile), "valid reply: inbox/<id>.wav exists");
        check(validWavFile(wavFile), "valid reply: wav is a RIFF/WAVE file");
        const std::string jsonText = readTextFile(jsonFile);
        bool jsonOk = false;
        try {
            json stored = json::parse(jsonText);
            jsonOk = stored.dump().find("positive") != std::string::npos &&
                     stored.dump().find("0.98") != std::string::npos;
        } catch (...) {
            jsonOk = false;
        }
        check(jsonOk, "valid reply: stored json contains positive/0.98");
        check(countFilesWithExt(inbox, ".json") == 1 &&
                  countFilesWithExt(inbox, ".wav") == 1,
              "valid reply: exactly one json and one wav written");

        // 5. Duplicate submission does not write a second time.
        const std::string beforeJson = jsonText;
        std::error_code ec;
        const auto beforeWav = fs::file_size(wavFile, ec);
        nawa::learning::feedback(validReply);
        check(countFilesWithExt(inbox, ".json") == 1 &&
                  countFilesWithExt(inbox, ".wav") == 1,
              "duplicate feedback: still one json and one wav");
        check(readTextFile(jsonFile) == beforeJson &&
                  fs::file_size(wavFile, ec) == beforeWav,
              "duplicate feedback: stored files unchanged");

        // 6. clear() clears in-memory state only; confirmed inbox files remain.
        nawa::learning::clear();
        check(nawa::learning::context().empty(),
              "clear: context returns empty string");
        check(countFilesWithExt(inbox, ".json") == 1 &&
                  countFilesWithExt(inbox, ".wav") == 1,
              "clear: confirmed inbox still has original two files");
        check(fs::exists(jsonFile) && fs::exists(wavFile) &&
                  readTextFile(jsonFile) == beforeJson &&
                  fs::file_size(wavFile, ec) == beforeWav,
              "clear: confirmed inbox files unchanged");

        // Old reply after clear must not add or overwrite files.
        nawa::learning::feedback(validReply);
        check(countFilesWithExt(inbox, ".json") == 1 &&
                  countFilesWithExt(inbox, ".wav") == 1,
              "after clear: stale reply adds no files");
        check(readTextFile(jsonFile) == beforeJson &&
                  fs::file_size(wavFile, ec) == beforeWav,
              "after clear: stale reply overwrites nothing");
    }

    nawa::learning::clear();
    nawa::identity::close();
    unsetRoot();
    return g_failures == 0 ? 0 : 1;
}

int runEndToEnd(const fs::path& inputWav, const fs::path& root) {
    WavData wav;
    std::string err;
    if (!loadPcm16Wav(inputWav, wav, err)) {
        std::cerr << "[FAIL] " << err << "\n";
        return 2;
    }
    if (wav.samples.empty()) {
        std::cerr << "[FAIL] input WAV has no samples\n";
        return 2;
    }

    std::error_code ec;
    fs::create_directories(root, ec);
    if (!fs::exists(root)) {
        std::cerr << "[FAIL] cannot create root: " << root.string() << "\n";
        return 2;
    }

    TempDir identityTmp("nawa_learning_e2e_identity");
    const fs::path identityMemory = identityTmp.path / "identity.db";
    json identityResponse;
    identityResponse["identity_event"] = {
        {"name", "测试用户"},
        {"aliases", json::array({"测试"})},
        {"confidence", 0.98},
    };
    if (!nawa::identity::open(identityMemory.string()) ||
        !nawa::identity::apply(identityResponse.dump()) ||
        !nawa::identity::active()) {
        std::cerr << "[FAIL] cannot initialize isolated identity\n";
        nawa::identity::close();
        return 2;
    }
    const fs::path inbox = root / nawa::identity::scope() / "inbox";

    setRoot(fs::absolute(root).string());
    nawa::learning::observe(wav.samples.data(),
                            static_cast<int>(wav.samples.size()), true);
    const std::string ctxText = nawa::learning::context();

    std::string id;
    try {
        json ctx = json::parse(ctxText);
        if (!ctx.is_array()) {
            std::cerr << "[FAIL] context is not a JSON array\n";
            nawa::identity::close();
            return 3;
        }
        id = lastContextId(ctx, true);
    } catch (const std::exception& e) {
        std::cerr << "[FAIL] context is not valid JSON: " << e.what() << "\n";
        nawa::identity::close();
        return 3;
    }
    if (id.empty()) {
        std::cerr << "[FAIL] no pending hit event id in context\n";
        nawa::identity::close();
        return 3;
    }

    nawa::learning::feedback(positiveReply(id));

    const fs::path jsonFile = inbox / (id + ".json");
    const fs::path wavFile = inbox / (id + ".wav");
    bool ok = true;
    if (!fs::exists(jsonFile)) {
        std::cerr << "[FAIL] missing " << jsonFile.string() << "\n";
        ok = false;
    } else {
        try {
            json stored = json::parse(readTextFile(jsonFile));
            const std::string dumped = stored.dump();
            if (dumped.find("positive") == std::string::npos ||
                dumped.find("0.98") == std::string::npos) {
                std::cerr << "[FAIL] stored json does not contain positive/0.98\n";
                ok = false;
            }
        } catch (const std::exception& e) {
            std::cerr << "[FAIL] stored json invalid: " << e.what() << "\n";
            ok = false;
        }
    }
    if (!validWavFile(wavFile)) {
        std::cerr << "[FAIL] missing or invalid " << wavFile.string() << "\n";
        ok = false;
    }
    nawa::identity::close();
    unsetRoot();
    return ok ? 0 : 4;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3) {
        return runEndToEnd(fs::path(argv[1]), fs::path(argv[2]));
    }
    if (argc != 1) {
        std::cerr << "usage: " << argv[0]
                  << " [input.wav root]\n";
        return 2;
    }
    return runUnitTests();
}
