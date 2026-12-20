#include "xibe/provider/anthropic/effort_plan.hpp"

#include <optional>

namespace xibe::provider::anthropic {

namespace {

// The newest prompt that opened a turn: this request answers it, so its
// effort is the one being sent now, whatever its stamp says. A steer (#166)
// is part of the turn it went into and carries no effort of its own.
std::size_t newest_typed(const std::vector<Message>& msgs) {
    for (std::size_t i = msgs.size(); i-- > 0;)
        if (msgs[i].opens_turn()) return i;
    return msgs.size();
}

// The effort turn `i` ran at: the stamp, or `current` for the newest one.
// Unstamped older turns (saved before stamping) have none and set nothing.
std::optional<std::string_view> effort_of(const std::vector<Message>& msgs, std::size_t i,
                                          std::size_t newest, std::string_view current) {
    if (i == newest) return current;
    if (msgs[i].turn_effort) return std::string_view{*msgs[i].turn_effort};
    return std::nullopt;
}

} // namespace

EffortPlan plan_effort(const std::vector<Message>& msgs, std::string_view current,
                       const std::function<std::string(std::string_view)>& level) {
    EffortPlan p;
    p.before.resize(msgs.size());
    const std::size_t newest = newest_typed(msgs);

    // The top level is the first turn's, so it never moves as the thread
    // grows: the first request set it, and every later one repeats it.
    bool have_top = false;
    for (std::size_t i = 0; i < msgs.size() && !have_top; ++i)
        if (msgs[i].opens_turn())
            if (const auto e = effort_of(msgs, i, newest, current)) {
                p.top = level(*e);
                have_top = true;
            }
    if (!have_top) p.top = level(current);

    std::string running = p.top;
    for (std::size_t i = 0; i < msgs.size(); ++i) {
        if (!msgs[i].opens_turn()) continue;
        const auto e = effort_of(msgs, i, newest, current);
        if (!e) continue;
        std::string v = level(*e);
        if (v == running) continue;
        p.before[i] = v;
        running = std::move(v);
        ++p.changes;
    }
    return p;
}

bool any_effort(const std::vector<Message>& msgs, std::string_view current) {
    if (!current.empty()) return true;
    for (const auto& m : msgs)
        if (m.opens_turn() && m.turn_effort && !m.turn_effort->empty()) return true;
    return false;
}

} // namespace xibe::provider::anthropic
