#include "ClusterAggregator.hpp"
#include "ReplayCache.hpp"
#include "MT5Receiver.hpp"
#include "MT5FileReader.hpp"
#include "MarketSimulator.hpp"
#include "WSServer.hpp"
#include "Json.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <iomanip>
#include <iostream>
#include <locale>
#include <mutex>
#include <thread>

using namespace delta;
namespace {
volatile std::sig_atomic_t stopped = 0;
void stop_signal(int) { stopped = 1; }
std::pair<double, double> symbol_defaults(std::string symbol) {
    std::transform(symbol.begin(), symbol.end(), symbol.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    auto has = [&](const char* part) { return symbol.find(part) != std::string::npos; };
    if (has("JPY")) return {0.01, 150};
    if (has("XAU") || has("GOLD")) return {0.1, 2750};
    if (has("XAG") || has("SILVER")) return {0.01, 33};
    if (has("BTC")) return {1, 95000};
    if (has("ETH")) return {0.1, 3300};
    if (has("SOL") || has("BNB")) return {0.05, 200};
    if (has("US30") || has("DJI") || has("DJ30") || has("DOW") || has("WALLSTREET")) return {1, 44000};
    if (has("NAS100") || has("US100") || has("USTEC") || has("NDX") || has("TECH")) return {0.25, 21000};
    if (has("US500") || has("SPX") || has("SP500")) return {0.1, 6000};
    if (has("GER40") || has("DAX")) return {0.5, 19500};
    if (has("OIL") || has("WTI") || has("BRENT")) return {0.01, 70};
    if (has("GAS")) return {0.005, 2.5};
    return {0.0001, has("GBP") ? 1.3 : 1.085};
}
void validate_text(const std::string& text, size_t limit) {
    if (text.size() > limit || std::any_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == ';'; }))
        throw std::invalid_argument("Invalid protocol text");
}
std::ostringstream json_stream() { std::ostringstream s; s.imbue(std::locale::classic()); s << std::setprecision(17); return s; }
}
int main(int argc, char** argv) {
    std::signal(SIGINT, stop_signal); std::signal(SIGTERM, stop_signal);
    bool auto_feeder = true, demo = true, bridge = false;
    int mt5_port = 9190, ws_port = 9191;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--bridge") { bridge = true; auto_feeder = false; demo = false; }
        else if (std::string(argv[i]) == "--no-feeder") auto_feeder = false;
        else if (std::string(argv[i]) == "--no-demo") demo = false;
        else if ((std::string(argv[i]) == "--mt5-port" || std::string(argv[i]) == "--ws-port") && i + 1 < argc) {
            bool mt5 = std::string(argv[i]) == "--mt5-port";
            std::string value = argv[++i]; int port = 0;
            auto parsed = std::from_chars(value.data(), value.data() + value.size(), port);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || port < 1 || port > 65535) return 2;
            (mt5 ? mt5_port : ws_port) = port;
        }
        else { std::cerr << "Usage: delta_engine [--bridge] [--no-feeder] [--no-demo] [--mt5-port N] [--ws-port N]\n"; return 2; }
    }
    std::cout << "DeltaORL C++20 Engine\n";
    ClusterAggregator aggregator;
    ClusterAggregator replay;
    ClusterAggregator replay_index_aggregator;
    struct ReplayCheckpoint { size_t position; Candle candle; };
    struct ReplayBar { size_t begin, end; Candle candle; std::vector<ReplayCheckpoint> checkpoints; };
    std::vector<ReplayBar> replay_bars;
    std::vector<Tick> replay_ticks;
    size_t replay_position = 0;
    uint64_t replay_owner = 0;
    bool replay_loading = false, replay_chunk_open = false, replay_cancel_pending = false;
    auto replay_started = std::chrono::steady_clock::now(), replay_activity = replay_started, replay_last_report = replay_started;
    auto replay_timeout = std::chrono::milliseconds(60000);
    if (const char* value = std::getenv("DELTAORL_REPLAY_TIMEOUT_MS")) {
        int ms = 0; auto end = value + std::char_traits<char>::length(value);
        auto parsed = std::from_chars(value, end, ms);
        if (parsed.ec == std::errc{} && parsed.ptr == end && ms >= 100 && ms <= 3600000) replay_timeout = std::chrono::milliseconds(ms);
    }
    int replay_protocol = 0;
    int64_t replay_day_start = 0, replay_next = 0, replay_chunk_end = 0, replay_last = 0;
    int replay_initial_second = -1;
    uint64_t replay_load_id = 0;
    uint64_t replay_expected_count = 0, replay_chunk_count = 0, replay_source_count = 0;
    std::string replay_symbol;
    ReplayCache replay_cache(ReplayCache::default_directory());
    ReplayCacheKey replay_cache_key;
    MT5FileReader files;
    MT5Receiver receiver(mt5_port);
    MarketSimulator simulator;
    WSServer server(ws_port);
    std::mutex state;
    bool broker_ready = false, loading = false, received_tick = false;
    int64_t live_history_first_ms = 0, live_history_last_ms = 0;
    uint64_t live_history_ticks = 0;
    uint64_t demo_generation = 1;
    std::string requested_symbol = "EURUSD";
    std::vector<DOMEntry> real_dom;
    std::vector<uint64_t> pending_connections;
    auto snapshot = [&](uint64_t id = 0) {
        server.send_to(id, aggregator.serialize_snapshot_json(1000));
        const size_t count = aggregator.get_candle_count();
        for (size_t skip = 1000; skip < count; skip += 500) {
            auto history = aggregator.serialize_snapshot_json(500, skip);
            history.replace(history.find("\"snapshot\""), 10, "\"history_chunk\"");
            server.send_to(id, history);
        }
        server.send_to(id, aggregator.serialize_profile_json());
    };
    auto load_result = [&](uint64_t id, bool success, const std::string& symbol, const std::string& message) {
        server.send_to(id, "{\"type\":\"mt5_load_result\",\"count\":" + std::string(success ? "1" : "0") + ",\"symbol\":" + json_quote(symbol) + ",\"msg\":" + json_quote(message) + "}");
    };
    auto terminals = [&](uint64_t id) {
        auto terms = files.detect_terminals();
        auto ss = json_stream(); ss << "{\"type\":\"mt5_terminals\",\"terminals\":[";
        for (size_t i = 0; i < terms.size(); ++i) {
            if (i) ss << ',';
            ss << "{\"id\":" << json_quote(terms[i].terminal_id) << ",\"path\":" << json_quote(terms[i].root_path) << ",\"servers\":[";
            for (size_t j = 0; j < terms[i].servers.size(); ++j) { if (j) ss << ','; ss << json_quote(terms[i].servers[j]); }
            ss << "]}";
        }
        ss << "]}"; server.send_to(id, ss.str());
    };
    auto demo_symbol = [&](const std::string& symbol) {
        auto [step, price] = symbol_defaults(symbol);
        aggregator.set_symbol(symbol, step); demo_generation = simulator.set_symbol(symbol, price, step);
        simulator.set_enabled(demo); loading = false; real_dom.clear();
    };
    auto tick_message = [&](const Tick& tick) {
        auto ss = json_stream();
        ss << "{\"type\":\"tick\",\"sym\":" << json_quote(tick.symbol) << ",\"p\":" << tick.price
           << ",\"v\":" << tick.volume << ",\"s\":" << static_cast<int>(tick.side) << ",\"t\":" << tick.time_msc << '}';
        server.broadcast(ss.str());
    };
    auto replay_index_tick = [&](const Tick& tick, size_t index) {
        auto bucket = (tick.time_msc / 1000 / replay_index_aggregator.get_timeframe()) * replay_index_aggregator.get_timeframe();
        if (replay_bars.empty() || replay_bars.back().candle.time_sec != bucket) {
            if (!replay_bars.empty()) {
                replay_bars.back().end = index;
                replay_bars.back().candle = replay_index_aggregator.latest_candle();
            }
            Candle marker; marker.time_sec = bucket;
            replay_bars.push_back({index, index, marker, {}});
        }
        replay_index_aggregator.process_tick(tick);
        if ((index + 1 - replay_bars.back().begin) % 8192 == 0)
            replay_bars.back().checkpoints.push_back({index + 1, replay_index_aggregator.latest_candle()});
    };
    auto replay_finalize_index = [&] {
        if (!replay_bars.empty()) {
            replay_bars.back().end = replay_ticks.size();
            replay_bars.back().candle = replay_index_aggregator.latest_candle();
        }
    };
    auto replay_seek = [&](size_t target) {
        target = std::min(target, replay_ticks.size());
        auto it = std::upper_bound(replay_bars.begin(), replay_bars.end(), target,
            [](size_t value, const ReplayBar& bar) { return value < bar.end; });
        size_t completed = static_cast<size_t>(it - replay_bars.begin());
        std::vector<Candle> prefix;
        size_t first = 0;
        prefix.reserve(completed - first);
        for (size_t i = first; i < completed; ++i) prefix.push_back(replay_bars[i].candle);
        size_t start = completed ? replay_bars[completed - 1].end : 0;
        if (it != replay_bars.end() && target > it->begin) {
            auto checkpoint = std::upper_bound(it->checkpoints.begin(), it->checkpoints.end(), target,
                [](size_t value, const ReplayCheckpoint& item) { return value < item.position; });
            if (checkpoint != it->checkpoints.begin()) {
                --checkpoint;
                prefix.push_back(checkpoint->candle);
                start = checkpoint->position;
            }
        }
        replay.restore_completed(prefix);
        for (size_t i = start; i < target; ++i) replay.process_tick(replay_ticks[i]);
        replay_position = target;
    };
    auto replay_snapshot = [&](uint64_t step_request_id = 0, int64_t cursor_time = 0) {
        auto json = replay.serialize_snapshot_json(1000);
        auto pos = json.find("\"snapshot\"");
        if (pos != std::string::npos) json.replace(pos, 10, "\"replay_snapshot\"");
        const auto status = "{\"position\":" + std::to_string(replay_position) + ",\"total\":" + std::to_string(replay_ticks.size()) +
            ",\"time_msc\":" + std::to_string(cursor_time ? cursor_time : (replay_position ? replay_ticks[replay_position - 1].time_msc : replay_day_start)) +
            ",\"day_start\":" + std::to_string(replay_day_start) + (replay_load_id ? ",\"load_request_id\":" + std::to_string(replay_load_id) : "") + (step_request_id ? ",\"step_request_id\":" + std::to_string(step_request_id) : "") + "}";
        json.insert(json.size() - 1, ",\"replay_status\":" + status);
        server.send_to(replay_owner, json);
        const size_t count = replay.get_candle_count();
        for (size_t skip = 1000; skip < count; skip += 500) {
            auto history = replay.serialize_snapshot_json(500, skip);
            history.replace(history.find("\"snapshot\""), 10, "\"replay_history_chunk\"");
            server.send_to(replay_owner, history);
        }
        server.send_to(replay_owner, "{\"type\":\"replay_status\"," + status.substr(1));
    };
    auto replay_progress = [&] {
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - replay_started).count();
        auto minutes = (replay_next - replay_day_start) / 60000;
        auto message = "{\"type\":\"replay_progress\",\"minutes\":" + std::to_string(minutes) +
            ",\"source\":" + std::to_string(replay_source_count) + ",\"received\":" + std::to_string(replay_ticks.size()) +
            ",\"elapsed_ms\":" + std::to_string(elapsed) + "}";
        server.send_to(replay_owner, message);
        replay_last_report = now;
    };
    auto replay_fail = [&](const std::string& message) {
        if (!replay_loading) return;
        std::cerr << "[Replay] " << replay_symbol << " error=" << message << " minutes=" << (replay_next - replay_day_start) / 60000
                  << " source=" << replay_source_count << " received=" << replay_ticks.size() << std::endl;
        replay_loading = false;
        replay_ticks.clear();
        if (replay_protocol == 2 && receiver.is_connected()) {
            replay_cancel_pending = receiver.send_command("HISTORY_CANCEL\n");
        }
        server.send_to(replay_owner, "{\"type\":\"replay_error\",\"msg\":" + json_quote(message) + "}");
    };
    receiver.set_history_tick_callback([&](const Tick& tick) {
        std::lock_guard lock(state);
        if (!replay_loading) return;
        if (replay_protocol == 2 && (!replay_chunk_open || tick.symbol != replay_symbol || !tick.has_flags ||
            tick.time_msc < replay_next || tick.time_msc > replay_chunk_end || tick.time_msc < replay_last ||
            replay_chunk_count >= replay_expected_count)) {
            replay_fail("Помилка порядку, кількості або прапорців історичних тіків"); return;
        }
        replay_activity = std::chrono::steady_clock::now();
        replay_last = tick.time_msc;
        ++replay_chunk_count;
        replay_index_tick(tick, replay_ticks.size());
        replay_ticks.push_back(tick);
    });
    auto replay_finish = [&] {
        replay_finalize_index();
        replay_progress();
        std::cout << "[Replay] complete symbol=" << replay_symbol << " ticks=" << replay_ticks.size()
                  << " elapsed_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - replay_started).count() << std::endl;
        replay_loading = false;
        if (replay_initial_second >= 0) {
            const int64_t limit = replay_day_start + static_cast<int64_t>(replay_initial_second) * 1000;
            auto it = std::upper_bound(replay_ticks.begin(), replay_ticks.end(), limit,
                [](int64_t time, const Tick& tick) { return time < tick.time_msc; });
            size_t target = static_cast<size_t>(it - replay_ticks.begin());
            int64_t cursor_time = limit;
            if (replay_initial_second == 0 && target == 0 && !replay_ticks.empty()) {
                target = 1;
                cursor_time = replay_ticks.front().time_msc;
            }
            replay_seek(target);
            std::cout << "[Replay] initial second=" << replay_initial_second << " position=" << replay_position
                      << " cursor_ms=" << cursor_time << std::endl;
            replay_snapshot(0, cursor_time);
        } else {
            if (!replay_ticks.empty()) replay.process_tick(replay_ticks[replay_position++]);
            replay_snapshot();
        }
    };
    receiver.set_history_ready_callback([&] {
        std::lock_guard lock(state);
        if (replay_loading && replay_protocol == 1) replay_finish();
    });
    receiver.set_history_control_callback([&](const std::string& line) {
        std::lock_guard lock(state);
        if (line == "HIST_CANCELLED") { replay_cancel_pending = false; return; }
        if (!replay_loading || replay_protocol != 2) return;
        replay_activity = std::chrono::steady_clock::now();
        std::istringstream input(line);
        std::string kind, field;
        std::vector<std::string> fields;
        while (std::getline(input, field, ';')) fields.push_back(field);
        auto parse = [](const std::string& value) -> int64_t {
            int64_t result = 0;
            auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || result < 0)
                throw std::invalid_argument("Invalid history control value");
            return result;
        };
        if (fields.empty()) { replay_fail("Порожнє повідомлення історії"); return; }
        if (fields[0] == "HIST_BEGIN" && fields.size() == 4) {
            auto from = parse(fields[1]), to = parse(fields[2]), count = parse(fields[3]);
            if (replay_chunk_open || from != replay_next || to < from || to > replay_day_start + 86400000 - 1) {
                replay_fail("Непослідовні межі історії"); return;
            }
            replay_chunk_end = to; replay_expected_count = static_cast<uint64_t>(count);
            replay_source_count += replay_expected_count;
            replay_chunk_count = 0; replay_chunk_open = true;
        } else if (fields[0] == "HIST_END" && fields.size() == 2) {
            auto count = static_cast<uint64_t>(parse(fields[1]));
            if (!replay_chunk_open || count != replay_expected_count || count != replay_chunk_count) {
                replay_fail("Кількість історичних тіків не збігається"); return;
            }
            replay_chunk_open = false; replay_next = replay_chunk_end + 1;
        } else if (fields[0] == "HIST_READY" && fields.size() == 2) {
            auto total = static_cast<uint64_t>(parse(fields[1]));
            if (replay_chunk_open || replay_next != replay_day_start + 86400000 || total != replay_ticks.size()) {
                replay_fail("Історію дня передано не повністю"); return;
            }
            const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            if (replay_day_start + 86400000 <= now_ms && !replay_cache.save(replay_cache_key, replay_ticks))
                std::cerr << "[Replay] Cache unavailable; continuing without cache" << std::endl;
            replay_finish();
        } else replay_fail("Неправильне повідомлення історії");
    });
    receiver.set_history_error_callback([&](const std::string& message) {
        std::lock_guard lock(state);
        replay_fail(message);
    });
    receiver.set_connection_callback([&](bool connected) {
        if (connected) return;
        std::lock_guard lock(state);
        std::cout << "[MT5] Disconnected" << std::endl;
        replay_fail("З’єднання з MT5 втрачено"); replay_cancel_pending = false;
        broker_ready = false;
        demo_symbol(requested_symbol);
        for (auto id : pending_connections) load_result(id, false, requested_symbol, "З'єднання з MT5 втрачено.");
        pending_connections.clear(); snapshot();
    });
    receiver.set_handshake_callback([&](const std::string& symbol, double step, int) {
        std::lock_guard lock(state);
        replay_fail("Сесію MT5 змінено під час завантаження історії");
        received_tick = false;
        live_history_first_ms = live_history_last_ms = 0;
        live_history_ticks = 0;
        std::cout << "[MT5] HELLO " << symbol << std::endl;
        simulator.set_enabled(false); broker_ready = true; loading = true; real_dom.clear();
        requested_symbol = symbol; aggregator.set_symbol(symbol, step); snapshot();
    });
    receiver.set_tick_callback([&](const Tick& tick) {
        std::lock_guard lock(state);
        if (!broker_ready || tick.symbol != aggregator.get_symbol()) return;
        received_tick = true;
        if (loading) {
            if (!live_history_ticks) live_history_first_ms = tick.time_msc;
            live_history_last_ms = tick.time_msc;
            ++live_history_ticks;
        }
        aggregator.process_tick(tick);
        if (!loading) tick_message(tick);
    });
    receiver.set_ready_callback([&] {
        std::lock_guard lock(state);
        if (!broker_ready) return;
        std::cout << "[MT5] READY; received ticks: " << receiver.get_total_ticks() << std::endl;
        std::cout << "[MT5] LIVE history: first_ms=" << live_history_first_ms
                  << " last_ms=" << live_history_last_ms << " ticks=" << live_history_ticks
                  << " timeframe_sec=" << aggregator.get_timeframe()
                  << " candles=" << aggregator.get_candle_count() << std::endl;
        loading = false; snapshot();
        for (auto id : pending_connections) load_result(id, true, aggregator.get_symbol(), "MT5 підключено, історію завантажено.");
        pending_connections.clear();
    });
    receiver.set_dom_callback([&](const std::string& symbol, const std::vector<DOMEntry>& dom) {
        std::lock_guard lock(state);
        if (broker_ready && symbol == aggregator.get_symbol()) real_dom = dom;
    });
    receiver.set_error_callback([&](const std::string& symbol, const std::string& message) {
        std::lock_guard lock(state);
        broker_ready = false; demo_symbol(requested_symbol);
        if (pending_connections.empty()) load_result(0, false, symbol, message);
        else for (auto id : pending_connections) load_result(id, false, symbol, message);
        pending_connections.clear(); snapshot();
    });
    server.set_message_callback([&](uint64_t id, const std::string& message) {
        try {
            JsonCommand command(message);
            auto action = command.string("action");
            std::lock_guard lock(state);
            if (action == "load_replay") {
                std::string date = command.string("date");
                if (date.size() != 10 || date[4] != '-' || date[7] != '-' ||
                    std::any_of(date.begin(), date.end(), [](unsigned char c) { return !std::isdigit(c) && c != '-'; }))
                    throw std::invalid_argument("Invalid date");
                if (!receiver.supports_history() || !broker_ready || !receiver.is_connected()) throw std::invalid_argument("Replay потребує оновленого DeltaBridge або Python MT5 feeder");
                if (replay_loading || replay_cancel_pending) throw std::invalid_argument("Історія завантажується або очікується підтвердження скасування");
                int year = std::stoi(date.substr(0, 4)), month = std::stoi(date.substr(5, 2)), day = std::stoi(date.substr(8, 2));
                std::chrono::year_month_day calendar{std::chrono::year{year}, std::chrono::month{static_cast<unsigned>(month)}, std::chrono::day{static_cast<unsigned>(day)}};
                if (!calendar.ok() || year < 1970 || year > 9999) throw std::invalid_argument("Invalid date");
                double initial_second = command.number("second", -1);
                if (!std::isfinite(initial_second) || initial_second < -1 || initial_second >= 86400 || std::floor(initial_second) != initial_second)
                    throw std::invalid_argument("Invalid replay time");
                replay_initial_second = static_cast<int>(initial_second);
                double load_id = command.number("request_id", 0);
                if (!std::isfinite(load_id) || load_id < 0 || load_id > 9007199254740991.0 || std::floor(load_id) != load_id)
                    throw std::invalid_argument("Invalid replay request identifier");
                replay_load_id = static_cast<uint64_t>(load_id);
                auto start = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::sys_days{calendar}.time_since_epoch()).count();
                if (start <= 0) throw std::invalid_argument("Invalid date");
                replay_owner = id; replay_ticks.clear(); replay_position = 0; replay_loading = true;
                replay_protocol = receiver.history_protocol(); replay_day_start = start; replay_next = start;
                replay_last = 0; replay_chunk_open = false; replay_chunk_count = 0; replay_source_count = 0;
                replay_started = replay_activity = replay_last_report = std::chrono::steady_clock::now();
                replay_symbol = aggregator.get_symbol();
                const auto [broker, source_server] = receiver.get_history_identity();
                replay_cache_key = {replay_symbol, broker, source_server, replay_day_start};
                replay.set_symbol(aggregator.get_symbol(), aggregator.get_tick_size());
                replay.set_timeframe(aggregator.get_timeframe());
                replay_bars.clear();
                replay_index_aggregator.set_symbol(aggregator.get_symbol(), aggregator.get_tick_size());
                replay_index_aggregator.set_timeframe(aggregator.get_timeframe());
                const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                if (replay_protocol == 2 && replay_day_start + 86400000 <= now_ms && replay_cache.load(replay_cache_key, replay_ticks)) {
                    for (size_t i = 0; i < replay_ticks.size(); ++i) replay_index_tick(replay_ticks[i], i);
                    replay_next = replay_day_start + 86400000;
                    replay_source_count = replay_ticks.size();
                    std::cout << "[Replay] cache hit symbol=" << replay_symbol << " date=" << date << std::endl;
                    replay_finish();
                    return;
                }
                std::cout << "[Replay] request symbol=" << replay_symbol << " date=" << date << " protocol=" << replay_protocol << std::endl;
                if (!receiver.send_command("HISTORY;" + date + (replay_protocol == 2 ? ";" + std::to_string(start) : "") + "\n")) { replay_loading = false; throw std::invalid_argument("Не вдалося запросити історію MT5"); }
                replay_progress();
            } else if (action == "cancel_replay") {
                if (id != replay_owner || !replay_loading) throw std::invalid_argument("Немає активного завантаження Replay");
                replay_fail("Завантаження історії скасовано");
            } else if (action == "replay_set_timeframe") {
                if (id != replay_owner || replay_loading) throw std::invalid_argument("Replay недоступний");
                double tf = command.number("timeframe", 60);
                if (tf < 1 || tf > 86400 || std::floor(tf) != tf) throw std::invalid_argument("Invalid timeframe");
                if (replay.get_timeframe() != static_cast<int>(tf)) {
                    replay.set_timeframe(static_cast<int>(tf));
                    replay_index_aggregator.set_symbol(replay.get_symbol(), replay.get_tick_size());
                    replay_index_aggregator.set_timeframe(static_cast<int>(tf));
                    replay_bars.clear();
                    for (size_t i = 0; i < replay_ticks.size(); ++i) replay_index_tick(replay_ticks[i], i);
                    replay_finalize_index(); replay_seek(replay_position);
                }
                replay_snapshot();
            } else if (action == "replay_seek") {
                if (id != replay_owner || replay_loading) throw std::invalid_argument("Replay недоступний");
                double second = command.number("second", 0);
                if (!std::isfinite(second) || second < 0 || second >= 86400 || std::floor(second) != second) throw std::invalid_argument("Invalid replay time");
                int64_t limit = replay_day_start + static_cast<int64_t>(second) * 1000;
                auto it = std::upper_bound(replay_ticks.begin(), replay_ticks.end(), limit,
                    [](int64_t time, const Tick& tick) { return time < tick.time_msc; });
                replay_seek(static_cast<size_t>(it - replay_ticks.begin())); replay_snapshot();
            } else if (action == "replay_candle_step") {
                if (id != replay_owner || replay_loading) throw std::invalid_argument("Replay недоступний");
                if (replay_position < replay_ticks.size()) {
                    auto it = std::upper_bound(replay_bars.begin(), replay_bars.end(), replay_position,
                        [](size_t value, const ReplayBar& bar) { return value < bar.end; });
                    if (it != replay_bars.end()) replay_seek(it->end);
                }
                replay_snapshot();
            } else if (action == "replay_step") {
                if (id != replay_owner || replay_loading) throw std::invalid_argument("Replay недоступний");
                double count = command.number("count", 1);
                double request_id = command.number("request_id", 0);
                if (!std::isfinite(count) || count < 1 || count > 8192 || std::floor(count) != count ||
                    !std::isfinite(request_id) || request_id < 0 || request_id > 9007199254740991.0 || std::floor(request_id) != request_id)
                    throw std::invalid_argument("Invalid replay step");
                auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8);
                size_t limit = std::min(replay_ticks.size() - replay_position, static_cast<size_t>(count));
                for (size_t i = 0; i < limit; ++i) {
                    replay.process_tick(replay_ticks[replay_position++]);
                    if ((i & 63) == 63 && std::chrono::steady_clock::now() >= deadline) break;
                }
                replay_snapshot(static_cast<uint64_t>(request_id));
            } else if (action == "get_snapshot") snapshot(id);
            else if (action == "get_mt5_terminals") terminals(id);
            else if (action == "set_timeframe") {
                double tf = command.number("timeframe", 60);
                if (tf < 1 || tf > 86400 || std::floor(tf) != tf) throw std::invalid_argument("Timeframe must be 1..86400 seconds");
                if (aggregator.get_timeframe() != static_cast<int>(tf)) aggregator.set_timeframe(static_cast<int>(tf));
                snapshot();
            } else if (action == "set_imbalance") {
                double ratio = command.number("ratio", 3), minimum = command.number("min_vol", 1);
                if (ratio <= 0 || ratio > 1000 || minimum < 0 || minimum > 1e12) throw std::invalid_argument("Invalid imbalance parameters");
                aggregator.set_imbalance_params(ratio, minimum); replay.set_imbalance_params(ratio, minimum); replay_index_aggregator.set_imbalance_params(ratio, minimum); snapshot();
            } else if (action == "set_symbol" || action == "connect_mt5" || action == "load_mt5_path") {
                std::string symbol = command.string("symbol", requested_symbol);
                validate_text(symbol, 128); if (symbol.empty()) throw std::invalid_argument("Empty symbol");
                std::string path = action == "set_symbol" ? receiver.get_active_path() : command.string("path");
                validate_text(path, 16000);
                requested_symbol = symbol; receiver.set_active_path(path);
                if (!broker_ready) { demo_symbol(symbol); snapshot(); }
                if (action != "set_symbol") pending_connections.push_back(id);
                bool ok;
                if (receiver.is_connected()) {
                    std::string cmd = !bridge && action != "set_symbol" && !path.empty() ? "PATH;" + path + "\n" : "";
                    ok = receiver.send_command(cmd + "SWITCH;" + symbol + "\n");
                } else if (bridge) {
                    load_result(id, false, symbol, "Очікування DeltaBridge на 127.0.0.1:9190. Прикріпіть радник до графіка MT5; Python feeder вимкнено.");
                    pending_connections.clear();
                    return;
                } else ok = receiver.trigger_feeder(path, symbol);
                if (!ok) {
                    pending_connections.clear();
                    load_result(id, false, symbol, "Не вдалося запустити Python або передати команду MT5. Перевірте engine/mt5_feeder.log.");
                }
            } else if (action == "install_ea") {
                std::string path = command.string("path"), destination;
                validate_text(path, 16000);
                bool ok = files.install_ea(path, destination);
                server.send_to(id, "{\"type\":\"install_ea_result\",\"success\":" + std::string(ok ? "true" : "false") + ",\"destination\":" + json_quote(destination) + "}");
            } else throw std::invalid_argument("Unknown command");
        } catch (const std::exception& e) {
            server.send_to(id, "{\"type\":\"error\",\"msg\":" + json_quote(e.what()) + "}");
        }
    });
    server.set_connection_callback([&](uint64_t id, bool connected) {
        std::lock_guard lock(state);
        if (connected) { snapshot(id); terminals(id); }
        else {
            std::erase(pending_connections, id);
            if (id == replay_owner && replay_loading) replay_fail("Клієнт Replay від’єднався");
        }
    });
    // Bind both ports before starting feeder/demo work. Failures reach the launcher.
    if (!server.start()) { std::cerr << "WebSocket port unavailable: " << ws_port << '\n'; return 1; }
    if (!receiver.start()) { std::cerr << "MT5 port unavailable: " << mt5_port << '\n'; server.stop(); return 1; }
    simulator.set_enabled(demo);
    simulator.start([&](const Tick& tick, uint64_t generation) {
        std::lock_guard lock(state);
        if (!broker_ready && demo && generation == demo_generation && tick.symbol == aggregator.get_symbol()) aggregator.process_tick(tick);
    });
    if (auto_feeder && !receiver.trigger_feeder("", requested_symbol)) std::cerr << "MT5 feeder unavailable; demo mode active.\n";
    int iteration = 0;
    while (!stopped) {
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
        std::lock_guard lock(state);
        if (replay_loading) {
            auto now = std::chrono::steady_clock::now();
            if (now - replay_activity > replay_timeout) replay_fail("MT5 не передає історичні дані понад допустимий час; перевірте журнал радника");
            else if (now - replay_last_report >= std::chrono::seconds(1)) replay_progress();
        }
        if (!loading) server.broadcast(aggregator.serialize_live_update_json());
        if (++iteration % 15 == 0) {
            auto ss = json_stream();
            ss << "{\"type\":\"stats\",\"mt5_connected\":" << (broker_ready && !loading && received_tick ? "true" : "false")
               << ",\"mt5_status\":" << json_quote(broker_ready && !loading && received_tick ? "Connected" : (receiver.is_connected() ? "Connecting" : "Disconnected"))
               << ",\"demo\":" << (demo && !broker_ready ? "true" : "false")
               << ",\"symbol\":" << json_quote(aggregator.get_symbol()) << ",\"tick_size\":" << aggregator.get_tick_size()
               << ",\"timeframe\":" << aggregator.get_timeframe() << ",\"ticks_per_sec\":" << (broker_ready ? receiver.get_ticks_per_sec() : 0)
               << ",\"cvd\":" << aggregator.get_cumulative_delta() << ",\"broker\":" << json_quote(broker_ready ? receiver.get_broker_info() : (demo ? "Simulator" : "Disconnected"))
               << ",\"ui_clients\":" << server.get_client_count() << '}';
            server.broadcast(ss.str());
            auto dom = broker_ready ? real_dom : (demo ? simulator.generate_simulated_dom(10) : std::vector<DOMEntry>{});
            auto ds = json_stream(); ds << "{\"type\":\"dom\",\"simulated\":" << (broker_ready ? "false" : "true") << ",\"levels\":[";
            for (size_t i = 0; i < dom.size(); ++i) { if (i) ds << ','; ds << '[' << dom[i].price << ',' << dom[i].volume << ',' << dom[i].type << ']'; }
            ds << "]}"; server.broadcast(ds.str());
            if (!loading && iteration % 60 == 0) server.broadcast(aggregator.serialize_profile_json());
        }
    }
    receiver.stop(); simulator.stop(); server.stop();
    return 0;
}
