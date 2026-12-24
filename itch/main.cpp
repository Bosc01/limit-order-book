// itch_replay: one day of NASDAQ TotalView-ITCH 5.0 through the engine.
//   itch_replay DATA --symbols FILE --out DIR [--md5 HEX]
//               [--md5-check TEXT] [--commit HASH] [--log CSV]
// DATA may be gzipped. Writes DIR/SYMBOL.json for each symbol. --log writes
// every disagreement to a CSV; it holds market data, so keep it out of the
// repository. Exit status is nonzero if the file is damaged, or if the
// engine and the reference book ever differed.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "itch/replay.hpp"

namespace {

using ull = unsigned long long;

void counts_json(std::FILE* f, const std::array<std::uint64_t, 256>& n) {
    const char* sep = "{";
    for (int t = 0; t < 256; ++t)
        if (itch::message_length(char(t)) != 0 && n[std::size_t(t)] != 0) {
            std::fprintf(f, "%s\"%c\": %llu", sep, t, ull(n[std::size_t(t)]));
            sep = ", ";
        }
    std::fprintf(f, "%s}", *sep == '{' ? "{" : "");
}

void tally_json(std::FILE* f, const char* name, const itch::Tally& t, const char* end) {
    std::fprintf(f, "    \"%s\": {\"checked\": %llu, \"agreed\": %llu, "
                    "\"with_price_checked\": %llu, \"with_price_agreed\": %llu, "
                    "\"non_printable_checked\": %llu, \"non_printable_agreed\": %llu, "
                    "\"at_displayed_price\": %llu, \"lowest_reference_first\": %llu, "
                    "\"alone_at_best_price\": %llu, "
                    "\"disagreed\": {",
                 name, ull(t.checked), ull(t.agreed), ull(t.with_price),
                 ull(t.with_price_agreed), ull(t.non_printable), ull(t.non_printable_agreed),
                 ull(t.at_display), ull(t.lowest_ref_first), ull(t.alone));
    for (int r = 0; r < itch::kReasons; ++r)
        std::fprintf(f, "%s\"%s\": %llu", r ? ", " : "", itch::kReasonName[r],
                     ull(t.reasons[std::size_t(r)]));
    std::fprintf(f, "}}%s\n", end);
}

void example_json(std::FILE* f, const itch::Disagreement& d, const char* end) {
    std::fprintf(f, "    {\"reason\": \"%s\", \"phase\": \"%s\", \"type\": \"%c\", "
                    "\"timestamp_ns\": %llu, \"match\": %llu, \"order\": %llu, \"side\": \"%s\", "
                    "\"added_ns\": %llu, \"price\": %.4f, \"execution_price\": %.4f, \"shares\": %llu, "
                    "\"engine_first\": %llu, \"engine_first_added_ns\": %llu, "
                    "\"visible_orders_ahead\": %llu, \"visible_shares_ahead\": %llu}%s\n",
                 itch::kReasonName[d.reason], itch::kPhaseName[d.phase], d.type, ull(d.ts),
                 ull(d.match), ull(d.ref), d.order.side == lob::Side::Bid ? "buy" : "sell",
                 ull(d.order.ts), d.order.price / 1e4, d.exec_price / 1e4, ull(d.shares), ull(d.front_ref),
                 ull(d.front.ts), ull(d.orders_ahead), ull(d.shares_ahead), end);
}

bool write_json(const std::string& path, const std::string& data, const std::string& md5,
                const std::string& md5_check, const std::string& commit, const itch::FileRun& run, const itch::SymbolRun& s,
                const itch::Results& r) {
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (f == nullptr) { std::perror(path.c_str()); return false; }
    // The command line supplies these; quotes and backslashes in them
    // are refused in main().
    std::fprintf(f, "{\n  \"symbol\": \"%s\",\n  \"data_file\": \"%s\",\n  \"data_md5\": \"%s\",\n"
                    "  \"data_md5_check\": \"%s\",\n"
                    "  \"commit\": \"%s\",\n",
                 s.symbol.c_str(), data.c_str(), md5.c_str(), md5_check.c_str(),
                 commit.c_str());
    std::fprintf(f, "  \"file_messages\": {\"total\": %llu, \"unknown_types\": %llu, \"by_type\": ",
                 ull(run.total), ull(run.unknown_types));
    counts_json(f, run.messages);
    std::fprintf(f, "},\n  \"symbol_messages\": ");
    counts_json(f, r.messages);
    std::fprintf(f, ",\n  \"executions\": {\n");
    tally_json(f, "continuous", r.continuous(), ",");
    for (int p = 0; p < itch::kPhases; ++p)
        tally_json(f, itch::kPhaseName[p], r.phases[std::size_t(p)],
                   p + 1 < itch::kPhases ? "," : "");
    std::fprintf(f, "  },\n  \"crosses\": [");
    for (std::size_t i = 0; i < r.crosses.size(); ++i)
        std::fprintf(f, "%s{\"type\": \"%c\", \"timestamp_ns\": %llu, \"shares\": %llu, "
                        "\"price\": %.4f}", i ? ", " : "", r.crosses[i].type,
                     ull(r.crosses[i].ts), ull(r.crosses[i].shares), r.crosses[i].price / 1e4);
    std::fprintf(f, "],\n  \"agreed_with_better_order_parked\": %llu,\n",
                 ull(r.agreed_past_parked));
    std::fprintf(f, "  \"orders\": {\"added\": %llu, \"outside_band\": %llu, \"off_tick\": %llu, "
                    "\"crossed_on_arrival\": %llu, \"crossed_later_entered\": %llu},\n",
                 ull(r.adds), ull(r.adds_outside_band), ull(r.adds_off_tick),
                 ull(r.adds_crossed), ull(r.crossed_released));
    std::fprintf(f, "  \"band\": {\"low\": %.2f, \"high_exclusive\": %.2f, "
                    "\"highest_print\": %.4f},\n",
                 s.replayer->band_lo() / 100.0, s.replayer->band_hi() / 100.0,
                 s.highest_print / 1e4);
    std::fprintf(f, "  \"feed_problems\": {\"unknown_references\": %llu, \"bad_adds\": %llu, "
                    "\"bad_share_counts\": %llu},\n",
                 ull(r.unknown_refs), ull(r.bad_adds), ull(r.bad_share_counts));
    std::fprintf(f, "  \"book_comparisons\": {\"best_and_level\": %llu, "
                    "\"best_and_level_mismatches\": %llu, \"while_an_order_was_held\": %llu, "
                    "\"first_in_queue\": %llu, \"first_in_queue_mismatches\": %llu, "
                    "\"full_book\": %llu, \"full_book_mismatches\": %llu, "
                    "\"engine_add_errors\": %llu},\n",
                 ull(r.top_checks), ull(r.top_mismatches), ull(r.top_checks_while_crossed),
                 ull(r.front_checks), ull(r.front_mismatches), ull(r.full_checks),
                 ull(r.full_mismatches), ull(r.engine_add_errors));
    std::vector<itch::Disagreement> ex;
    for (const auto& v : r.examples) ex.insert(ex.end(), v.begin(), v.end());
    std::fprintf(f, "  \"examples\": [\n");
    for (std::size_t i = 0; i < ex.size(); ++i)
        example_json(f, ex[i], i + 1 < ex.size() ? "," : "");
    std::fprintf(f, "  ]\n}\n");
    return std::fclose(f) == 0;
}

int usage() {
    std::fprintf(stderr, "usage: itch_replay DATA --symbols FILE --out DIR [--md5 HEX] "
                         "[--md5-check TEXT] [--commit HASH] [--log CSV]\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    std::string data, symbols_path, out, md5 = "not recorded", md5_check = "not checked",
                commit = "not recorded", log_path;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("--", 0) != 0) {
            if (!data.empty()) return usage();
            data = a;
            continue;
        }
        if (i + 1 == argc) return usage();
        const std::string v = argv[++i];
        if (a == "--symbols")     symbols_path = v;
        else if (a == "--out")    out = v;
        else if (a == "--md5")    md5 = v;
        else if (a == "--md5-check") md5_check = v;
        else if (a == "--commit") commit = v;
        else if (a == "--log")    log_path = v;
        else return usage();
    }
    if (data.empty() || symbols_path.empty() || out.empty()) return usage();
    const std::string data_name = data.substr(data.find_last_of('/') + 1);
    if ((data_name + md5 + md5_check + commit).find_first_of("\"\\") != std::string::npos) return usage();

