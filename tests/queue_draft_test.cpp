// queue_draft_test -- what you typed, and what you queued, is never lost.
//
// The queue drains through the composer's own submit, so every path that sent
// a queued message used to write over the draft in the box, and a queued
// message opened with Alt+Up was tracked by an index the drain made stale.
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <maya/print.hpp>

#include "xibe/runtime/app/deps.hpp"
#include "xibe/runtime/app/subscribe.hpp"
#include "xibe/runtime/app/update.hpp"
#include "xibe/runtime/app/update/internal.hpp"
#include "xibe/runtime/model.hpp"
#include "xibe/runtime/msg.hpp"
#include "xibe/runtime/view/view.hpp"
#include "xibe/store/store.hpp"
#include "agtest.hpp"
#include "agtest_fx.hpp"

using namespace xibe;
namespace detail = xibe::app::detail;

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
        .new_thread_id = [] { return ThreadId{"t-new"}; },
    });
}

Model send(Model m, Msg msg) { return app::update(std::move(m), std::move(msg)).first; }

Model chat() {
    install_stub_deps();
    Model m;
    m.d.current.id = ThreadId{"t-queue"};
    m.d.model_id   = ModelId{"claude-opus-4-5"};
    Message u; u.role = Role::User;      u.text = "first";
    Message a; a.role = Role::Assistant; a.text = "answer";
    m.d.current.messages.push_back(std::move(u));
    m.d.current.messages.push_back(std::move(a));
    return m;
}

Model busy() {
    Model m = chat();
    m.s.phase = phase::ExecutingTool{phase::Active{}};
    return m;
}

void type(Model& m, std::string text) {
    m.ui.composer.text   = std::move(text);
    m.ui.composer.cursor = static_cast<int>(m.ui.composer.text.size());
}

std::vector<std::string> queued(const Model& m) {
    std::vector<std::string> out;
    for (const auto& q : m.ui.composer.queued) out.push_back(q.text);
    return out;
}

int said(const Model& m, std::string_view text) {
    int n = 0;
    for (const auto& msg : m.d.current.messages) n += msg.role == Role::User && msg.text == text;
    return n;
}

using Texts = std::vector<std::string>;

}  // namespace

TEST_CASE("submit: only a chat's first prompt lets go of the welcome screen's rows") {
    for (const bool first : {true, false}) {
        Model m = chat();
        if (first) m.d.current.messages.clear();
        m.ui.composer.queued.push_back({"hello", {}});
        const Cmd cmd = detail::submit_next_queued(m);
        CHECK(said(m, "hello") == 1);
        CHECK((agtest::fx::find<maya::CommitOverflow>(cmd) != nullptr) == first);
    }
}

TEST_CASE("queue: sending a queued message leaves the draft in the box") {
    Model m = chat();
    m.ui.composer.queued.push_back({"A", {}});
    type(m, "half a thou");
    m.ui.composer.cursor = 4;
    Attachment pic;
    pic.kind = Attachment::Kind::Paste;
    m.ui.composer.attachments.push_back(pic);

    (void)detail::submit_next_queued(m);
    CHECK(said(m, "A") == 1);
    CHECK(m.ui.composer.queued.empty());
    CHECK(m.ui.composer.text == "half a thou");
    CHECK(m.ui.composer.cursor == 4);
    CHECK(m.ui.composer.attachments.size() == 1);
}

TEST_CASE("queue: a message that can't be sent goes back to the head of the queue") {
    Model m = chat();
    m.s.thread_loading = true;   // submit refuses while a thread loads
    m.ui.composer.queued.push_back({"A", {}});
    m.ui.composer.queued.push_back({"B", {}});
    type(m, "draft");
    (void)detail::submit_next_queued(m);
    CHECK((queued(m) == Texts{"A", "B"}));
    CHECK(m.ui.composer.text == "draft");
}

