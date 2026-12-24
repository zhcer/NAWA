/**
 * @file identity.cpp
 * @brief 持久身份模块实现
 * @date 2026-12-24
 * @details 身份文件为 <memoryPath>.identity.json：
 *          - 空名初始状态，首次打开生成并持久化随机气质与随机 scope；
 *          - 只接受完整 identity_event（name/aliases/confidence 均存在且合法）；
 *          - 置信度 >= 0.9 且输入通过长度/字符/重复校验才生效；
 *          - 改名生成新 scope，仅别名变化保留 scope；revision 单调递增；
 *          - 原子写入使用同目录临时文件 + 替换；
 *          - 损坏文件不覆写、不修复，模块保持非激活且拒绝 apply；
 *          - KWS 文本完全由本地 lexicon.txt 与 tokens.txt 推导，生成失败返回空。
 */
#include "nawa/identity.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cstdio>
#endif

namespace nawa::identity {
namespace {

constexpr int kSchemaVersion = 1;
constexpr double kMinConfidence = 0.9;
constexpr std::size_t kMaxNameBytes = 64;
constexpr std::size_t kMaxNameCodepoints = 32;
constexpr std::size_t kMaxAliases = 16;
constexpr std::size_t kMaxInputBytes = 1024 * 1024;
constexpr std::size_t kMaxKeywords = 32;
constexpr std::size_t kMaxPronunciations = 8;
constexpr std::size_t kMaxLexiconProns = 16;
constexpr std::size_t kMaxLexiconLines = 500000;

struct Temperament {
    double warmth = 0.5;
    double curiosity = 0.5;
    double calmness = 0.5;
    double playfulness = 0.5;
    double directness = 0.5;
};

struct State {
    std::string name;
    std::vector<std::string> aliases;
    Temperament temperament;
    std::string scope;
    std::uint64_t revision = 0;
};

std::mutex g_mutex;
bool g_ready = false;
bool g_corrupt = false;
State g_state;
std::filesystem::path g_identityPath;
std::string g_lexiconPath;
std::string g_tokensPath;
std::mt19937_64 g_rng{std::random_device{}()};

// ---------------------------------------------------------------------------
// 基础工具
// ---------------------------------------------------------------------------

bool isAsciiSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

std::string trimAscii(const std::string& s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && isAsciiSpace(s[begin])) {
        ++begin;
    }
    while (end > begin && isAsciiSpace(s[end - 1])) {
        --end;
    }
    return s.substr(begin, end - begin);
}

std::string asciiLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

std::size_t utf8SequenceLength(unsigned char lead) {
    if (lead < 0x80) {
        return 1;
    }
    if ((lead & 0xE0) == 0xC0) {
        return 2;
    }
    if ((lead & 0xF0) == 0xE0) {
        return 3;
    }
    if ((lead & 0xF8) == 0xF0) {
        return 4;
    }
    return 0;
}

bool isValidUtf8(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c0 = static_cast<unsigned char>(s[i]);
        const std::size_t len = utf8SequenceLength(c0);
        if (len == 0 || i + len > s.size()) {
            return false;
        }
        if (len == 1) {
            ++i;
            continue;
        }
        std::uint32_t cp = c0 & (len == 2 ? 0x1F : (len == 3 ? 0x0F : 0x07));
        for (std::size_t k = 1; k < len; ++k) {
            const unsigned char ck = static_cast<unsigned char>(s[i + k]);
            if ((ck & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (ck & 0x3F);
        }
        if (len == 2 && cp < 0x80) {
            return false;
        }
        if (len == 3 && cp < 0x800) {
            return false;
        }
        if (len == 4 && cp < 0x10000) {
            return false;
        }
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        i += len;
    }
    return true;
}

bool normalizeLabel(const std::string& raw, std::string& out) {
    if (!isValidUtf8(raw)) {
        return false;
    }
    std::string t = trimAscii(raw);
    if (t.empty() || t.size() > kMaxNameBytes) {
        return false;
    }
    std::size_t codepoints = 0;
    for (unsigned char c : t) {
        if (c < 0x20 || c == 0x7F) {
            return false;
        }
        if ((c & 0xC0) != 0x80) {
            ++codepoints;
        }
    }
    if (codepoints == 0 || codepoints > kMaxNameCodepoints) {
        return false;
    }
    out = std::move(t);
    return true;
}

bool normalizeAliases(const std::vector<std::string>& raw,
                      const std::string& name,
                      std::vector<std::string>& out) {
    if (raw.size() > kMaxAliases) {
        return false;
    }
    out.clear();
    out.reserve(raw.size());
    std::unordered_set<std::string> seen;
    seen.insert(asciiLower(name));
    for (const auto& item : raw) {
        std::string alias;
        if (!normalizeLabel(item, alias)) {
            return false;
        }
        if (alias == name) {
            return false;
        }
        if (!seen.insert(asciiLower(alias)).second) {
            return false;
        }
        out.push_back(std::move(alias));
    }
    return true;
}

std::string randomHexLocked(std::size_t bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::uniform_int_distribution<int> dist(0, 255);
    std::string out;
    out.reserve(bytes * 2);
    for (std::size_t i = 0; i < bytes; ++i) {
        const unsigned value = static_cast<unsigned>(dist(g_rng));
        out.push_back(kHex[value >> 4]);
        out.push_back(kHex[value & 0x0F]);
    }
    return out;
}

std::string newScopeLocked(const std::string& previous) {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::string candidate = randomHexLocked(16);
        if (!candidate.empty() && candidate != previous) {
            return candidate;
        }
    }
    return randomHexLocked(20);
}

Temperament randomTemperamentLocked() {
    std::uniform_real_distribution<double> dist(0.05, 0.95);
    auto quantize = [](double v) {
        return std::round(v * 100.0) / 100.0;
    };
    Temperament t;
    t.warmth = quantize(dist(g_rng));
    t.curiosity = quantize(dist(g_rng));
    t.calmness = quantize(dist(g_rng));
    t.playfulness = quantize(dist(g_rng));
    t.directness = quantize(dist(g_rng));
    return t;
}

// ---------------------------------------------------------------------------
// 持久化
// ---------------------------------------------------------------------------

nlohmann::json temperamentToJson(const Temperament& t) {
    return nlohmann::json{{"warmth", t.warmth},
                          {"curiosity", t.curiosity},
                          {"calmness", t.calmness},
                          {"playfulness", t.playfulness},
                          {"directness", t.directness}};
}

nlohmann::json stateToJson(const State& st) {
    nlohmann::json j;
    j["version"] = kSchemaVersion;
    j["name"] = st.name;
    j["aliases"] = st.aliases;
    j["temperament"] = temperamentToJson(st.temperament);
    j["scope"] = st.scope;
    j["revision"] = st.revision;
    return j;
}

bool readNumberField(const nlohmann::json& obj, const char* key, double& out) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number()) {
        return false;
    }
    const double value = it->get<double>();
    if (!std::isfinite(value) || value < 0.0 || value > 1.0) {
        return false;
    }
    out = value;
    return true;
}

