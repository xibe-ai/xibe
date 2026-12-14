// agentty::CompactAt - compile-time checks of the auto-compaction trigger.
// Everything in the header is constexpr; this translation unit exists so the
// checks are paid once.

#include "agentty/domain/compact_at.hpp"

#include <array>
#include <climits>
#include <cstddef>

namespace agentty {
namespace {

using compaction::threshold;

// proof: exhaustive - every CompactAt (enumerators per the enum class rule),
// and every string the forward map produces.
constexpr bool compact_at_equiv() {
    for (CompactAt c : kCompactAts)
        if (equiv::string_to_compact_at(equiv::compact_at_to_string(c)) != c) return false;
    return !equiv::string_to_compact_at("") && !equiv::string_to_compact_at("Auto")
        && !equiv::string_to_compact_at("100%") && !equiv::string_to_compact_at("50");
}
static_assert(compact_at_equiv());

// proof: exhaustive - the cycle lists each value once and visits all of them.
static_assert(kCompactAts.size() == static_cast<std::size_t>(CompactAt::Pct95) + 1);
constexpr bool cycle_visits_all() {
    CompactAt c = kCompactAts.front();
    std::array<bool, kCompactAts.size()> seen{};
    for (std::size_t i = 0; i < kCompactAts.size(); ++i) {
        seen[static_cast<std::size_t>(c)] = true;
        c = next_compact_at(c);
    }
    for (bool s : seen) if (!s) return false;
    return c == kCompactAts.front();
}
static_assert(cycle_visits_all());

// evidence: witnesses - windows from the degenerate to the largest int,
// including the common local (8k-64k) and frontier (128k-2M) sizes.
constexpr std::array kWindows{INT_MIN, -1, 0, 1, 1000, 8192, 16384, 32768, 65536,
                              128000, 200000, 262144, 1000000, 2000000, INT_MAX};

// Unknown window or off: never fires.
constexpr bool never_fires() {
    for (int w : kWindows) {
        if (threshold(w, CompactAt::Off) != 0) return false;
        if (w <= 0)
            for (CompactAt c : kCompactAts)
                if (threshold(w, c) != 0) return false;
    }
    return true;
}
static_assert(never_fires());

// Every step leaves the output reserve free, never fires below the fixed part
// (compacting could not get under it), and a bigger step never fires sooner.
constexpr bool within_room() {
    for (int w : kWindows) {
        if (w < 1000) continue;
        const long long usable = w - compaction::output_reserve(w);
        const long long fixed  = usable / 2 < compaction::kFixedPart ? usable / 2 : compaction::kFixedPart;
        int prev = 0;
        for (CompactAt c : {CompactAt::Pct50, CompactAt::Pct65, CompactAt::Pct80, CompactAt::Pct95}) {
            const int t = threshold(w, c);
            if (t <= fixed || t > usable || t <= prev) return false;
            prev = t;
        }
        const int a = threshold(w, CompactAt::Auto);
        if (a <= fixed || a > threshold(w, CompactAt::Pct95) || a > compaction::kAutoCap) return false;
    }
    return true;
}
static_assert(within_room());

// A bigger window never fires sooner, for every value.
constexpr bool monotone_in_window() {
    for (CompactAt c : kCompactAts)
        for (std::size_t i = 1; i < kWindows.size(); ++i)
            if (threshold(kWindows[i], c) < threshold(kWindows[i - 1], c)) return false;
    return true;
}
static_assert(monotone_in_window());

// evidence: witnesses - the points the docs and the Settings row quote.
static_assert(threshold(1000000, CompactAt::Auto)  == 200000);
static_assert(threshold(1000000, CompactAt::Pct50) == 497500);
static_assert(threshold(1000000, CompactAt::Pct95) == 931750);
static_assert(threshold(200000,  CompactAt::Auto)  == 171750);
static_assert(threshold(32768,   CompactAt::Pct50) == 22119);
static_assert(threshold(32768,   CompactAt::Pct95) == 28754);

} // namespace
} // namespace agentty
