#include "ReplayCache.hpp"
#include "ClusterAggregator.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace delta;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
int main() {
    auto dir = std::filesystem::temp_directory_path() / ("deltaorl-cache-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        ReplayCache cache(dir);
        ReplayCacheKey key{"EURUSD", "Broker", "Server", 1704153600000};
        std::vector<Tick> original = {
            {key.symbol, key.day_start, 1.1234567890123, 1.25, TradeSide::Buy, 1.1234, 1.1235, 2, true},
            {key.symbol, key.day_start + 1, 1.1234567890456, 2.5, TradeSide::Sell, 1.1235, 1.1236, 4, true},
            {key.symbol, key.day_start + 60000, 1.1234567890789, 3.75, TradeSide::Sell, 1.1236, 1.1237, 2, true}
        };
        check(cache.save(key, original), "save");
        std::vector<Tick> loaded;
        check(cache.load(key, loaded) && loaded.size() == original.size(), "load");
        for (size_t i = 0; i < loaded.size(); ++i) {
            const auto& a = original[i]; const auto& b = loaded[i];
            check(a.symbol == b.symbol && a.time_msc == b.time_msc && a.price == b.price && a.volume == b.volume && a.bid == b.bid && a.ask == b.ask && a.side == b.side && a.flags == b.flags && b.has_flags, "tick roundtrip");
        }
        ClusterAggregator before, after;
        before.set_symbol(key.symbol, 0.00001); after.set_symbol(key.symbol, 0.00001);
        for (const auto& tick : original) before.process_tick(tick);
        for (const auto& tick : loaded) after.process_tick(tick);
        check(before.serialize_snapshot_json(1000) == after.serialize_snapshot_json(1000), "candle equality");
        for (auto other : {ReplayCacheKey{"GBPUSD", "Broker", "Server", key.day_start}, ReplayCacheKey{"EURUSD", "Other", "Server", key.day_start}, ReplayCacheKey{"EURUSD", "Broker", "Other", key.day_start}, ReplayCacheKey{"EURUSD", "Broker", "Server", key.day_start + 86400000}})
            check(!cache.load(other, loaded), "identity isolation");
        auto invalid = original; invalid[0].has_flags = false;
        check(!cache.save(key, invalid), "missing flags");
        auto file = std::filesystem::directory_iterator(dir)->path();
        std::filesystem::resize_file(file, std::filesystem::file_size(file) - 1);
        check(!cache.load(key, loaded), "truncated cache");
        check(cache.save(key, original), "rewrite");
        std::fstream stream(file, std::ios::in | std::ios::out | std::ios::binary);
        stream.seekg(-10, std::ios::end); char byte; stream.get(byte); stream.seekp(-10, std::ios::end); stream.put(byte ^ 1); stream.close();
        check(!cache.load(key, loaded), "corrupted cache");
        std::filesystem::remove_all(dir);
        std::cout << "Replay cache tests passed\n";
    } catch (...) { std::filesystem::remove_all(dir); throw; }
}