bool parseState(const std::string& text, State& out) {
    const auto parsed = nlohmann::json::parse(text, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        return false;
    }
    const auto& j = parsed;

    const auto verIt = j.find("version");
    if (verIt == j.end() || !verIt->is_number_integer() || verIt->is_number_float() ||
        verIt->get<std::int64_t>() != kSchemaVersion) {
        return false;
    }

    const auto nameIt = j.find("name");
    const auto aliasesIt = j.find("aliases");
    if (nameIt == j.end() || !nameIt->is_string() ||
        aliasesIt == j.end() || !aliasesIt->is_array()) {
        return false;
    }

    State next;
    const std::string rawName = nameIt->get<std::string>();
    std::vector<std::string> rawAliases;
    for (const auto& a : *aliasesIt) {
        if (!a.is_string()) {
            return false;
        }
        rawAliases.push_back(a.get<std::string>());
    }
    if (rawName.empty()) {
        if (!rawAliases.empty()) {
            return false;
        }
        next.name.clear();
    } else {
        if (!normalizeLabel(rawName, next.name)) {
            return false;
        }
        if (!normalizeAliases(rawAliases, next.name, next.aliases)) {
            return false;
        }
    }

    const auto tempIt = j.find("temperament");
    if (tempIt == j.end() || !tempIt->is_object()) {
        return false;
    }
    if (!readNumberField(*tempIt, "warmth", next.temperament.warmth) ||
        !readNumberField(*tempIt, "curiosity", next.temperament.curiosity) ||
        !readNumberField(*tempIt, "calmness", next.temperament.calmness) ||
        !readNumberField(*tempIt, "playfulness", next.temperament.playfulness) ||
        !readNumberField(*tempIt, "directness", next.temperament.directness)) {
        return false;
    }

    const auto scopeIt = j.find("scope");
    if (scopeIt == j.end() || !scopeIt->is_string()) {
        return false;
    }
    next.scope = scopeIt->get<std::string>();
    if (next.scope.empty() || next.scope.size() > 128) {
        return false;
    }
    for (unsigned char c : next.scope) {
        if (c <= 0x20 || c == 0x7F) {
            return false;
        }
    }

    const auto revIt = j.find("revision");
    if (revIt == j.end() || !revIt->is_number_integer() || revIt->is_number_float()) {
        return false;
    }
    if (revIt->is_number_unsigned()) {
        next.revision = revIt->get<std::uint64_t>();
    } else {
        const auto value = revIt->get<std::int64_t>();
        if (value < 0) {
            return false;
        }
        next.revision = static_cast<std::uint64_t>(value);
    }

    out = std::move(next);
    return true;
}

