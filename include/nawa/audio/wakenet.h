#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace nawa {

class WakeNet {
public:
    WakeNet();
    ~WakeNet();

    WakeNet(WakeNet&&) noexcept;
    WakeNet& operator=(WakeNet&&) noexcept;

    WakeNet(const WakeNet&) = delete;
    WakeNet& operator=(const WakeNet&) = delete;

    void open(const std::string& directory);
    void reset();
    void accept(const float* pcm, int n);
    bool hit(int64_t beginSample, int64_t endSample);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nawa