    std::vector<std::string> symbols;
    std::ifstream            sf(symbols_path);
    for (std::string s; sf >> s;) symbols.push_back(s);
    if (symbols.empty()) {
        std::fprintf(stderr, "%s: no symbols\n", symbols_path.c_str());
        return 2;
    }
    std::FILE* log = nullptr;
    if (!log_path.empty()) {
        log = std::fopen(log_path.c_str(), "w");
        if (log == nullptr) { std::perror(log_path.c_str()); return 2; }
        std::fputs(itch::kLogHeader, log);
    }

    const itch::FileRun run = itch::replay_file(data, symbols, log);
    if (log != nullptr) std::fclose(log);
    if (!run.error.empty()) {
        std::fprintf(stderr, "error: %s\n", run.error.c_str());
        return 1;
    }
    int status = 0;
    for (const itch::SymbolRun& s : run.symbols) {
        const itch::Results& r = s.replayer->finish();
        if (!write_json(out + "/" + s.symbol + ".json", data_name, md5, md5_check, commit, run, s, r))
            return 1;
        const itch::Tally c = r.continuous();
        std::printf("%-6s continuous executions %llu, agreed %llu, faults %llu\n",
                    s.symbol.c_str(), ull(c.checked), ull(c.agreed), ull(r.faults()));
        if (r.faults() != 0) status = 1;
    }
    return status;
}
