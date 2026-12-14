#pragma once
// compact_label.hpp - what Settings -> Auto-compact says, for the model in use.
//
// The same value fires at different sizes on different windows (auto caps at
// 200k on a 1M model; a step is a share of the conversation room), so the
// label names the prompt size it fires at on the current window. Window
// unknown -> what the value means.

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
        // Truncated: a 32768 window is "32k", the name local windows go by.
        std::snprintf(buf, sizeof buf, "%ldk", n / 1000);
    }
    return buf;
}

[[nodiscard]] inline std::string compact_at_status(const StreamState& s, CompactAt at) {
    const std::string dot = " \xc2\xb7 ";
    const std::string name{equiv::compact_at_to_string(at)};
    if (at == CompactAt::Off)
        return name + dot + "only /compact summarises; old turns are trimmed to fit";
    const int thr = s.compaction_threshold(at);
    if (thr <= 0)
        return at == CompactAt::Auto
            ? name + dot + "at " + token_count_short(compaction::kAutoCap) + ", or near the window if it is smaller"
            : name + dot + "of the room the conversation has";
    return name + dot + "at " + token_count_short(thr) + " of this model's "
         + token_count_short(s.context_max) + " window";
}

}  // namespace agentty
