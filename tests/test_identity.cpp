/**
 * @file test_identity.cpp
 * @brief 身份模块单元测试：初始状态、校验、持久化、scope、损坏保护与 KWS 生成
 * @date 2026-12-24
 */
#include "nawa/identity.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": "      \
                      << #cond << std::endl;                                 \
            ++g_failures;                                                    \
            return;                                                          \
        }                                                                    \
    } while (0)

bool writeText(const fs::path& path, const std::string& text) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return false;
    }
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    ofs.flush();
    return static_cast<bool>(ofs);
}

std::string readText(const fs::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return std::string();
    }
    return std::string(std::istreambuf_iterator<char>(ifs),
                       std::istreambuf_iterator<char>());
}

void testInitialStateAndPersistence(const fs::path& root) {
    const fs::path memoryPath = root / "memory.db";
    fs::path identityPath = memoryPath;
    identityPath += ".identity.json";

    CHECK(nawa::identity::open(memoryPath.string()));
    CHECK(!nawa::identity::active());
    CHECK(nawa::identity::context().empty());
    CHECK(nawa::identity::revision() == 0);
    CHECK(!nawa::identity::scope().empty());

    CHECK(fs::exists(identityPath));
    const auto j = nlohmann::json::parse(readText(identityPath), nullptr, false);
    CHECK(!j.is_discarded());
    CHECK(j["version"] == 1);
    CHECK(j["name"].get<std::string>().empty());
    CHECK(j["aliases"].is_array() && j["aliases"].empty());
    CHECK(j["revision"] == 0);
    CHECK(j["scope"].get<std::string>() == nawa::identity::scope());
    CHECK(j["temperament"].is_object());
    CHECK(j["temperament"].size() == 5);
    const std::string temperamentText = j["temperament"].dump();

    const std::string initialScope = nawa::identity::scope();

    // 不完整/非法 identity_event 全部拒绝，状态不变。
    CHECK(!nawa::identity::apply(""));
    CHECK(!nawa::identity::apply("{"));
    CHECK(!nawa::identity::apply(R"({"answer":"x"})"));
    CHECK(!nawa::identity::apply(R"({"identity_event":null})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"星野","confidence":0.95}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":[],"confidence":0.2}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":[],"confidence":0.89}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"","aliases":[],"confidence":0.95}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"   ","aliases":[],"confidence":0.95}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":["星野"],"confidence":0.95}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":["a","a"],"confidence":0.95}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":[1],"confidence":0.95}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":[],"confidence":1.5}})"));
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":123,"aliases":[],"confidence":0.95}})"));
    CHECK(!nawa::identity::active());
    CHECK(nawa::identity::revision() == 0);
    CHECK(nawa::identity::scope() == initialScope);

    // 合法完整事件：命名并建立别名。
    CHECK(nawa::identity::apply(
        R"({"identity_event":{"name":" 星野 ","aliases":["小星"],"confidence":0.95}})"));
    CHECK(nawa::identity::active());
    CHECK(nawa::identity::revision() == 1);
    const std::string scope1 = nawa::identity::scope();
    CHECK(!scope1.empty() && scope1 != initialScope);

    const std::string contextText = nawa::identity::context();
    const auto ctx = nlohmann::json::parse(contextText, nullptr, false);
    CHECK(!ctx.is_discarded());
    CHECK(ctx["name"] == "星野");
    CHECK(ctx["aliases"].size() == 1 && ctx["aliases"][0] == "小星");
    CHECK(ctx["scope"] == scope1);
    CHECK(ctx["revision"] == 1);
    CHECK(ctx["temperament"].dump() == temperamentText);

    // 重新打开：气质、scope、revision 与上下文保持持久。
    nawa::identity::close();
    CHECK(nawa::identity::open(memoryPath.string()));
    CHECK(nawa::identity::active());
    CHECK(nawa::identity::revision() == 1);
    CHECK(nawa::identity::scope() == scope1);
    CHECK(nawa::identity::context() == contextText);
    const auto j2 = nlohmann::json::parse(readText(identityPath), nullptr, false);
    CHECK(!j2.is_discarded());
    CHECK(j2["temperament"].dump() == temperamentText);

    // 仅别名变化：scope 不变，revision +1。
    CHECK(nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":["小星","星"],"confidence":0.9}})"));
    CHECK(nawa::identity::revision() == 2);
    CHECK(nawa::identity::scope() == scope1);

    // 幂等重放：不增加 revision。
    CHECK(nawa::identity::apply(
        R"({"identity_event":{"name":"星野","aliases":["小星","星"],"confidence":0.9}})"));
    CHECK(nawa::identity::revision() == 2);

    // KWS 资源不存在时返回空。
    CHECK(nawa::identity::keywords().empty());

    const fs::path lexiconPath = root / "lexicon.txt";
    const fs::path tokensPath = root / "tokens.txt";
    CHECK(writeText(lexiconPath,
                    "星野 x ing y e\n"
                    "小星 x iǎo x ing\n"
                    "星 x ing\n"
                    "月见 y ue j ian\n"
                    "小月 x iǎo y ue\n"));
    CHECK(writeText(tokensPath,
                    "x 0\n"
                    "ing 1\n"
                    "y 2\n"
                    "e 3\n"
                    "iǎo 4\n"
                    "ue 5\n"
                    "j 6\n"
                    "ian 7\n"));

    const std::string expectedKws =
        "x ing y e @星野\n"
        "x iǎo x ing @小星\n"
        "x ing @星";
    CHECK(nawa::identity::keywords() == expectedKws);
    CHECK(nawa::identity::keywords(lexiconPath.string(), tokensPath.string()) ==
          expectedKws);

    // 词表缺少主名字所需 token 时无法生成，返回空。
    const fs::path partialTokens = root / "tokens_missing.txt";
    CHECK(writeText(partialTokens, "x 0\ning 1\ny 2\n"));
    CHECK(nawa::identity::keywords(lexiconPath.string(), partialTokens.string()).empty());
    // 词典缺失同样返回空。
    CHECK(nawa::identity::keywords((root / "no_such_lexicon.txt").string(),
                                   tokensPath.string())
              .empty());

    // 改名：生成新 scope，revision +1，KWS 使用新名字与别名。
    CHECK(nawa::identity::apply(
        R"({"identity_event":{"name":"月见","aliases":["小月"],"confidence":0.9}})"));
    CHECK(nawa::identity::revision() == 3);
    const std::string scope2 = nawa::identity::scope();
    CHECK(!scope2.empty() && scope2 != scope1);
    const std::string renamedKws = nawa::identity::keywords();
    CHECK(renamedKws ==
          "y ue j ian @月见\n"
          "x iǎo y ue @小月");
    CHECK(renamedKws.find("星野") == std::string::npos);
    CHECK(nawa::identity::context().find("月见") != std::string::npos);

    // 改名后仅改别名：scope 保持。
    CHECK(nawa::identity::apply(
        R"({"identity_event":{"name":"月见","aliases":["小月","月"],"confidence":0.95}})"));
    CHECK(nawa::identity::revision() == 4);
    CHECK(nawa::identity::scope() == scope2);

    nawa::identity::close();
    CHECK(nawa::identity::open(memoryPath.string()));
    CHECK(nawa::identity::scope() == scope2);
    CHECK(nawa::identity::revision() == 4);
    CHECK(nawa::identity::keywords() == renamedKws);
    nawa::identity::close();
}