TEST_CASE("queue: a turn ending while you look at a queued message sends each once") {
    Model m = busy();
    for (const char* t : {"A", "B", "C"}) m.ui.composer.queued.push_back({t, {}});
    type(m, "draft");
    for (int i = 0; i < 3; ++i) m = send(std::move(m), Msg{ComposerQueuePeekPrev{}});
    REQUIRE(m.ui.composer.text == "A");

    m.s.phase = phase::Idle{};
    (void)detail::submit_next_queued(m);
    CHECK(said(m, "A") == 1);
    CHECK((queued(m) == Texts{"B", "C"}));       // B used to be erased in A's place
    CHECK(m.ui.composer.text == "draft");      // A is gone, so its peek is over
    CHECK(m.ui.composer.is_live());
}

TEST_CASE("queue: an open peek follows its message when one before it is sent") {
    Model m = busy();
    for (const char* t : {"A", "B", "C"}) m.ui.composer.queued.push_back({t, {}});
    m = send(std::move(m), Msg{ComposerQueuePeekPrev{}});   // C
    m = send(std::move(m), Msg{ComposerCharInput{U'!'}});
    m.s.phase = phase::Idle{};
    (void)detail::submit_next_queued(m);
    CHECK(m.ui.composer.queue_peek_index() == 1);
    CHECK(m.ui.composer.text == "C!");

    m.s.phase = phase::ExecutingTool{phase::Active{}};
    m = send(std::move(m), Msg{ComposerEnter{}});
    CHECK((queued(m) == Texts{"B", "C!"}));
}

TEST_CASE("queue: Enter puts an edited message back in its place, and the draft returns") {
    Model m = busy();
    for (const char* t : {"A", "B"}) m.ui.composer.queued.push_back({t, {}});
    type(m, "draft");
    m = send(std::move(m), Msg{ComposerQueuePeekPrev{}});
    m = send(std::move(m), Msg{ComposerQueuePeekPrev{}});
    m = send(std::move(m), Msg{ComposerCharInput{U'2'}});
    m = send(std::move(m), Msg{ComposerEnter{}});
    CHECK((queued(m) == Texts{"A2", "B"}));      // not A, B and A2
    CHECK(m.ui.composer.text == "draft");
}

TEST_CASE("queue: emptying a queued message and pressing Enter removes it") {
    Model m = busy();
    for (const char* t : {"A", "B"}) m.ui.composer.queued.push_back({t, {}});
    m = send(std::move(m), Msg{ComposerQueuePeekPrev{}});
    m = send(std::move(m), Msg{ComposerBackspace{}});
    m = send(std::move(m), Msg{ComposerEnter{}});
    CHECK((queued(m) == Texts{"A"}));
}

TEST_CASE("queue: an error hands it back instead of leaving it behind the next message") {
    Model m = chat();
    m.ui.composer.queued.push_back({"A", {}});
    m.ui.composer.queued.push_back({"B", {}});
    (void)detail::recall_queue(m);
    CHECK(m.ui.composer.queued.empty());
    CHECK(m.ui.composer.text.find("A") != std::string::npos);
    CHECK(m.ui.composer.text.find("B") != std::string::npos);
}

TEST_CASE("queue: cancelling a compaction doesn't mark the last answer interrupted") {
    Model m = chat();
    m.s.phase      = phase::Streaming{phase::Active{}};
    m.s.compacting = true;
    m = send(std::move(m), Msg{CancelStream{}});
    REQUIRE_FALSE(m.d.current.messages.empty());
    CHECK(m.d.current.messages.back().text == "answer");
    CHECK_FALSE(m.s.compacting);
}

TEST_CASE("threads: leaving one for another keeps it, even with its turn cancelled") {
    // A prompt whose turn was cancelled or failed had never been saved.
    Model m = chat();
    m.d.current.messages.pop_back();
    Thread other;
    other.id = ThreadId{"t-other"};
    Message u; u.role = Role::User; u.text = "other";
    other.messages.push_back(std::move(u));
    m.s.loading_thread = other.id;
    m.s.thread_loading = true;
    m = send(std::move(m), Msg{ThreadLoaded{std::move(other)}});
    CHECK(m.d.current.id.value == "t-other");
    bool listed = false;
    for (const auto& t : m.d.threads) listed |= t.id.value == "t-queue";
    CHECK(listed);
}

