#pragma once
// compact_label.hpp — what Settings → Compact at says, for the model in use.
//
// compaction_threshold() mixes a fixed cap (cost and recall grow with absolute
// size) with the window (95%, or the window minus the output reserve), so the
// same setting fires at 200k on a 1M model and 180k on a 200k one. The label
// names the point it actually fires at on the current window, and why, instead
// of a static rule the reader has to work out. Window unknown → the static
// StreamState::compact_at_label.

#include <cstdio>
#include <string>

#include "agentty/domain/session.hpp"

namespace agentty {

// 128000 → "128k", 1000000 → "1M", 1048576 → "1.05M".
[[nodiscard]] inline std::string token_count_short(long n) {
    char buf[32];
    if (n >= 1000000) {
        const long hundredths = (n + 5000) / 10000;   // 1.05M precision
        if (hundredths % 100 == 0)     std::snprintf(buf, sizeof buf, "%ldM", hundredths / 100);
        else if (hundredths % 10 == 0) std::snprintf(buf, sizeof buf, "%ld.%ldM", hundredths / 100, (hundredths / 10) % 10);
        else                           std::snprintf(buf, sizeof buf, "%ld.%02ldM", hundredths / 100, hundredths % 100);
    } else {
        std::snprintf(buf, sizeof buf, "%ldk", (n + 500) / 1000);
    }
    return buf;
}

[[nodiscard]] inline std::string compact_at_status(const StreamState& s, int compact_at) {
    const int thr = s.compaction_threshold(compact_at);
    if (s.context_max <= 0 || thr <= 0) return StreamState::compact_at_label(compact_at);
    const std::string at  = token_count_short(thr);
    const std::string win = token_count_short(s.context_max);
    const char* dot = " \xc2\xb7 ";
    if (compact_at < 0)
        return "near the window" + std::string{dot} + "at " + at + " of " + win
             + ", every request re-reads it all";
    const int cap = compact_at == 0 ? StreamState::kAutoCompactCap : compact_at;
    const std::string head = compact_at == 0 ? "auto" + std::string{dot} : std::string{};
    if (thr >= cap)
        return head + "at " + at + " (this model's window is " + win + ")";
    // Auto has no number of its own to name; a set value says what was asked.
    return head + "at " + at + ", near this model's " + win + " window"
         + (compact_at == 0 ? std::string{} : " (set to " + token_count_short(cap) + ")");
}

}  // namespace agentty
