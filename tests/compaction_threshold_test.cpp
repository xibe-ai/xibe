// SPDX-License-Identifier: Apache-2.0
//
// compaction_threshold_test.cpp - the auto-compaction trigger as the app sees it.
//
// StreamState::compaction_threshold(CompactAt) turns the model's context
// window into the token count at which background compaction fires. The
// laws of the math itself (reserve kept, never under the fixed part,
// monotone in step and window) are static_asserts in src/domain/compact_at.cpp;
// this covers the StreamState wiring, the Settings label and the idle trigger.

#include "agtest.hpp"

#include "agentty/domain/session.hpp"
#include "agentty/runtime/compact_label.hpp"

#include <cassert>
#include <string>

using agentty::CompactAt;
using agentty::StreamState;

namespace {

int threshold_for(int context_max, CompactAt at = CompactAt::Auto) {
    StreamState s;
    s.context_max = context_max;
    return s.compaction_threshold(at);
}

} // namespace

TEST_CASE("compaction threshold") {
    // auto: the 200k cap on big windows, 95% of the room below it.
    {
        assert(threshold_for(1000000) == 200000);
        assert(threshold_for(2000000) == 200000);
        assert(threshold_for(200000) == 171750);
        assert(threshold_for(128000) == 110190);
        std::puts("threshold: auto caps at 200k, fires at 95% of the room below it");
    }

    // A step fires exactly where it says, even past the cap.
    {
        assert(threshold_for(1000000, CompactAt::Pct50) == 497500);
        assert(threshold_for(1000000, CompactAt::Pct95) == 931750);
        std::puts("threshold: 1M fires at 497k (50%) or 931k (95%)");
    }

    // Small windows: steps share the room the conversation has.
    {
        // Window 32768: reserve 3276, fixed part 14746, room 14746. A share of
        // the whole window (50% = 16k) would sit about on the fixed part.
        assert(threshold_for(32768, CompactAt::Pct50) == 22119);
        assert(threshold_for(32768, CompactAt::Pct95) == 28754);
        assert(threshold_for(8192, CompactAt::Pct50) > 0);   // a flat 20k reserve gave 0
        std::puts("threshold: 32k fires at 22k (50%) to 28k (95%)");
    }

    // Off and an unknown window never fire.
    {
        assert(threshold_for(1000000, CompactAt::Off) == 0);
        assert(threshold_for(0) == 0);
        assert(threshold_for(-5) == 0);
        std::puts("threshold: off and unknown windows never trigger");
    }

    // ── the Settings label names where it fires on THIS window ───────────
    {
        using agentty::compact_at_status;
        using agentty::token_count_short;
        assert(token_count_short(128000) == "128k");
        assert(token_count_short(32768) == "32k");
        assert(token_count_short(1000000) == "1M");
        assert(token_count_short(1048576) == "1.05M");
        assert(token_count_short(1500000) == "1.5M");
        auto label = [](int window, CompactAt at) {
            StreamState s;
            s.context_max = window;
            return compact_at_status(s, at);
        };
        assert(label(1000000, CompactAt::Auto) == "auto \xc2\xb7 at 200k of this model's 1M window");
        assert(label(128000, CompactAt::Auto) == "auto \xc2\xb7 at 110k of this model's 128k window");
        assert(label(32768, CompactAt::Pct50) == "50% \xc2\xb7 at 22k of this model's 32k window");
        assert(label(1000000, CompactAt::Off)
               == "off \xc2\xb7 only /compact summarises; old turns are trimmed to fit");
        // Window not known yet: what the value means.
        assert(label(0, CompactAt::Auto)
               == "auto \xc2\xb7 at 200k, or near the window if it is smaller");
        assert(label(0, CompactAt::Pct80) == "80% \xc2\xb7 of the room the conversation has");
        std::puts("threshold: Auto-compact label follows the current window");
    }

    // ── idle cache-lapse pre-compaction ──────────────────────────────────
    // The safety net for the ONE case deep-ride would spike price: sitting
    // idle past the cache TTL with a huge prefix. It fires only when BOTH
    // the prefix is large and the idle gap is near the TTL, and never before
    // the first request of the session.
    {
        using namespace std::chrono;
        StreamState s;
        const auto t0 = steady_clock::time_point{} + hours{5};  // arbitrary base

        // No request sent yet → never fires, regardless of size/idle.
        assert(!s.should_compact_on_idle(t0 + hours{2}, 500000));

        s.last_wire_at = t0;

        // Large prefix + long idle (48+ min) → FIRES.
        assert(s.should_compact_on_idle(t0 + StreamState::kIdleCompactAfter,
                                        300000));
        assert(s.should_compact_on_idle(t0 + minutes{55}, 300000));

        // Large prefix but still ACTIVELY working (short idle) → does NOT
        // fire — no early compaction during a live session.
        assert(!s.should_compact_on_idle(t0 + minutes{5}, 900000));
        assert(!s.should_compact_on_idle(t0 + minutes{30}, 900000));

        // Long idle but SMALL prefix → not worth a summary round.
        assert(!s.should_compact_on_idle(t0 + hours{2},
                                         StreamState::kIdleCompactMinTokens - 1));

        // Exactly at the min-tokens boundary + past the idle gap → fires.
        assert(s.should_compact_on_idle(t0 + hours{2},
                                        StreamState::kIdleCompactMinTokens));
        std::puts("idle-compaction: fires only on large prefix + near-TTL idle");
    }
}
