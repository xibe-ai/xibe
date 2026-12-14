// SPDX-License-Identifier: Apache-2.0
//
// compaction_threshold_test.cpp — the auto-compaction trigger math.
//
// StreamState::compaction_threshold(compact_at) turns the model's context
// window into the token count at which background compaction fires.
// Every request re-reads the live context, so by default it is capped at
// kAutoCompactCap (200k); below that, 95% of the window, keeping an output
// reserve (min(20k, a tenth of the window)) so the reply always has room.
//
// Invariants locked here:
//   • auto: min(95% of window, window - reserve, 200k);
//   • a 128k window fires at 115k, a 200k window at 180k, a 1M window at 200k;
//   • "near the window" (-1) keeps the old 95% rule (1M → 950k);
//   • a set value N fires at N, never past the window rule;
//   • the output reserve is never violated, and small windows still fire;
//   • bigger window ⇒ never an earlier absolute trigger;
//   • 0 means "window unknown, never fire".

#include "agtest.hpp"

#include "agentty/domain/session.hpp"
#include "agentty/runtime/compact_label.hpp"

#include <cassert>
#include <string>

using agentty::StreamState;

namespace {

int threshold_for(int context_max, int compact_at = 0) {
    StreamState s;
    s.context_max = context_max;
    return s.compaction_threshold(compact_at);
}

} // namespace

TEST_CASE("compaction threshold") {
    // ── 200k window: 95% = 190k, reserve = 180k → 190k < 180k? no ─────────
    // 95% of 200k = 190000; window - floor = 180000; min = 180000.
    // (On this size the headroom floor binds, giving 180k.)
    {
        assert(threshold_for(200000) == 180000);
        std::puts("threshold: 200k window fires at 180k (headroom-floor bound)");
    }

    // ── 400k window: auto caps it at 200k; a set 400k gets the 95% rule ──
    {
        assert(threshold_for(400000) == StreamState::kAutoCompactCap);
        // 95% of 400k = 380000; window - 20k = 380000; min = 380000.
        assert(threshold_for(400000, 400000) == 380000);
        std::puts("threshold: 400k window fires at 200k (auto) or 380k (set to 400k)");
    }

    // ── 1M window: auto caps the live context at 200k ───────────────────────
    {
        assert(threshold_for(1000000) == StreamState::kAutoCompactCap);
        assert(threshold_for(2000000) == StreamState::kAutoCompactCap);
        // "near the window" keeps the old deep rule.
        assert(threshold_for(1000000, StreamState::kCompactNearWindow) == 950000);
        assert(threshold_for(2000000, StreamState::kCompactNearWindow) == 1900000);
        // A set value fires there, but never past the window rule.
        assert(threshold_for(1000000, 300000) == 300000);
        assert(threshold_for(200000, 600000) == 180000);
        std::puts("threshold: 1M auto caps at 200k; near-window and set values honoured");
    }

    // ── the setting cycles through every value and back to auto ──────────
    {
        int v = 0, steps = 0;
        do { v = StreamState::next_compact_at(v); ++steps; } while (v != 0 && steps < 10);
        assert(v == 0 && steps == 5);
        assert(StreamState::next_compact_at(123456) == 0);   // hand-set → auto
        std::puts("threshold: Compact at cycles auto → 300k → 400k → 600k → near → auto");
    }

    // ── the output reserve is always respected ───────────────────────────
    {
        for (int w : {8192, 16384, 32768, 50000, 100000, 200000, 500000, 1000000, 2000000}) {
            assert(threshold_for(w) <= w - StreamState::output_reserve(w));
        }
        // Up to 200k the reserve is a tenth of the window, so it binds before 95%.
        assert(threshold_for(100000) == 90000);
        std::puts("threshold: output reserve always respected");
    }

    // ── small windows still compact, near their end ──────────────────────
    {
        // A flat 20k reserve gave 0 (never) on 8k-20k and 12k on 32k.
        assert(threshold_for(8192) == 7373);
        assert(threshold_for(20000) == 18000);
        assert(threshold_for(32768) == 29492);
        assert(threshold_for(65536) == 58983);
        std::puts("threshold: 8k-64k windows fire at 90% of the window");
    }

    // ── monotonic: a bigger window never fires SOONER (absolute tokens) ──
    {
        int prev = -1;
        for (int w : {8192, 16384, 32768, 100000, 200000, 400000, 1000000, 2000000}) {
            const int t = threshold_for(w);
            assert(t >= prev);
            prev = t;
        }
        std::puts("threshold: monotonic non-decreasing in window size");
    }

    // ── unknown window never fires ───────────────────────────────────────
    {
        assert(threshold_for(0) == 0);
        assert(threshold_for(-5) == 0);
        std::puts("threshold: unknown/zero window never triggers");
    }

    // ── the Settings label names where it fires on THIS window ───────────
    {
        using agentty::compact_at_status;
        using agentty::token_count_short;
        assert(token_count_short(128000) == "128k");
        assert(token_count_short(1000000) == "1M");
        assert(token_count_short(1048576) == "1.05M");
        assert(token_count_short(1500000) == "1.5M");
        auto label = [](int window, int compact_at) {
            StreamState s;
            s.context_max = window;
            return compact_at_status(s, compact_at);
        };
        assert(label(1000000, 0) == "auto \xc2\xb7 at 200k (this model's window is 1M)");
        assert(label(128000, 0) == "auto \xc2\xb7 at 115k, near this model's 128k window");
        assert(label(1000000, 300000) == "at 300k (this model's window is 1M)");
        assert(label(200000, 600000)
               == "at 180k, near this model's 200k window (set to 600k)");
        assert(label(1000000, StreamState::kCompactNearWindow)
               == "near the window \xc2\xb7 at 950k of 1M, every request re-reads it all");
        // Window not known yet: the static rule.
        assert(label(0, 0) == StreamState::compact_at_label(0));
        std::puts("threshold: Compact at label follows the current window");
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
