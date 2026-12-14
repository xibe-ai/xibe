#pragma once
// agentty::CompactAt - where background auto-compaction fires (Settings ->
// Auto-compact): off, auto, or a share of the room the conversation has.
//
// Every request re-reads the whole live context, and providers bill a cached
// token on every request (0.025x-0.1x input), so cost per request grows with
// the context; recall falls with it too. On 22k real requests a warm-cache
// request cost about 8k + 0.06 x prompt tokens (input-token equivalents), and
// compacting at 200k cost ~15% more per request than the optimum (100-150k),
// 400k ~45%, 950k ~150%. auto caps the live context at kAutoCap; the
// percentage steps fire exactly where they say, for whoever wants more depth.
//
// A step is a share of the conversation room, not of the window: the system
// prompt and tools take about kFixedPart of every request and do not shrink
// when the thread is compacted. On a 32k window a share of the whole window
// could fall under them, and every turn would compact again.
//
// See docs/design/prompt-cache.md. The laws are checked in
// src/domain/compact_at.cpp.

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string_view>

namespace agentty {

enum class CompactAt : std::uint8_t { Off, Auto, Pct50, Pct65, Pct80, Pct95 };

// Every value, in the order Settings cycles through them.
inline constexpr std::array kCompactAts{
    CompactAt::Auto, CompactAt::Pct50, CompactAt::Pct65,
    CompactAt::Pct80, CompactAt::Pct95, CompactAt::Off,
};

namespace equiv {
// The settings.json spelling, also the row's name for the value.
[[nodiscard]] constexpr std::string_view compact_at_to_string(CompactAt c) noexcept {
    switch (c) {
        case CompactAt::Off:   return "off";
        case CompactAt::Auto:  return "auto";
        case CompactAt::Pct50: return "50%";
        case CompactAt::Pct65: return "65%";
        case CompactAt::Pct80: return "80%";
        case CompactAt::Pct95: return "95%";
    }
    std::terminate();
}
// Partial: settings.json is hand-editable.
[[nodiscard]] constexpr std::optional<CompactAt> string_to_compact_at(std::string_view s) noexcept {
    for (CompactAt c : kCompactAts)
        if (compact_at_to_string(c) == s) return c;
    return std::nullopt;
}
} // namespace equiv

[[nodiscard]] constexpr CompactAt next_compact_at(CompactAt c) noexcept {
    for (std::size_t i = 0; i < kCompactAts.size(); ++i)
        if (kCompactAts[i] == c) return kCompactAts[(i + 1) % kCompactAts.size()];
    std::terminate();
}

namespace compaction {

// auto's cap on the live context, in tokens.
inline constexpr std::int64_t kAutoCap = 200000;
// Kept free for the reply: this, or a tenth of the window when smaller.
inline constexpr std::int64_t kMaxOutputReserve = 20000;
// System prompt and tool schemas; the full prefill profile is about 19k.
inline constexpr std::int64_t kFixedPart = 15000;

[[nodiscard]] constexpr std::int64_t output_reserve(std::int64_t window) noexcept {
    return window / 10 < kMaxOutputReserve ? window / 10 : kMaxOutputReserve;
}

// The share of the conversation room filled before compacting; auto fills
// 95% under its cap. Off has none.
[[nodiscard]] constexpr int fill_pct(CompactAt c) noexcept {
    switch (c) {
        case CompactAt::Off:   return 0;
        case CompactAt::Auto:  return 95;
        case CompactAt::Pct50: return 50;
        case CompactAt::Pct65: return 65;
        case CompactAt::Pct80: return 80;
        case CompactAt::Pct95: return 95;
    }
    std::terminate();
}

// The prompt size, in tokens, past which auto-compaction fires on `window`.
// 0 = never: off, or the window is not known.
[[nodiscard]] constexpr int threshold(int window, CompactAt c) noexcept {
    if (window <= 0 || c == CompactAt::Off) return 0;
    const std::int64_t usable = window - output_reserve(window);
    const std::int64_t fixed  = usable / 2 < kFixedPart ? usable / 2 : kFixedPart;
    const std::int64_t at     = fixed + (usable - fixed) * fill_pct(c) / 100;
    return static_cast<int>(c == CompactAt::Auto && at > kAutoCap ? kAutoCap : at);
}

} // namespace compaction
} // namespace agentty
