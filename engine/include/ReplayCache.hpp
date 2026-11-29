#pragma once
#include "Types.hpp"
#include <filesystem>
#include <string>
#include <vector>

namespace delta {
struct ReplayCacheKey {
    std::string symbol, broker, server;
    int64_t day_start = 0;
};
class ReplayCache {
public:
    explicit ReplayCache(std::filesystem::path directory);
    bool load(const ReplayCacheKey& key, std::vector<Tick>& ticks) const;
    bool save(const ReplayCacheKey& key, const std::vector<Tick>& ticks) const;
    static std::filesystem::path default_directory();
private:
    std::filesystem::path directory_;
    std::filesystem::path path(const ReplayCacheKey& key) const;
};
}
