// goal.cpp — the `/goal` loop in the reducer. The pure parts (prompts,
// verdict parsing, round budget, stall counting) are domain/goal.cpp; this
// file decides WHEN to review and what to do with the answer.
//
// When a turn ends idle with a goal active, the round since the last goal
// message goes to the utility model for a verdict (cmd::review_goal). A
// "continue" sends the next goal turn the way a queued message is sent; a
// verdict about a conversation that has moved on (the user typed, a new
// turn started, the thread changed) is dropped, since the end of that newer
// turn asks again.

#include "xibe/runtime/app/update/internal.hpp"

#include <chrono>
#include <utility>

#include "xibe/domain/goal.hpp"
#include "xibe/runtime/app/cmd_factory.hpp"
#include "xibe/runtime/panel/agents.hpp"
#include "xibe/util/logx.hpp"

namespace xibe::app::detail {

namespace {

using std::chrono::seconds;

// Send `text` as the next user turn without touching what the user is
// typing: the draft is set aside, the turn goes through submit_message
// (queued if a turn is running), and the draft comes back. `went` says
// whether it was sent or queued; submit refuses with a status line (no
// model picked, a thread loading) and then the goal must not stay armed.
[[nodiscard]] Cmd send_goal_turn(Model& m, std::string text, bool& went) {
    auto& c = m.ui.composer;
    const auto sent_before   = m.d.current.messages.size();
    const auto queued_before = c.queued.size();
    Cmd sent = submit_aside(m, {std::move(text), {}});
    went = m.d.current.messages.size() != sent_before || c.queued.size() != queued_before;
    return sent;
}

[[nodiscard]] Cmd toast(Model& m, std::string text, seconds ttl = seconds{6}) {
    return set_status_toast(m, std::move(text), ttl);
}

constexpr std::string_view kUsage = "/goal <objective> | pause | resume | clear";

}  // namespace

void pause_goal(Model& m, std::string why) {
    auto& g = m.d.current.goal;
    if (!g || !g->active()) return;
    g->status = goal::Status::Paused;
    g->reason = std::move(why);
    m.s.goal_judging = {};
}

Cmd goal_command(Model& m, std::string_view args) {
    using K = goal::Command::Kind;
    const goal::Command c = goal::parse_command(args);
    auto& g = m.d.current.goal;
    switch (c.kind) {
        case K::Show:
            if (!g) return toast(m, "no goal set \xc2\xb7 " + std::string{kUsage});
            return toast(m, goal::describe(*g), seconds{8});
        case K::Pause:
            if (!g || !g->active()) return toast(m, "no active goal to pause");
            pause_goal(m, "paused by you");
            return Cmd::batch(save_current(m), toast(m, "goal paused \xc2\xb7 /goal resume to carry on"));
        case K::Resume: {
            if (!g || g->status != goal::Status::Paused)
                return toast(m, g ? "the goal isn't paused" : "no goal to resume");
            g->status = goal::Status::Active;
            g->rounds = 1;   // the resume turn is the first round of a new budget
            g->stalls = 0;
            g->reason.clear();
            bool went = false;
            Cmd sent = send_goal_turn(m, goal::continuation_text(g->objective,
                                                                "The user resumed the goal."), went);
            if (!went) {
                g->status = goal::Status::Paused;
                return sent;   // submit's own status line says why
            }
            return Cmd::batch(std::move(sent), toast(m, "goal resumed"));
        }
        case K::Clear:
            if (!g) return toast(m, "no goal set");
            g.reset();
            m.s.goal_judging = {};
            return Cmd::batch(save_current(m), toast(m, "goal cleared"));
        case K::Set: {
            if (c.objective.size() > goal::kMaxObjective)
                return toast(m, "a goal is limited to " + std::to_string(goal::kMaxObjective)
                                    + " characters (this one has "
                                    + std::to_string(c.objective.size()) + ")");
            auto previous = std::exchange(g, goal::Goal{.objective = c.objective});
            m.s.goal_judging = {};
            bool went = false;
            Cmd sent = send_goal_turn(m, goal::kickoff_text(c.objective), went);
            if (!went) {
                g = std::move(previous);
                return sent;
            }
            return Cmd::batch(std::move(sent),
                              toast(m, "goal set \xc2\xb7 xibe keeps going until it's met "
                                       "\xc2\xb7 /goal pause or Esc to stop"));
        }
    }
    return Cmd::none();
}

Cmd maybe_review_goal(Model& m) {
    auto& g = m.d.current.goal;
    if (!g || !g->active()) return Cmd::none();
    if (!m.s.is_idle() || m.s.compacting || !m.ui.composer.queued.empty()
        || m.ui.composer.looping() || m.s.goal_judging == m.d.current.id)
        return Cmd::none();
    // A background subagent's report wakes the agent with a turn of its
    // own; review at the end of that one, with the report in hand.
    if (ui::panel::agents::running(m.d.agents, /*background_only=*/true) > 0)
        return Cmd::none();
    const goal::Round round = goal::current_round(m.d.current.messages);
    // The goal message is gone (rewound past it): nothing to review against.
    if (!round.found) return Cmd::none();
    if (g->rounds >= goal::kMaxRounds) {
        pause_goal(m, "reached the limit of " + std::to_string(goal::kMaxRounds) + " rounds");
        return Cmd::batch(save_current(m), toast(m, "goal paused: " + g->reason, seconds{10}));
    }
    m.s.goal_judging = m.d.current.id;
    return Cmd::batch(
        cmd::review_goal(m, goal::judge_system_prompt(),
                         goal::judge_prompt(g->objective, round),
                         m.d.current.messages.size(), /*attempt=*/1),
        toast(m, "checking the goal\xe2\x80\xa6", seconds{4}));
}

Cmd goal_judged(Model& m, GoalJudged e) {
    if (m.s.goal_judging == e.id) m.s.goal_judging = {};
    auto& g = m.d.current.goal;
    if (e.id != m.d.current.id || !g || !g->active()) return Cmd::none();
    // The conversation moved on while the reviewer read it. If the newer
    // turn already ended (its own review was held off by this one), review
    // that instead.
    if (e.at != m.d.current.messages.size() || !m.s.is_idle() || m.s.compacting
        || !m.ui.composer.queued.empty())
        return maybe_review_goal(m);

    const goal::Round round = goal::current_round(m.d.current.messages);
    if (!round.found) return Cmd::none();
    auto verdict = goal::parse_verdict(e.reply);
    // One retry: a cheap model sometimes answers in prose, or the request
    // drops.
    if (!verdict && e.attempt < 2) {
        m.s.goal_judging = m.d.current.id;
        return cmd::review_goal(m, goal::judge_system_prompt(),
                                goal::judge_prompt(g->objective, round),
                                m.d.current.messages.size(), e.attempt + 1);
    }
    const auto out = goal::settle(*g, verdict, round.progress);
    AGT_LOG(Model, Info, "goal.verdict", "id={} kind={} round={} stalls={}",
            e.id.value, static_cast<int>(out.kind), g->rounds, g->stalls);
    switch (out.kind) {
        case goal::Outcome::Kind::Continue: {
            bool went = false;
            Cmd sent = send_goal_turn(m, out.text, went);
            if (!went) {
                pause_goal(m, "the next round couldn't be sent");
                return Cmd::batch(std::move(sent), save_current(m));
            }
            return Cmd::batch(std::move(sent),
                              toast(m, "goal: round " + std::to_string(g->rounds) + "/"
                                           + std::to_string(goal::kMaxRounds) + " \xc2\xb7 "
                                           + g->reason,
                                    seconds{6}));
        }
        case goal::Outcome::Kind::Done:
            return Cmd::batch(save_current(m),
                              toast(m, "\xe2\x9c\x93 goal met: " + out.text, seconds{12}));
        case goal::Outcome::Kind::Paused:
            return Cmd::batch(save_current(m),
                              toast(m, "goal paused: " + out.text + " \xc2\xb7 /goal resume to carry on",
                                    seconds{12}));
    }
    return Cmd::none();
}

}  // namespace xibe::app::detail
