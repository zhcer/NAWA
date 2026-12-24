/**
 * @file learning.cpp
 * @brief 本地学习候选缓存与显式反馈落盘实现
 * @date 2026-12-23
 * @details 线程安全内存环保存最近 30 秒、最多 10 段（每段前 2 秒）16k float PCM；
 *          仅在已命名身份下采集并按 scope 隔离；scope 或 revision 变化时丢弃旧候选；
 *          反馈仅在置信度 >= 0.9、id 仍属于当前身份且未重放时
 *          写入 <root>/<scope>/inbox/<id>.wav 与同名 .json。
 */
#include "nawa/learning.h"
#include "nawa/identity.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

namespace nawa::learning {
namespace {

constexpr int kSampleRate = 16000;
constexpr int kMaxSegmentSamples = kSampleRate * 2;  // 每段限前 2 秒
constexpr std::size_t kMaxSegments = 10;
constexpr long long kMaxAgeMs = 30000;               // 最近 30 秒
constexpr std::size_t kMaxTotalSamples = static_cast<std::size_t>(kSampleRate) * 30;
constexpr std::size_t kMaxContext = 4;
constexpr double kMinConfidence = 0.9;

struct Entry {
    std::string id;
    std::string scope;
    std::vector<float> pcm;
    bool hit = false;
    std::chrono::steady_clock::time_point at;
};

std::mutex g_mutex;
std::deque<Entry> g_entries;
std::string g_scope;
std::uint64_t g_revision = 0;
std::unordered_set<std::string> g_issuedIds;
std::unordered_set<std::string> g_consumedIds;
std::unordered_set<std::string> g_shownIds;
std::mt19937_64 g_rng{std::random_device{}()};

bool safeScopeComponent(const std::string& scope) {
    if (scope.empty() || scope == "." || scope == ".." || scope.size() > 128) {
        return false;
    }
    for (const unsigned char ch : scope) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch < 0x20U || ch == 0x7FU) {
            return false;
        }
    }
    return true;
}

bool currentIdentity(std::string& scope, std::uint64_t& revision) {
    try {
        if (!identity::active()) {
            return false;
        }
        const std::string raw(identity::scope());
        if (!safeScopeComponent(raw)) {
            return false;
        }
        scope = raw;
    } catch (...) {
        return false;
    }
    try {
        revision = identity::revision();
    } catch (...) {
        revision = 0;
    }
    return true;
}

void clearStateLocked() {
    g_entries.clear();
    g_issuedIds.clear();
    g_consumedIds.clear();
    g_shownIds.clear();
    g_scope.clear();
    g_revision = 0;
}

void syncIdentityLocked(const std::string& scope, std::uint64_t revision) {
    if (g_scope != scope || g_revision != revision) {
        clearStateLocked();
    }
    g_scope = scope;
    g_revision = revision;
}

/**
 * @fn enabledRoot
 * @brief 读取并校验进程环境 NAWA_LEARNING_ROOT
 * @param[out] root 绝对路径根目录
 * @return true 环境变量存在且为绝对路径
 */
bool enabledRoot(std::filesystem::path& root) {
    try {
        const char* env = std::getenv("NAWA_LEARNING_ROOT");
        if (nullptr == env || '\0' == env[0]) {
            return false;
        }
        std::filesystem::path candidate(env);
        if (!candidate.is_absolute()) {
            return false;
        }
        root = std::move(candidate);
        return true;
    } catch (...) {
        return false;
    }
}

long long ageMs(std::chrono::steady_clock::time_point now,
                std::chrono::steady_clock::time_point at) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - at).count();
    return ms < 0 ? 0 : static_cast<long long>(ms);
}

void dropFrontLocked() {
    if (g_entries.empty()) {
        return;
    }
    const std::string id = g_entries.front().id;
    g_entries.pop_front();
    g_issuedIds.erase(id);
    g_consumedIds.erase(id);
    g_shownIds.erase(id);
}

void pruneLocked(std::chrono::steady_clock::time_point now) {
    while (!g_entries.empty() && ageMs(now, g_entries.front().at) > kMaxAgeMs) {
        dropFrontLocked();
    }
    while (g_entries.size() > kMaxSegments) {
        dropFrontLocked();
    }
    std::size_t total = 0;
    for (const auto& entry : g_entries) {
        total += entry.pcm.size();
    }
    while (!g_entries.empty() && total > kMaxTotalSamples) {
        total -= g_entries.front().pcm.size();
        dropFrontLocked();
    }
}