bool readFileAll(const std::filesystem::path& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    return !ifs.bad();
}

void removeQuietly(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

bool atomicWriteLocked(const std::filesystem::path& target, const std::string& data) {
    const std::filesystem::path parent = target.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return false;
        }
    }

    std::filesystem::path tmp = target;
    tmp += "." + randomHexLocked(8) + ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            return false;
        }
        ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        ofs.flush();
        if (!ofs) {
            ofs.close();
            removeQuietly(tmp);
            return false;
        }
        ofs.close();
        if (!ofs) {
            removeQuietly(tmp);
            return false;
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        removeQuietly(tmp);
        return false;
    }
#else
    if (std::rename(tmp.c_str(), target.c_str()) != 0) {
        removeQuietly(tmp);
        return false;
    }
#endif
    return true;
}

bool writeStateLocked(const State& st) {
    return atomicWriteLocked(g_identityPath, stateToJson(st).dump());
}

bool openLocked(const std::string& memoryPath) {
    g_state = State{};
    g_ready = false;
    g_corrupt = false;
    g_identityPath.clear();

    if (memoryPath.empty()) {
        return false;
    }

    try {
        g_identityPath = std::filesystem::u8path(memoryPath + ".identity.json");
        std::error_code ec;
        const bool exists = std::filesystem::exists(g_identityPath, ec);
        if (ec) {
            g_corrupt = true;
            return false;
        }

        if (!exists) {
            State initial;
            initial.temperament = randomTemperamentLocked();
            initial.scope = newScopeLocked(std::string());
            initial.revision = 0;
            if (!writeStateLocked(initial)) {
                g_identityPath.clear();
                return false;
            }
            g_state = std::move(initial);
            g_ready = true;
            return true;
        }

        ec.clear();
        const bool regular = std::filesystem::is_regular_file(g_identityPath, ec);
        if (ec || !regular) {
            g_corrupt = true;
            return false;
        }

        std::string text;
        if (!readFileAll(g_identityPath, text)) {
            g_corrupt = true;
            return false;
        }

        State loaded;
        if (!parseState(text, loaded)) {
            g_corrupt = true;
            return false;
        }

        g_state = std::move(loaded);
        g_ready = true;
        return true;
    } catch (...) {
        g_state = State{};
        g_ready = false;
        g_corrupt = true;
        return false;
    }
}

// ---------------------------------------------------------------------------
// KWS 文本生成
// ---------------------------------------------------------------------------

struct LexiconEntry {
    std::vector<std::vector<std::string>> pronunciations;
};

using Lexicon = std::unordered_map<std::string, LexiconEntry>;

void stripBomInPlace(std::string& s) {
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        s.erase(0, 3);
    }
}

std::vector<std::string> splitFields(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && isAsciiSpace(line[i])) {
            ++i;
        }
        if (i >= line.size()) {
            break;
        }
        const std::size_t begin = i;
        while (i < line.size() && !isAsciiSpace(line[i])) {
            ++i;
        }
        fields.push_back(line.substr(begin, i - begin));
    }
    return fields;
}

void addLexiconPronunciation(Lexicon& lex,
                             const std::string& word,
                             const std::vector<std::string>& tokens) {
    if (word.empty() || tokens.empty()) {
        return;
    }
    auto& entry = lex[word];
    if (entry.pronunciations.size() >= kMaxLexiconProns) {
        return;
    }
    for (const auto& existing : entry.pronunciations) {
        if (existing == tokens) {
            return;
        }
    }
    entry.pronunciations.push_back(tokens);
}

