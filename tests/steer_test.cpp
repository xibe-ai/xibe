// steer_test -- steering a running turn (#166), end to end without a terminal.
//
// The contract:
//   * Alt+Enter on an EMPTY composer with messages queued behind a running
//     turn is ComposerSteer; with text in the box it is still a newline, and
//     with nothing queued (or no turn running) it is a newline too.
//   * Steering marks the queue; nothing is sent until the turn's next step.
//   * The next step is when the tools in flight settle: the steered messages
//     go in AFTER the tool results and BEFORE the continuation, in queue
//     order, each flagged `steered`. Unsteered items keep waiting.
//   * A steer does not open a turn: Smart Mode keeps the turn's route.
//   * The flag survives a save and reload.
//   * Idle, Alt+Enter sends the queue now.
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "xibe/io/persistence.hpp"
#include "xibe/runtime/app/cmd_factory.hpp"
#include "xibe/runtime/app/deps.hpp"
#include "xibe/runtime/app/subscribe.hpp"
#include "xibe/runtime/app/update.hpp"
#include "xibe/runtime/model.hpp"
#include "xibe/runtime/msg.hpp"
#include "xibe/store/store.hpp"
#include "agtest.hpp"

using namespace xibe;
using nlohmann::json;

namespace {

void install_stub_deps() {
    app::install_deps(app::Deps{
        .stream        = [](const maya::unlocked&, provider::Request, provider::EventSink) {},
        .save_thread   = [](const Thread&) {},
        .delete_thread = [](const ThreadId&) {},
        .load_threads  = [] { return std::vector<Thread>{}; },
        .load_thread   = [](const ThreadId&) { return std::optional<Thread>{}; },
        .load_settings = [] { return store::Settings{}; },
        .save_settings = [](const store::Settings&) {},
        .new_thread_id = [] { return ThreadId{"t-steer"}; },
    });
}

Model send(Model m, Msg msg) {
    auto [next, cmd] = app::update(std::move(m), std::move(msg));
    (void)cmd;
    return std::move(next);
}

// A turn whose one tool call is running: the moment a steer waits for.
Model running_tool() {
    Model m;
    m.d.current.id = ThreadId{"t-steer"};
    m.d.model_id   = ModelId{"claude-opus-4-5"};
    Message user;
    user.role = Role::User;
    user.text = "refactor the parser";
    m.d.current.messages.push_back(std::move(user));
    Message asst;
    asst.role = Role::Assistant;
    ToolUse rd;
    rd.id     = ToolCallId{"r1"};
    rd.name   = ToolName{"read"};
    rd.args   = json{{"path", "parser.cpp"}};
    rd.status = ToolUse::Running{std::chrono::steady_clock::now()};
    asst.tool_calls.push_back(std::move(rd));
    m.d.current.messages.push_back(std::move(asst));
    m.s.phase = phase::ExecutingTool{phase::Active{}};
    return m;
}

Model tool_settles(Model m) {
    return send(std::move(m), Msg{ToolExecOutput{ToolCallId{"r1"}, std::string{"int parse();"}}});
}

maya::KeyEvent alt_enter() {
    maya::KeyEvent ev{};
    ev.key = maya::SpecialKey::Enter;
    ev.mods.alt = true;
    return ev;
}

bool is_steer(const std::optional<Msg>& routed) {
    if (!routed || !std::holds_alternative<msg::ComposerMsg>(*routed)) return false;
    return std::holds_alternative<ComposerSteer>(std::get<msg::ComposerMsg>(*routed));
}

std::vector<const Message*> steered(const Model& m) {
    std::vector<const Message*> out;
    for (const auto& msg : m.d.current.messages)
        if (msg.steered) out.push_back(&msg);
    return out;
}

}  // namespace

TEST_CASE("steer: Alt+Enter is a steer only on an empty box with a queue behind a turn") {
    install_stub_deps();
    Model m = running_tool();
    m.ui.composer.queued.push_back({"use the new lexer", {}});
    CHECK(is_steer(app::on_key(m, alt_enter())));

    // Text in the box: still a newline.
    m.ui.composer.text = "half a thought";
    CHECK_FALSE(is_steer(app::on_key(m, alt_enter())));
    m.ui.composer.text.clear();

    // Nothing queued: a newline.
    m.ui.composer.queued.clear();
    CHECK_FALSE(is_steer(app::on_key(m, alt_enter())));

    // No turn running: nothing to steer.
    Model idle;
    idle.ui.composer.queued.push_back({"later", {}});
    CHECK_FALSE(is_steer(app::on_key(idle, alt_enter())));
}

