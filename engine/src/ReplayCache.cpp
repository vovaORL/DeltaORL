#include "ReplayCache.hpp"
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <system_error>
#ifdef _WIN32
#include <windows.h>
#endif

namespace delta {
namespace {
constexpr uint64_t offset = 14695981039346656037ULL, prime = 1099511628211ULL;
constexpr int64_t day_ms = 86400000;
void hash_byte(uint64_t& hash, unsigned char byte) { hash = (hash ^ byte) * prime; }
void write_num(std::ostream& out, uint64_t value, unsigned bytes, uint64_t& hash) {
    for (unsigned i = 0; i < bytes; ++i) { auto byte = static_cast<unsigned char>(value >> (i * 8)); out.put(static_cast<char>(byte)); hash_byte(hash, byte); }
}
bool read_num(std::istream& in, uint64_t& value, unsigned bytes, uint64_t& hash) {
    value = 0;
    for (unsigned i = 0; i < bytes; ++i) { int byte = in.get(); if (byte == EOF) return false; value |= uint64_t(static_cast<unsigned char>(byte)) << (i * 8); hash_byte(hash, static_cast<unsigned char>(byte)); }
    return true;
}
std::string key_text(const ReplayCacheKey& key) {
    return std::to_string(key.symbol.size()) + ":" + key.symbol + std::to_string(key.broker.size()) + ":" + key.broker + std::to_string(key.server.size()) + ":" + key.server + ":" + std::to_string(key.day_start);
}
bool valid_key(const ReplayCacheKey& key) {
    return !key.symbol.empty() && !key.broker.empty() && !key.server.empty() && key.day_start > 0 && key.day_start % day_ms == 0 && key.day_start <= std::numeric_limits<int64_t>::max() - day_ms && key_text(key).size() <= 4096;
}
bool valid_tick(const Tick& t, const ReplayCacheKey& key, int64_t last) {
    int side = static_cast<int>(t.side);
    return t.symbol == key.symbol && t.has_flags && t.time_msc >= key.day_start && t.time_msc < key.day_start + day_ms && t.time_msc >= last &&
        std::isfinite(t.price) && t.price > 0 && std::isfinite(t.volume) && t.volume > 0 && std::isfinite(t.bid) && std::isfinite(t.ask) && side >= -1 && side <= 1;
}
}
ReplayCache::ReplayCache(std::filesystem::path directory) : directory_(std::move(directory)) {}
std::filesystem::path ReplayCache::default_directory() {
    if (const char* p = std::getenv("DELTAORL_REPLAY_CACHE_DIR"); p && *p) return p;
#ifdef _WIN32
    if (const char* p = std::getenv("LOCALAPPDATA"); p && *p) return std::filesystem::path(p) / "DeltaORL" / "replay";
#else
    if (const char* p = std::getenv("XDG_CACHE_HOME"); p && *p) return std::filesystem::path(p) / "deltaorl" / "replay";
    if (const char* p = std::getenv("HOME"); p && *p) return std::filesystem::path(p) / ".cache" / "deltaorl" / "replay";
#endif
    return {};
}
std::filesystem::path ReplayCache::path(const ReplayCacheKey& key) const {
    uint64_t hash = offset; for (unsigned char c : key_text(key)) hash_byte(hash, c);
    std::ostringstream name; name << "v1-" << std::hex << std::setw(16) << std::setfill('0') << hash << ".ticks";
    return directory_ / name.str();
}
bool ReplayCache::save(const ReplayCacheKey& key, const std::vector<Tick>& ticks) const {
    if (directory_.empty() || !valid_key(key)) return false;
    int64_t last = key.day_start;
    for (const auto& tick : ticks) { if (!valid_tick(tick, key, last)) return false; last = tick.time_msc; }
    std::error_code ec; std::filesystem::create_directories(directory_, ec); if (ec) return false;
    auto target = path(key); auto temp = target;
    temp += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    std::ofstream out(temp, std::ios::binary | std::ios::trunc); if (!out) return false;
    uint64_t hash = offset; auto text = key_text(key);
    out.write("DORLC01\n", 8);
    write_num(out, text.size(), 4, hash); for (unsigned char c : text) { out.put(static_cast<char>(c)); hash_byte(hash, c); }
    write_num(out, ticks.size(), 8, hash);
    for (const auto& t : ticks) {
        write_num(out, static_cast<uint64_t>(t.time_msc), 8, hash);
        write_num(out, std::bit_cast<uint64_t>(t.price), 8, hash); write_num(out, std::bit_cast<uint64_t>(t.volume), 8, hash);
        write_num(out, std::bit_cast<uint64_t>(t.bid), 8, hash); write_num(out, std::bit_cast<uint64_t>(t.ask), 8, hash);
        write_num(out, static_cast<uint32_t>(static_cast<int32_t>(t.side)), 4, hash); write_num(out, t.flags, 4, hash);
    }
    uint64_t ignored = offset; write_num(out, hash, 8, ignored); out.flush(); bool good = out.good(); out.close(); good = good && !out.fail();
    if (good) {
#ifdef _WIN32
        good = MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
        std::filesystem::rename(temp, target, ec); good = !ec;
#endif
    }
    if (!good) std::filesystem::remove(temp, ec);
    return good;
}
bool ReplayCache::load(const ReplayCacheKey& key, std::vector<Tick>& ticks) const {
    if (directory_.empty() || !valid_key(key)) return false;
    std::ifstream in(path(key), std::ios::binary | std::ios::ate); if (!in) return false;
    auto size = in.tellg(); if (size < 28) return false; in.seekg(0);
    char magic[8]; if (!in.read(magic, 8) || std::string(magic, 8) != "DORLC01\n") return false;
    uint64_t hash = offset, value = 0; if (!read_num(in, value, 4, hash) || value > 4096) return false;
    std::string text; for (uint64_t i = 0; i < value; ++i) { int c = in.get(); if (c == EOF) return false; text.push_back(static_cast<char>(c)); hash_byte(hash, static_cast<unsigned char>(c)); }
    if (text != key_text(key) || !read_num(in, value, 8, hash)) return false;
    auto position = in.tellg(); if (position < 0 || value > static_cast<uint64_t>((size - position - std::streamoff(8)) / 48) || size - position != static_cast<std::streamoff>(value * 48 + 8)) return false;
    std::vector<Tick> loaded; loaded.reserve(static_cast<size_t>(value)); int64_t last = key.day_start;
    for (uint64_t i = 0; i < value; ++i) {
        Tick t; t.symbol = key.symbol; uint64_t n;
        if (!read_num(in, n, 8, hash)) return false;
        t.time_msc = static_cast<int64_t>(n);
        if (!read_num(in, n, 8, hash)) return false;
        t.price = std::bit_cast<double>(n);
        if (!read_num(in, n, 8, hash)) return false;
        t.volume = std::bit_cast<double>(n);
        if (!read_num(in, n, 8, hash)) return false;
        t.bid = std::bit_cast<double>(n);
        if (!read_num(in, n, 8, hash)) return false;
        t.ask = std::bit_cast<double>(n);
        if (!read_num(in, n, 4, hash) || (n != 0 && n != 1 && n != UINT32_MAX)) return false;
        t.side = static_cast<TradeSide>(static_cast<int32_t>(n));
        if (!read_num(in, n, 4, hash)) return false;
        t.flags = static_cast<uint32_t>(n); t.has_flags = true;
        if (!valid_tick(t, key, last)) return false;
        last = t.time_msc; loaded.push_back(t);
    }
    uint64_t stored, ignored = offset; if (!read_num(in, stored, 8, ignored) || stored != hash) return false;
    ticks = std::move(loaded); return true;
}
}