bool loadLexicon(const std::filesystem::path& path, Lexicon& lex) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return false;
    }
    std::string line;
    bool firstLine = true;
    std::size_t lineCount = 0;
    while (std::getline(ifs, line)) {
        if (firstLine) {
            stripBomInPlace(line);
            firstLine = false;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto fields = splitFields(line);
        if (fields.empty()) {
            continue;
        }
        if (fields[0].empty() || fields[0][0] == '#' || fields[0][0] == ';') {
            continue;
        }
        if (fields.size() < 2) {
            continue;
        }
        std::vector<std::string> tokens;
        for (std::size_t i = 1; i < fields.size(); ++i) {
            if (fields[i].empty()) {
                continue;
            }
            if (fields[i][0] == '#') {
                break;
            }
            if (fields[i][0] == '@') {
                continue;
            }
            tokens.push_back(fields[i]);
        }
        if (tokens.empty()) {
            continue;
        }
        const std::string& word = fields[0];
        addLexiconPronunciation(lex, word, tokens);
        const std::string lower = asciiLower(word);
        if (lower != word) {
            addLexiconPronunciation(lex, lower, tokens);
        }
        if (++lineCount >= kMaxLexiconLines) {
            break;
        }
    }
    return true;
}

bool loadTokens(const std::filesystem::path& path, std::unordered_set<std::string>& tokens) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return false;
    }
    std::string line;
    bool firstLine = true;
    while (std::getline(ifs, line)) {
        if (firstLine) {
            stripBomInPlace(line);
            firstLine = false;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto fields = splitFields(line);
        if (fields.empty()) {
            continue;
        }
        if (fields[0].empty() || fields[0][0] == '#' || fields[0][0] == ';') {
            continue;
        }
        if (fields[0][0] == '@') {
            continue;
        }
        tokens.insert(fields[0]);
    }
    return true;
}

const LexiconEntry* findLexiconEntry(const Lexicon& lex, const std::string& word) {
    auto it = lex.find(word);
    if (it != lex.end()) {
        return &it->second;
    }
    const std::string lower = asciiLower(word);
    if (lower != word) {
        it = lex.find(lower);
        if (it != lex.end()) {
            return &it->second;
        }
    }
    return nullptr;
}

std::vector<std::vector<std::string>> pronunciationsForWord(const std::string& word,
                                                            const Lexicon& lex) {
    std::vector<std::vector<std::string>> out;
    if (const LexiconEntry* exact = findLexiconEntry(lex, word)) {
        out = exact->pronunciations;
        return out;
    }

    if (!isValidUtf8(word)) {
        return out;
    }

    // 整词未收录时，按 UTF-8 边界做分词回溯，支持多字姓名逐字拼读。
    std::vector<std::size_t> bounds;
    for (std::size_t i = 0; i < word.size();) {
        bounds.push_back(i);
        const std::size_t len =
            utf8SequenceLength(static_cast<unsigned char>(word[i]));
        if (len == 0) {
            return out;
        }
        i += len;
    }
    bounds.push_back(word.size());

    std::vector<std::vector<std::vector<std::string>>> dp(bounds.size());
    dp[0].push_back(std::vector<std::string>{});
    for (std::size_t bi = 0; bi + 1 < bounds.size(); ++bi) {
        if (dp[bi].empty()) {
            continue;
        }
        for (std::size_t bj = bi + 1; bj < bounds.size(); ++bj) {
            const std::string piece =
                word.substr(bounds[bi], bounds[bj] - bounds[bi]);
            const LexiconEntry* entry = findLexiconEntry(lex, piece);
            if (nullptr == entry) {
                continue;
            }
            for (const auto& prefix : dp[bi]) {
                for (const auto& pron : entry->pronunciations) {
                    if (dp[bj].size() >= kMaxPronunciations) {
                        break;
                    }
                    std::vector<std::string> merged = prefix;
                    merged.insert(merged.end(), pron.begin(), pron.end());
                    dp[bj].push_back(std::move(merged));
                }
            }
        }
    }
    return dp.back();
}

std::string makeKwsLabel(const std::string& word) {
    std::string label;
    label.reserve(word.size());
    for (char c : word) {
        if (isAsciiSpace(c)) {
            label.push_back('_');
        } else {
            label.push_back(c);
        }
    }
    return label;
}