void testCorruptProtection(const fs::path& root) {
    const fs::path brokenMemory = root / "broken.db";
    fs::path brokenPath = brokenMemory;
    brokenPath += ".identity.json";
    const std::string garbage = "{not-json";
    CHECK(writeText(brokenPath, garbage));

    CHECK(!nawa::identity::open(brokenMemory.string()));
    CHECK(!nawa::identity::active());
    CHECK(nawa::identity::scope().empty());
    CHECK(nawa::identity::revision() == 0);
    CHECK(nawa::identity::context().empty());
    CHECK(nawa::identity::keywords().empty());
    CHECK(!nawa::identity::apply(
        R"({"identity_event":{"name":"月见","aliases":[],"confidence":0.99}})"));
    // 损坏文件保持原样，不被初始状态或新事件覆盖。
    CHECK(readText(brokenPath) == garbage);

    // 结构不完整（缺字段）也按损坏保护处理。
    const fs::path brokenMemory2 = root / "broken2.db";
    fs::path brokenPath2 = brokenMemory2;
    brokenPath2 += ".identity.json";
    const std::string incomplete =
        R"({"version":1,"name":"星野","aliases":[],"scope":"abc"})";
    CHECK(writeText(brokenPath2, incomplete));
    CHECK(!nawa::identity::open(brokenMemory2.string()));
    CHECK(!nawa::identity::active());
    CHECK(readText(brokenPath2) == incomplete);

    // 空路径拒绝；移除损坏文件后重新创建空名初始状态。
    nawa::identity::close();
    CHECK(!nawa::identity::open(std::string()));
    std::error_code ec;
    fs::remove(brokenPath2, ec);
    CHECK(!ec);
    CHECK(nawa::identity::open(brokenMemory2.string()));
    CHECK(!nawa::identity::active());
    CHECK(nawa::identity::revision() == 0);
    CHECK(!nawa::identity::scope().empty());
    nawa::identity::close();
}

}  // namespace

int main() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root =
        fs::temp_directory_path() /
        ("nawa_identity_test_" + std::to_string(static_cast<long long>(stamp)));
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) {
        std::cerr << "cannot create temp dir" << std::endl;
        return 1;
    }

    testInitialStateAndPersistence(root);
    testCorruptProtection(root);

    fs::remove_all(root, ec);
    if (g_failures != 0) {
        std::cerr << g_failures << " identity test(s) failed" << std::endl;
        return 1;
    }
    std::cout << "identity tests passed" << std::endl;
    return 0;
}