TEST_CASE("steer: marks the queue and sends nothing until the next step") {
    install_stub_deps();
    Model m = running_tool();
    m.ui.composer.queued.push_back({"use the new lexer", {}});
    m.ui.composer.queued.push_back({"and keep the old API", {}});
    const auto before = m.d.current.messages.size();

    m = send(std::move(m), Msg{ComposerSteer{}});
    REQUIRE(m.ui.composer.queued.size() == 2);
    CHECK(m.ui.composer.queued[0].steer);
    CHECK(m.ui.composer.queued[1].steer);
    CHECK_MESSAGE(m.d.current.messages.size() == before, "a running tool is never cut short");
    CHECK_MESSAGE(m.s.status.find("steering") != std::string::npos, "the keypress is answered");
}

TEST_CASE("steer: goes in after the tool results, before the continuation, in order") {
    install_stub_deps();
    Model m = running_tool();
    m.ui.composer.queued.push_back({"use the new lexer", {}});
    m.ui.composer.queued.push_back({"and keep the old API", {}});
    m = send(std::move(m), Msg{ComposerSteer{}});
    m = tool_settles(std::move(m));

    const auto& msgs = m.d.current.messages;
    REQUIRE(msgs.size() == 5);
    CHECK(msgs[1].role == Role::Assistant);
    CHECK(msgs[1].tool_calls.front().is_done());
    CHECK(msgs[2].role == Role::User);
    CHECK(msgs[2].steered);
    CHECK(msgs[2].text == "use the new lexer");
    CHECK(msgs[3].steered);
    CHECK(msgs[3].text == "and keep the old API");
    CHECK_MESSAGE(msgs[4].role == Role::Assistant, "the continuation answers the steer");
    CHECK(m.s.is_streaming());
    CHECK(m.ui.composer.queued.empty());

    // Typed by the user (history, titles), but not a turn of its own.
    CHECK(msgs[2].typed_by_user());
    CHECK_FALSE(msgs[2].opens_turn());
    CHECK(msgs[0].opens_turn());
}

TEST_CASE("steer: unsteered messages keep waiting for the turn to end") {
    install_stub_deps();
    Model m = running_tool();
    m.ui.composer.queued.push_back({"steer this", {}});
    m = send(std::move(m), Msg{ComposerSteer{}});
    // Queued AFTER the steer: a plain follow-up, not part of it.
    m.ui.composer.queued.push_back({"then write tests", {}});
    m = tool_settles(std::move(m));

    const auto s = steered(m);
    REQUIRE(s.size() == 1);
    CHECK(s.front()->text == "steer this");
    REQUIRE(m.ui.composer.queued.size() == 1);
    CHECK(m.ui.composer.queued.front().text == "then write tests");
    CHECK_FALSE(m.ui.composer.queued.front().steer);
}

TEST_CASE("steer: a plain queue still waits for the end of the turn") {
    install_stub_deps();
    Model m = running_tool();
    m.ui.composer.queued.push_back({"after you're done", {}});
    m = tool_settles(std::move(m));
    CHECK(steered(m).empty());
    CHECK(m.ui.composer.queued.size() == 1);
    CHECK(m.d.current.messages.size() == 3);   // user, tool round, continuation
}

TEST_CASE("steer: Smart Mode keeps the turn's route through a steer") {
    install_stub_deps();
    Model m = running_tool();
    m.ui.composer.queued.push_back({"no, smaller", {}});
    m = send(std::move(m), Msg{ComposerSteer{}});
    m = tool_settles(std::move(m));
    REQUIRE(steered(m).size() == 1);
    const auto r = app::cmd::resolve_turn_routing(m);
    if (r.orchestrate)
        CHECK_MESSAGE(r.user_msg == m.d.current.messages.front().id.value,
                      "the route belongs to the prompt that opened the turn");
    // Never stamped as a turn opener, so no <turn-size> note rides it.
    CHECK_FALSE(steered(m).front()->turn_tier.has_value());
    CHECK_FALSE(steered(m).front()->turn_effort.has_value());
}

TEST_CASE("steer: the flag survives save and reload") {
    Message msg;
    msg.role    = Role::User;
    msg.text    = "use the new lexer";
    msg.steered = true;
    const auto back = persistence::message_from_json(persistence::message_to_json(msg));
    REQUIRE(back.has_value());
    CHECK(back->steered);

    Message plain;
    plain.role = Role::User;
    plain.text = "hi";
    const auto j = persistence::message_to_json(plain);
    CHECK_MESSAGE(!j.contains("steered"), "an ordinary message gains no bytes");
}

TEST_CASE("steer: idle, Alt+Enter sends the queue now") {
    install_stub_deps();
    Model m;
    m.d.current.id = ThreadId{"t-steer"};
    m.d.model_id   = ModelId{"claude-opus-4-5"};
    m.ui.composer.queued.push_back({"left over", {}});
    m = send(std::move(m), Msg{ComposerSteer{}});
    CHECK(m.ui.composer.queued.empty());
    bool sent = false;
    for (const auto& msg : m.d.current.messages)
        if (msg.role == Role::User && msg.text == "left over") sent = true;
    CHECK(sent);
    CHECK(m.s.active());
}