bool pathIsRegularFile(const std::filesystem::path& path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    const bool ok = std::filesystem::is_regular_file(path, ec);
    return ok && !ec;
}

std::filesystem::path resolveResource(const std::string& explicitPath,
                                      const std::string& storedPath,
                                      const char* envName,
                                      const std::filesystem::path& identityDir,
                                      const char* fileName) {
    auto fromText = [](const std::string& text) {
        try {
            return std::filesystem::u8path(text);
        } catch (...) {
            return std::filesystem::path();
        }
    };

    if (!explicitPath.empty()) {
        const auto p = fromText(explicitPath);
        return pathIsRegularFile(p) ? p : std::filesystem::path();
    }
    if (!storedPath.empty()) {
        const auto p = fromText(storedPath);
        return pathIsRegularFile(p) ? p : std::filesystem::path();
    }
    const char* env = std::getenv(envName);
    if (nullptr != env && '\0' != env[0]) {
        const auto p = fromText(std::string(env));
        if (pathIsRegularFile(p)) {
            return p;
        }
    }
    const auto namePath = fromText(fileName);
    if (!identityDir.empty()) {
        const auto p = identityDir / namePath;
        if (pathIsRegularFile(p)) {
            return p;
        }
    }
    try {
        const auto p = std::filesystem::current_path() / namePath;
        if (pathIsRegularFile(p)) {
            return p;
        }
    } catch (...) {
    }
    return std::filesystem::path();
}

std::string buildKeywordsLocked(const std::string& explicitLexiconPath,
                                const std::string& explicitTokensPath) {
    if (!g_ready || g_corrupt || g_state.name.empty()) {
        return std::string();
    }

    const std::filesystem::path identityDir = g_identityPath.parent_path();
    const auto lexiconPath =
        resolveResource(explicitLexiconPath, g_lexiconPath, "NAWA_IDENTITY_LEXICON",
                        identityDir, "lexicon.txt");
    const auto tokensPath =
        resolveResource(explicitTokensPath, g_tokensPath, "NAWA_IDENTITY_TOKENS",
                        identityDir, "tokens.txt");
    if (!pathIsRegularFile(lexiconPath) || !pathIsRegularFile(tokensPath)) {
        return std::string();
    }

    Lexicon lex;
    std::unordered_set<std::string> tokenSet;
    if (!loadLexicon(lexiconPath, lex) || !loadTokens(tokensPath, tokenSet) ||
        tokenSet.empty() || lex.empty()) {
        return std::string();
    }

    auto collectFiltered = [&](const std::string& word) {
        std::vector<std::vector<std::string>> good;
        const auto pronunciations = pronunciationsForWord(word, lex);
        for (const auto& pron : pronunciations) {
            if (pron.empty()) {
                continue;
            }
            bool valid = true;
            for (const auto& token : pron) {
                if (token.empty() || token[0] == '@' || tokenSet.count(token) == 0) {
                    valid = false;
                    break;
                }
            }
            if (!valid) {
                continue;
            }
            bool duplicate = false;
            for (const auto& existing : good) {
                if (existing == pron) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) {
                good.push_back(pron);
            }
            if (good.size() >= kMaxPronunciations) {
                break;
            }
        }
        return good;
    };

    std::string output;
    std::unordered_set<std::string> emitted;
    std::size_t emittedCount = 0;

    auto appendWord = [&](const std::string& word,
                          const std::vector<std::vector<std::string>>& pronunciations) {
        const std::string label = makeKwsLabel(word);
        for (const auto& pron : pronunciations) {
            if (emittedCount >= kMaxKeywords) {
                break;
            }
            std::string line;
            for (std::size_t i = 0; i < pron.size(); ++i) {
                if (i > 0) {
                    line.push_back(' ');
                }
                line += pron[i];
            }
            line += " @";
            line += label;
            if (!emitted.insert(line).second) {
                continue;
            }
            if (!output.empty()) {
                output.push_back('\n');
            }
            output += line;
            ++emittedCount;
        }
    };

    // 主名字必须能生成至少一条合法 KWS，否则整体返回空。
    const auto namePronunciations = collectFiltered(g_state.name);
    if (namePronunciations.empty()) {
        return std::string();
    }
    appendWord(g_state.name, namePronunciations);

    for (const auto& alias : g_state.aliases) {
        if (emittedCount >= kMaxKeywords) {
            break;
        }
        const auto aliasPronunciations = collectFiltered(alias);
        if (aliasPronunciations.empty()) {
            continue;
        }
        appendWord(alias, aliasPronunciations);
    }
    return output;
}

}  // namespace