std::string randomHexLocked() {
    static constexpr char kHex[] = "0123456789abcdef";
    std::uniform_int_distribution<int> dist(0, 255);
    std::string id;
    id.reserve(32);
    for (int i = 0; i < 16; ++i) {
        const unsigned value = static_cast<unsigned>(dist(g_rng));
        id.push_back(kHex[value >> 4]);
        id.push_back(kHex[value & 0x0F]);
    }
    return id;
}

std::string makeIdLocked() {
    for (;;) {
        std::string id = randomHexLocked();
        if (g_issuedIds.count(id) != 0 || g_consumedIds.count(id) != 0) {
            continue;
        }
        bool inRing = false;
        for (const auto& entry : g_entries) {
            if (entry.id == id) {
                inRing = true;
                break;
            }
        }
        if (inRing) {
            continue;
        }
        g_issuedIds.insert(id);
        return id;
    }
}

bool writeFile(const std::filesystem::path& path, const char* data, std::size_t size) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return false;
    }
    ofs.write(data, static_cast<std::streamsize>(size));
    ofs.flush();
    const bool ok = static_cast<bool>(ofs);
    ofs.close();
    return ok && static_cast<bool>(ofs);
}

void removeQuietly(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

std::vector<char> makeWav(const std::vector<float>& pcm) {
    const std::size_t dataBytes = pcm.size() * 2;
    std::vector<char> wav(44 + dataBytes, 0);

    auto put16 = [&](std::size_t offset, std::uint16_t value) {
        wav[offset] = static_cast<char>(value & 0xFF);
        wav[offset + 1] = static_cast<char>((value >> 8) & 0xFF);
    };
    auto put32 = [&](std::size_t offset, std::uint32_t value) {
        wav[offset] = static_cast<char>(value & 0xFF);
        wav[offset + 1] = static_cast<char>((value >> 8) & 0xFF);
        wav[offset + 2] = static_cast<char>((value >> 16) & 0xFF);
        wav[offset + 3] = static_cast<char>((value >> 24) & 0xFF);
    };

    std::memcpy(wav.data(), "RIFF", 4);
    put32(4, static_cast<std::uint32_t>(36 + dataBytes));
    std::memcpy(wav.data() + 8, "WAVE", 4);
    std::memcpy(wav.data() + 12, "fmt ", 4);
    put32(16, 16);
    put16(20, 1);       // PCM
    put16(22, 1);       // mono
    put32(24, static_cast<std::uint32_t>(kSampleRate));
    put32(28, static_cast<std::uint32_t>(kSampleRate * 2));
    put16(32, 2);       // block align
    put16(34, 16);      // bits per sample
    std::memcpy(wav.data() + 36, "data", 4);
    put32(40, static_cast<std::uint32_t>(dataBytes));

    for (std::size_t i = 0; i < pcm.size(); ++i) {
        const float clamped = std::clamp(pcm[i], -1.0F, 1.0F);
        const auto sample = static_cast<std::int16_t>(clamped * 32767.0F);
        const auto value = static_cast<std::uint16_t>(sample);
        wav[44 + i * 2] = static_cast<char>(value & 0xFF);
        wav[44 + i * 2 + 1] = static_cast<char>((value >> 8) & 0xFF);
    }
    return wav;
}

}  // namespace

void observe(const float* pcm, int n, bool hit) {
    try {
        std::filesystem::path root;
        std::string scope;
        std::uint64_t revision = 0;
        if (nullptr == pcm || n <= 0) {
            return;
        }
        if (!currentIdentity(scope, revision)) {
            std::lock_guard<std::mutex> lock(g_mutex);
            clearStateLocked();
            return;
        }
        if (!enabledRoot(root)) {
            return;
        }
        const int count = std::min(n, kMaxSegmentSamples);
        Entry entry;
        entry.scope = scope;
        entry.pcm.assign(pcm, pcm + count);
        entry.hit = hit;
        entry.at = std::chrono::steady_clock::now();

        std::lock_guard<std::mutex> lock(g_mutex);
        syncIdentityLocked(scope, revision);
        pruneLocked(entry.at);
        entry.id = makeIdLocked();
        g_entries.push_back(std::move(entry));
        pruneLocked(std::chrono::steady_clock::now());
    } catch (...) {
        // 任何错误都不影响主链路
    }
}