namespace {
maya::KeyEvent key(char32_t c) {
    maya::KeyEvent ev{};
    ev.key = maya::CharKey{c};
    return ev;
}
const auto kStart = app::kTestEpoch + std::chrono::hours{1};
Model at(Model m, Msg msg, std::chrono::milliseconds t) {
    return app::update(std::move(m), std::move(msg), kStart + t).first;
}
// A turn that reaches a permission prompt at `t`.
Model asks(Model m, std::chrono::milliseconds t) {
    m.d.pending_permission = PendingPermission{ToolCallId{"p1"}, ToolName{"write"}, "needs approval"};
    m.s.phase = phase::AwaitingPermission{phase::Active{}};
    return at(std::move(m), Msg{NoOp{}}, t);
}
bool composes(const std::optional<Msg>& r) {
    return r && std::holds_alternative<msg::ComposerMsg>(*r);
}
}  // namespace

TEST_CASE("prompt: typing when it opens goes on into the box, and answers nothing") {
    using namespace std::chrono_literals;
    Model m = busy();
    m = at(std::move(m), Msg{ComposerCharInput{U't'}}, 0ms);
    m = at(std::move(m), Msg{ComposerCharInput{U'r'}}, 90ms);
    m = asks(std::move(m), 150ms);
    for (char32_t c : {U'y', U'n', U'a'}) CHECK(composes(app::on_key(m, key(c))));
    m = at(std::move(m), Msg{ComposerCharInput{U'y'}}, 200ms);
    CHECK(m.ui.composer.text == "try");
    CHECK(m.d.pending_permission);

    // Too soon after the last key, then a pause.
    m = at(std::move(m), Msg{PromptReady{}}, 850ms);
    CHECK(composes(app::on_key(m, key(U'y'))));
    m = at(std::move(m), Msg{PromptReady{}}, 901ms);
    const auto yes = app::on_key(m, key(U'y'));
    REQUIRE(yes);
    CHECK_FALSE(composes(yes));
}

TEST_CASE("prompt: with nobody typing it takes its keys at once") {
    Model m = asks(busy(), std::chrono::milliseconds{0});
    const auto yes = app::on_key(m, key(U'y'));
    REQUIRE(yes);
    CHECK_FALSE(composes(yes));
}

TEST_CASE("prompt: on a small screen the command and the keys both show") {
    auto screen = [](int cols, int rows) {
        Model m = asks(busy(), std::chrono::milliseconds{0});
        ToolUse tc;
        tc.id     = ToolCallId{"p1"};
        tc.name   = ToolName{"shell"};
        tc.args   = {{"command", "rm -rf build"}};
        tc.status = ToolUse::Pending{};
        m.d.current.messages.back().tool_calls.push_back(std::move(tc));
        m.ui.term_cols = cols;
        m.ui.term_rows = rows;
        const std::string all = maya::render_to_string(ui::view(m), cols);
        // What the terminal shows is the last `rows` lines.
        std::size_t at = all.find_last_not_of("\n ");
        for (int i = 0; i < rows && at != std::string::npos && at > 0; ++i)
            at = all.rfind('\n', at - 1);
        return at == std::string::npos ? all : all.substr(at);
    };
    for (const auto& [cols, rows] : {std::pair{80, 14}, {40, 12}, {80, 24}}) {
        const std::string s = screen(cols, rows);
        CHECK(s.find("$ rm -rf build") != std::string::npos);
        CHECK(s.find("deny") != std::string::npos);
        CHECK((s.find("awaiting permission") != std::string::npos) == (rows == 24));
    }
}

TEST_CASE("composer: up and down move between the lines of a draft") {
    Model m = chat();
    type(m, "first line\nab\nthird line");
    m.ui.composer.cursor = 5;                                  // "first| line"
    auto line = [&](int d) { m = send(std::move(m), Msg{ComposerCursorLine{d}}); return m.ui.composer.cursor; };
    CHECK(line(+1) == 13);                                     // "ab|"
    CHECK(line(+1) == 16);                                     // "th|ird line"
    CHECK(line(-1) == 13);
    CHECK(line(-1) == 2);
    CHECK(line(-1) == 0);                                      // above the first: its start
    m.ui.composer.cursor = 20;
    CHECK(line(+1) == static_cast<int>(m.ui.composer.text.size()));
}