// ---------------------------------------------------------------------------
// 公开接口
// ---------------------------------------------------------------------------

bool open(const std::string& memoryPath) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lexiconPath.clear();
    g_tokensPath.clear();
    return openLocked(memoryPath);
}

bool open(const std::string& memoryPath,
          const std::string& lexiconPath,
          const std::string& tokensPath) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lexiconPath = lexiconPath;
    g_tokensPath = tokensPath;
    return openLocked(memoryPath);
}

void close() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_ready = false;
    g_corrupt = false;
    g_state = State{};
    g_identityPath.clear();
    g_lexiconPath.clear();
    g_tokensPath.clear();
}

std::string context() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_ready || g_corrupt || g_state.name.empty()) {
        return std::string();
    }
    try {
        nlohmann::json j;
        j["name"] = g_state.name;
        j["aliases"] = g_state.aliases;
        j["temperament"] = temperamentToJson(g_state.temperament);
        j["scope"] = g_state.scope;
        j["revision"] = g_state.revision;
        return j.dump();
    } catch (...) {
        return std::string();
    }
}

bool apply(const std::string& jsonResponse) {
    try {
        if (jsonResponse.empty() || jsonResponse.size() > kMaxInputBytes) {
            return false;
        }
        const auto parsed = nlohmann::json::parse(jsonResponse, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object()) {
            return false;
        }
        const auto eventIt = parsed.find("identity_event");
        if (eventIt == parsed.end() || !eventIt->is_object()) {
            return false;
        }
        const auto& event = *eventIt;

        const auto nameIt = event.find("name");
        const auto aliasesIt = event.find("aliases");
        const auto confidenceIt = event.find("confidence");
        if (nameIt == event.end() || !nameIt->is_string() ||
            aliasesIt == event.end() || !aliasesIt->is_array() ||
            confidenceIt == event.end() || !confidenceIt->is_number()) {
            return false;
        }

        const double confidence = confidenceIt->get<double>();
        if (!std::isfinite(confidence) || confidence < kMinConfidence ||
            confidence > 1.0) {
            return false;
        }

        std::string name;
        if (!normalizeLabel(nameIt->get_ref<const std::string&>(), name)) {
            return false;
        }

        std::vector<std::string> rawAliases;
        rawAliases.reserve(aliasesIt->size());
        for (const auto& item : *aliasesIt) {
            if (!item.is_string()) {
                return false;
            }
            rawAliases.push_back(item.get<std::string>());
        }
        std::vector<std::string> aliases;
        if (!normalizeAliases(rawAliases, name, aliases)) {
            return false;
        }

        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_ready || g_corrupt) {
            return false;
        }

        const bool nameChanged = (g_state.name != name);
        const bool aliasesChanged = (g_state.aliases != aliases);
        if (!nameChanged && !aliasesChanged) {
            return true;
        }
        if (g_state.revision == std::numeric_limits<std::uint64_t>::max()) {
            return false;
        }

        State next = g_state;
        next.name = std::move(name);
        next.aliases = std::move(aliases);
        if (nameChanged) {
            next.scope = newScopeLocked(g_state.scope);
        }
        next.revision = g_state.revision + 1;

        if (!writeStateLocked(next)) {
            return false;
        }
        g_state = std::move(next);
        return true;
    } catch (...) {
        return false;
    }
}

std::string keywords() {
    std::lock_guard<std::mutex> lock(g_mutex);
    try {
        return buildKeywordsLocked(std::string(), std::string());
    } catch (...) {
        return std::string();
    }
}

std::string keywords(const std::string& lexiconPath, const std::string& tokensPath) {
    std::lock_guard<std::mutex> lock(g_mutex);
    try {
        return buildKeywordsLocked(lexiconPath, tokensPath);
    } catch (...) {
        return std::string();
    }
}

void setResources(const std::string& lexiconPath, const std::string& tokensPath) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lexiconPath = lexiconPath;
    g_tokensPath = tokensPath;
}

std::string scope() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_ready || g_corrupt) {
        return std::string();
    }
    return g_state.scope;
}

std::uint64_t revision() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_ready || g_corrupt) {
        return 0;
    }
    return g_state.revision;
}

bool active() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_ready && !g_corrupt && !g_state.name.empty();
}

}  // namespace nawa::identity