std::string context() {
    try {
        std::filesystem::path root;
        std::string scope;
        std::uint64_t revision = 0;
        if (!currentIdentity(scope, revision)) {
            std::lock_guard<std::mutex> lock(g_mutex);
            clearStateLocked();
            return std::string();
        }
        if (!enabledRoot(root)) {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_shownIds.clear();
            return std::string();
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        syncIdentityLocked(scope, revision);
        const auto now = std::chrono::steady_clock::now();
        pruneLocked(now);

        g_shownIds.clear();
        nlohmann::json items = nlohmann::json::array();
        const std::size_t start =
            g_entries.size() > kMaxContext ? g_entries.size() - kMaxContext : 0;
        for (std::size_t i = g_entries.size(); i > start; --i) {
            const auto& entry = g_entries[i - 1];
            if (entry.scope != scope) {
                continue;
            }
            g_shownIds.insert(entry.id);
            items.push_back(nlohmann::json{{"id", entry.id},
                                           {"hit", entry.hit},
                                           {"age_ms", ageMs(now, entry.at)}});
        }
        if (items.empty()) {
            return std::string();
        }
        return items.dump();
    } catch (...) {
        return std::string();
    }
}

void feedback(const std::string& jsonResponse) {
    try {
        std::filesystem::path root;
        std::string scope;
        std::uint64_t revision = 0;
        if (!currentIdentity(scope, revision)) {
            std::lock_guard<std::mutex> lock(g_mutex);
            clearStateLocked();
            return;
        }
        if (!enabledRoot(root)) {
            return;
        }
        const auto parsed = nlohmann::json::parse(jsonResponse, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object()) {
            return;
        }
        const auto eventIt = parsed.find("learning_event");
        if (eventIt == parsed.end() || !eventIt->is_object()) {
            return;
        }
        const auto& event = *eventIt;

        const auto idIt = event.find("id");
        const auto labelIt = event.find("label");
        const auto confidenceIt = event.find("confidence");
        if (idIt == event.end() || !idIt->is_string() ||
            labelIt == event.end() || !labelIt->is_string() ||
            confidenceIt == event.end() || !confidenceIt->is_number()) {
            return;
        }

        const std::string id = idIt->get<std::string>();
        const std::string label = labelIt->get<std::string>();
        const double confidence = confidenceIt->get<double>();
        if (id.empty() || (label != "positive" && label != "negative") ||
            !std::isfinite(confidence) || confidence < kMinConfidence ||
            confidence > 1.0) {
            return;
        }

        std::lock_guard<std::mutex> lock(g_mutex);
        syncIdentityLocked(scope, revision);
        const auto now = std::chrono::steady_clock::now();
        pruneLocked(now);
        if (g_consumedIds.count(id) != 0 || g_shownIds.count(id) == 0) {
            return;
        }

        Entry* found = nullptr;
        for (std::size_t i = g_entries.size(); i > 0; --i) {
            if (g_entries[i - 1].id == id && g_entries[i - 1].scope == scope) {
                found = &g_entries[i - 1];
                break;
            }
        }
        if (nullptr == found || ageMs(now, found->at) > kMaxAgeMs) {
            return;
        }

        const std::filesystem::path inbox =
            root / std::filesystem::u8path(scope) / "inbox";
        std::error_code ec;
        std::filesystem::create_directories(inbox, ec);
        if (ec) {
            return;
        }
        const std::filesystem::path wavPath = inbox / (id + ".wav");
        const std::filesystem::path jsonPath = inbox / (id + ".json");

        ec.clear();
        const bool wavExists = std::filesystem::exists(wavPath, ec);
        if (ec || wavExists) {
            return;
        }
        ec.clear();
        const bool jsonExists = std::filesystem::exists(jsonPath, ec);
        if (ec || jsonExists) {
            return;
        }

        const std::vector<char> wav = makeWav(found->pcm);
        const std::filesystem::path tmpWav =
            inbox / (id + "." + randomHexLocked() + ".wav.tmp");
        if (!writeFile(tmpWav, wav.data(), wav.size())) {
            removeQuietly(tmpWav);
            return;
        }
        ec.clear();
        std::filesystem::rename(tmpWav, wavPath, ec);
        if (ec) {
            removeQuietly(tmpWav);
            return;
        }

        nlohmann::json meta;
        meta["id"] = id;
        meta["skill"] = "wake";
        meta["scope"] = scope;
        meta["label"] = label;
        meta["confidence"] = confidence;
        meta["source"] = "explicit_feedback";
        const std::string metaText = meta.dump();

        const std::filesystem::path tmpJson =
            inbox / (id + "." + randomHexLocked() + ".json.tmp");
        if (!writeFile(tmpJson, metaText.data(), metaText.size())) {
            removeQuietly(tmpJson);
            removeQuietly(wavPath);
            return;
        }
        ec.clear();
        std::filesystem::rename(tmpJson, jsonPath, ec);
        if (ec) {
            removeQuietly(tmpJson);
            removeQuietly(wavPath);
            return;
        }

        g_consumedIds.insert(id);
    } catch (...) {
        // 任何错误都不影响主链路
    }
}

void clear() {
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        clearStateLocked();
    } catch (...) {
        // 任何错误都不影响主链路
    }
}

}  // namespace nawa::learning
