// settings_rows_input_test — every editable row on every settings pane takes
// input through the real key path (on_key -> update), not just the reducer.
//
// For each row: an in-place kind (toggle, choice, slider, number) must change
// on → or ←; a text kind must enter an edit on a typed letter, keep the edit
// across several keys, and leave it on Enter. A row that ignores all of that
// is a dead field.

#include "agtest.hpp"

#include "agentty/runtime/app/deps.hpp"
#include "agentty/runtime/app/cmd_factory.hpp"   // generate_thread_title
#include "agentty/runtime/app/program.hpp"   // AgenttyApp::visual_hash (the render gate)
#include "agentty/runtime/app/subscribe.hpp"
#include "agentty/runtime/app/update.hpp"
#include "agentty/runtime/panel/form.hpp"
#include "agentty/runtime/panel/nav.hpp"
#include "agentty/runtime/panel/rag.hpp"
#include "agentty/runtime/panel/settings/categories.hpp"
#include "agentty/runtime/panel/settings/items.hpp"
#include "agentty/runtime/panel/step.hpp"
#include "agentty/runtime/panel/thread_filter.hpp"
#include "agentty/runtime/panel/top.hpp"
#include "agentty/io/persistence.hpp"   // kTitleMaxBytes
#include "agtest_fx.hpp"

#include <maya/terminal/input.hpp>

#include <concepts>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace pn = agentty::ui::panel;
namespace se = agentty::settings;
using namespace agentty;

namespace {

store::Settings g_settings;

void install_stub_deps() {
    app::install_deps(app::Deps{
        .stream         = [](const maya::unlocked&, auto, auto) {},
        .save_thread    = [](const Thread&) {},
        .delete_thread  = [](const auto&) {},
        .load_threads   = [] { return std::vector<Thread>{}; },
        .load_thread    = [](const ThreadId&) { return std::optional<Thread>{}; },
        .load_settings  = [] { return g_settings; },
        .save_settings  = [](const store::Settings& s) { g_settings = s; },
        .new_thread_id  = [] { return ThreadId{"t-rows"}; },
        .title_from     = [](std::string_view t) { return std::string{t}; },
        .auth           = {},
    });
}

maya::KeyEvent sk(maya::SpecialKey k) { return maya::KeyEvent{k, {}, {}}; }
maya::KeyEvent ch(char32_t c) { return maya::KeyEvent{maya::CharKey{c}, {}, {}}; }

Model press(Model m, const maya::KeyEvent& ev) {
    if (auto msg = app::on_key(m, ev))
        m = app::update(std::move(m), std::move(*msg)).first;
    return m;
}

using FormOf = std::function<form::Form*(Model&)>;

std::string show(const form::FieldValue& v) {
    return std::visit([](const auto& x) -> std::string {
        using T = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<T, form::field::Toggle>) return x.on ? "on" : "off";
        else if constexpr (std::is_same_v<T, form::field::Choice>) return std::to_string(x.index);
        else if constexpr (std::is_same_v<T, form::field::Number>) return std::to_string(form::number_value(x));
        else if constexpr (std::is_same_v<T, form::field::Slider>) return std::to_string(x.value);
        else if constexpr (requires { x.value; }) return std::string{x.value};
        else return "";
    }, v);
}

// Visit every row in turn and exercise each one.
void exercise(const std::string pane, Msg open, const FormOf& form_of,
              const std::vector<std::string>& skip = {}, Model start = {}) {
    install_stub_deps();
    Model m = app::update(std::move(start), std::move(open)).first;
    form::Form* f = form_of(m);
    REQUIRE_MESSAGE(f != nullptr, pane);
    const auto kind = pn::top(m);
    int checked = 0;

    for (int at = 0; at < 200; ++at) {
        f = form_of(m);
        REQUIRE_MESSAGE(f != nullptr, pane << ": pane closed by a key");
        if (at >= static_cast<int>(f->fields.size())) break;
        if (f->fields[static_cast<std::size_t>(at)].is_header()) continue;
        f->cursor = at;
        const auto* row = f->focused();
        if (!row) break;
        const std::string id = row->id;

        const bool skipped = std::find(skip.begin(), skip.end(), id) != skip.end();
        if (row->is_pick() && !skipped) {
            // A pick hands off on Enter: something else must take the
            // keyboard, and Esc must come back to this pane.
            m = press(std::move(m), sk(maya::SpecialKey::Enter));
            const bool moved = pn::top(m) != kind || [&] {
                auto* g = form_of(m);
                return g && g->choosing();
            }();
            bool sub_open = false;
            if (auto* a = m.ui.panel.get<pn::Appearance>()) sub_open = a->pane.picking;
            CHECK_MESSAGE((moved || sub_open), pane << " / " << id << ": Enter on a pick did nothing");
            for (int i = 0; i < 3 && pn::top(m) != kind; ++i)
                m = press(std::move(m), sk(maya::SpecialKey::Escape));
            if (auto* a = m.ui.panel.get<pn::Appearance>(); a && a->pane.picking)
                m = press(std::move(m), sk(maya::SpecialKey::Escape));
            REQUIRE_MESSAGE(pn::top(m) == kind, pane << " / " << id << ": Esc did not come back");
            ++checked;
            continue;
        }
        if (!row->editable())
            MESSAGE(pane << " / " << id << ": not editable ("
                    << (row->locked ? "locked: " + row->locked_reason
                        : row->is_pick() ? std::string{"pick"}
                        : row->is_action() ? std::string{"action"} : std::string{"?"}) << ")");
        if (row->editable() && !skipped) {
            const std::string before = show(row->value);
            if (row->is_text_like()) {
                // Type-to-edit, two more keys, then Enter leaves the edit.
                m = press(std::move(m), ch(U'7'));
                m = press(std::move(m), ch(U'x'));
                m = press(std::move(m), sk(maya::SpecialKey::Backspace));
                f = form_of(m);
                REQUIRE(f != nullptr);
                CHECK_MESSAGE(f->editing(), pane << " / " << id << ": typing did not start an edit");
                m = press(std::move(m), sk(maya::SpecialKey::Enter));
                f = form_of(m);
                REQUIRE(f != nullptr);
                CHECK_MESSAGE(!f->editing(), pane << " / " << id << ": Enter did not end the edit");
                ++checked;
            } else {
                m = press(std::move(m), sk(maya::SpecialKey::Right));
                f = form_of(m);
                REQUIRE(f != nullptr);
                std::string after = f->find(id) ? show(f->find(id)->value) : before;
                if (after == before) {   // already at max: try the other way
                    m = press(std::move(m), sk(maya::SpecialKey::Left));
                    f = form_of(m);
                    REQUIRE(f != nullptr);
                    after = f->find(id) ? show(f->find(id)->value) : before;
                }
                CHECK_MESSAGE(after != before, pane << " / " << id << ": arrows did nothing");
                ++checked;
            }
        }
        // Still on this pane, cursor still where we left it?
        REQUIRE_MESSAGE(pn::top(m) == kind, pane << " / " << id << ": a key left the pane");
    }
    CHECK_MESSAGE(checked > 0, pane << ": no editable rows exercised");
    MESSAGE(pane << ": " << checked << " rows exercised");
}

}  // namespace

TEST_CASE("settings rows: every plugin add-form row takes input") {
    // The add form opens from the Plugins list with `a`.
    install_stub_deps();
    Model m = app::update(Model{}, Msg{OpenSettingsList{settings::Category::Plugins}}).first;
    m = press(std::move(m), ch(U'a'));
    REQUIRE(m.ui.panel.get<pn::PluginEdit>() != nullptr);
    exercise("Plugin add", Msg{SettingsListMove{0}},
             [](Model& mm) -> form::Form* {
                 auto* o = mm.ui.panel.get<pn::PluginEdit>();
                 return o ? &o->form : nullptr;
             }, {}, std::move(m));
}

TEST_CASE("settings rows: list keys move, open and come back") {
    install_stub_deps();
    for (auto c : {settings::Category::General, settings::Category::Plugins,
                   settings::Category::Commands, settings::Category::Agents,
                   settings::Category::Hooks}) {
        Model m = app::update(Model{}, Msg{OpenSettingsList{c}}).first;
        const auto* o = m.ui.panel.get<pn::SettingsList>();
        REQUIRE(o != nullptr);
        const int n = static_cast<int>(settings::items_for(m, c).size());
        const int start = o->index;
        m = press(std::move(m), sk(maya::SpecialKey::Down));
        o = m.ui.panel.get<pn::SettingsList>();
        REQUIRE(o != nullptr);
        if (n > 1) CHECK_MESSAGE(o->index != start, settings::label(c) << ": Down did nothing");
        m = press(std::move(m), sk(maya::SpecialKey::Escape));
        CHECK_MESSAGE(m.ui.panel.get<pn::SettingsList>() == nullptr,
                      settings::label(c) << ": Esc did not close");
    }
}

TEST_CASE("settings rows: a paste lands in the open pane, never the composer") {
    // Appearance and Sandbox were missing from the paste router, and RAG,
    // Smart Mode and Plugin only took a paste mid-edit; the rest fell
    // through to the composer hidden behind the pane.
    install_stub_deps();
    const auto composer_after = [](Msg open, Model start = {}) {
        Model m = app::update(std::move(start), std::move(open)).first;
        const std::string before = m.ui.composer.text;
        auto msg = app::on_paste(m, maya::PasteEvent{"pasted"});
        m = app::update(std::move(m), std::move(msg)).first;
        return m.ui.composer.text == before;
    };
    Model sb;
    sb.d.persisted.sandbox.configured = true;
    CHECK_MESSAGE(composer_after(Msg{OpenAppearance{}}), "Appearance");
    CHECK_MESSAGE(composer_after(Msg{OpenSandbox{}}, std::move(sb)), "Sandbox");
    CHECK_MESSAGE(composer_after(Msg{OpenSmartMode{}}), "Smart Mode");
    CHECK_MESSAGE(composer_after(Msg{OpenRag{}}), "RAG");
    CHECK_MESSAGE(composer_after(Msg{OpenWebSearch{}}), "Web Search");
    CHECK_MESSAGE(composer_after(Msg{OpenSkillsSettings{}}), "Skills");
}

TEST_CASE("lists: a single step wraps, a page step stops at the end") {
    CHECK(ui::step(4, +1, 5) == 0);    // ↓ on the last row → first
    CHECK(ui::step(0, -1, 5) == 4);    // ↑ on the first row → last
    CHECK(ui::step(2, +10, 5) == 4);   // PgDn stops at the bottom
    CHECK(ui::step(2, -10, 5) == 0);
    CHECK(ui::step(0, +1, 0) == 0);    // empty list
    // Skipping headers still wraps.
    const auto hdr = [](int i) { return i == 0 || i == 3; };
    CHECK(ui::step_over(4, +1, 5, hdr) == 1);
    CHECK(ui::step_over(1, -1, 5, hdr) == 4);
}

TEST_CASE("settings search: finds a setting in any pane and opens it on that row") {
    install_stub_deps();
    Model m = app::update(Model{}, Msg{OpenSettingsList{settings::Category::General}}).first;
    auto* hub = m.ui.panel.get<pn::SettingsList>();
    REQUIRE(hub != nullptr);
    REQUIRE_FALSE(hub->index_rows.empty());

    // Typing goes into the search, not to row shortcuts.
    for (char32_t c : std::u32string{U"prose"}) m = press(std::move(m), ch(c));
    hub = m.ui.panel.get<pn::SettingsList>();
    REQUIRE(hub != nullptr);
    CHECK(hub->query == "prose");
    const auto hits = settings::search(hub->index_rows, hub->query);
    REQUIRE_FALSE(hits.empty());
    const auto& top = hub->index_rows[static_cast<std::size_t>(hits.front())];
    CHECK(top.pane == settings::ListOpen::Pane::Appearance);

    // Enter opens that pane with the cursor on the matched row.
    m = press(std::move(m), sk(maya::SpecialKey::Enter));
    auto* ap = m.ui.panel.get<pn::Appearance>();
    REQUIRE(ap != nullptr);
    REQUIRE(ap->pane.form.focused() != nullptr);
    CHECK(ap->pane.form.focused()->id == top.row);

    // Esc comes back to the search, query intact; Esc again clears it;
    // a third Esc closes.
    m = press(std::move(m), sk(maya::SpecialKey::Escape));
    hub = m.ui.panel.get<pn::SettingsList>();
    REQUIRE(hub != nullptr);
    CHECK(hub->query == "prose");
    m = press(std::move(m), sk(maya::SpecialKey::Escape));
    hub = m.ui.panel.get<pn::SettingsList>();
    REQUIRE(hub != nullptr);
    CHECK(hub->query.empty());
    m = press(std::move(m), sk(maya::SpecialKey::Escape));
    CHECK(m.ui.panel.get<pn::SettingsList>() == nullptr);
}

TEST_CASE("settings search: an advanced row opens with advanced rows shown") {
    install_stub_deps();
    Model m = app::update(Model{}, Msg{OpenSmartMode{"smart.deep_margin"}}).first;
    auto* o = m.ui.panel.get<pn::SmartMode>();
    REQUIRE(o != nullptr);
    CHECK(o->advanced);
    REQUIRE(o->form.focused() != nullptr);
    CHECK(o->form.focused()->id == "smart.deep_margin");
}

TEST_CASE("settings search: every indexed row exists in the pane it names") {
    // The index is built from the panes' own forms, so each hit must open on
    // a real row. Catches a pane whose open path builds a different form.
    install_stub_deps();
    Model base = app::update(Model{}, Msg{OpenSettingsList{settings::Category::General}}).first;
    const auto rows = base.ui.panel.get<pn::SettingsList>()->index_rows;
    for (const auto& h : rows) {
        Model m = app::update(Model{}, Msg{OpenSettingsList{settings::Category::General}}).first;
        using P = settings::ListOpen::Pane;
        if (h.pane == P::General) {
            // A hub row: the index points at the row the hub draws.
            const auto hub = settings::items_for(m, settings::Category::General);
            REQUIRE(h.item >= 0);
            REQUIRE(h.item < static_cast<int>(hub.size()));
            CHECK_MESSAGE(hub[static_cast<std::size_t>(h.item)].primary == h.label,
                          "General / " << h.label);
            continue;
        }
        Msg open = h.pane == P::Rag        ? Msg{OpenRag{h.row}}
                 : h.pane == P::Smart      ? Msg{OpenSmartMode{h.row}}
                 : h.pane == P::Appearance ? Msg{OpenAppearance{h.row}}
                 : h.pane == P::Sandbox    ? Msg{OpenSandbox{h.row}}
                 : h.pane == P::Paste      ? Msg{OpenPasteSettings{h.row}}
                 : h.pane == P::Prefill    ? Msg{OpenPrefill{h.row}}
                 : h.pane == P::Skills     ? Msg{OpenSkillsSettings{h.row}}
                                           : Msg{OpenWebSearch{h.row}};
        m = app::update(std::move(m), std::move(open)).first;
        const form::Form* f = nullptr;
        if (auto* x = m.ui.panel.get<pn::Rag>())        f = &x->embed.form;
        if (auto* x = m.ui.panel.get<pn::SmartMode>())  f = &x->form;
        if (auto* x = m.ui.panel.get<pn::Appearance>()) f = &x->pane.form;
        if (auto* x = m.ui.panel.get<pn::Sandbox>())    f = &x->pane.form;
        if (auto* x = m.ui.panel.get<pn::WebSearch>())  f = &x->form;
        if (auto* x = m.ui.panel.get<pn::PasteSettings>()) f = &x->form;
        if (auto* x = m.ui.panel.get<pn::SkillsSettings>()) f = &x->form;
        if (auto* x = m.ui.panel.get<pn::Prefill>())    f = &x->form;
        REQUIRE(f != nullptr);
        REQUIRE(f->focused() != nullptr);
        CHECK_MESSAGE(f->focused()->id == h.row,
                      settings::pane_label(h.pane) << " / " << h.row);
    }
}

TEST_CASE("settings: Esc closes the Skills pane, and close_msg names it") {
    // The pane is its own slot (NOT the read-only viewer), so it needs its own
    // close message — a NoOp here would leave the modal trapping the user.
    install_stub_deps();
    CHECK(std::holds_alternative<msg::SkillsSettingsMsg>(
        pn::close_msg(pn::Kind::SkillsSettings)));

    Model m = app::update(Model{}, Msg{OpenSkillsSettings{}}).first;
    REQUIRE(m.ui.panel.get<pn::SkillsSettings>() != nullptr);
    CHECK(pn::top(m) == pn::Kind::SkillsSettings);

    // Esc through the real key path, not the message: the routing arm and
    // the escape guarantee both have to be there.
    m = press(std::move(m), sk(maya::SpecialKey::Escape));
    CHECK(m.ui.panel.get<pn::SkillsSettings>() == nullptr);
}

// Does the Cmd carry a TASK? `cmd::load_library()` is an io_task_isolated
// (cmd_factory.cpp:3109) and fx:: has no accessor for tasks (agtest_fx.hpp
// covers effects only), so walk the Cmd here. A task payload is recognised by
// SHAPE — it holds a `thunk` and a `where` — rather than by naming its type:
// tests/lint/layering.cmake forbids agentty's tree (tests included) from
// mentioning the runtime under maya.
bool has_task(const Cmd& c) {
    return std::visit([]<class X>(const X& x) -> bool {
        using U = std::remove_cvref_t<X>;
        if constexpr (std::same_as<U, Cmd::Batch>) {
            for (const auto& inner : x.cmds)
                if (has_task(inner)) return true;
            return false;
        } else if constexpr (requires { x.thunk; x.where; }) {
            return true;
        } else {
            return false;
        }
    }, c.inner);
}

// ── Settings → Skills: the catalog cap row ───────────────────────────────

namespace {

// nullptr removes the variable (an empty value is what the CRT calls removal).
void set_cap_env(const char* v) {
#if MAYA_OS_WINDOWS
    _putenv_s("AGENTTY_MAX_SKILLS", v ? v : "");
#else
    if (v) setenv("AGENTTY_MAX_SKILLS", v, 1);
    else   unsetenv("AGENTTY_MAX_SKILLS");
#endif
}

// This shell exports AGENTTY_MAX_SKILLS=500 and compute_cap() reads it LIVE,
// so any case about the DEFAULT has to take it off the process and put it
// back (precedent: tests/agents_md_test.cpp:416-429).
struct EnvCapRestore {
    bool        had = false;
    std::string val;
    EnvCapRestore() {
        const char* e = std::getenv("AGENTTY_MAX_SKILLS");
        had = e != nullptr;
        if (had) val = e;
        set_cap_env(nullptr);
    }
    ~EnvCapRestore() { set_cap_env(had ? val.c_str() : nullptr); }
};

// The installed cap slot is process-global too (agtest_fx.hpp:141 installs
// into it and never restores), so a case that folds PublishSkillsCap through
// fx::run puts it back on the way out.
struct InstalledCapRestore {
    std::optional<std::size_t> was = tools::skills::installed_cap();
    ~InstalledCapRestore() { tools::skills::install_cap(was); }
};

// The Number row of the Skills pane's form.
const form::field::Number* cap_number(const Model& m) {
    const auto* o = m.ui.panel.get<pn::SkillsSettings>();
    if (!o) return nullptr;
    const auto* f = o->form.find("max_skills");
    if (!f) return nullptr;
    return std::get_if<form::field::Number>(&f->value);
}

// Type digits into the focused Number row and LEAVE the field: a Number row
// only settles on leave_edit (form_keys.cpp:156-164), so typing alone leaves
// applied.settled < 0 and nothing commits. Returns false when the Enter never
// routed to the pane, so a routing failure fails AS a routing failure rather
// than as a misleading `has_value()` on a value nothing wrote.
bool type_cap(Model& m, Cmd& out, const std::string& digits) {
    for (char c : digits) m = press(std::move(m), ch(static_cast<char32_t>(c)));
    auto msg = app::on_key(m, sk(maya::SpecialKey::Enter));
    if (!msg) return false;
    auto [next, cmd] = app::update(std::move(m), std::move(*msg));
    m   = std::move(next);
    out = std::move(cmd);
    return true;
}

}  // namespace

TEST_CASE("settings: the Skills pane has a max_skills row at the default") {
    install_stub_deps();
    EnvCapRestore env;
    Model m = app::update(Model{}, Msg{OpenSkillsSettings{}}).first;
    const auto* n = cap_number(m);
    REQUIRE(n != nullptr);
    CHECK(n->value == 64);                       // tools::skills::kMaxSkills
    CHECK(n->min == 0);
    CHECK(n->max == 4096);                       // tools::skills::kMaxSkillCount
}

TEST_CASE("settings: the Skills cap row persists, publishes and reloads") {
    install_stub_deps();
    EnvCapRestore env;
    InstalledCapRestore cap;
    g_settings = store::Settings{};
    Model m = app::update(Model{}, Msg{OpenSkillsSettings{}}).first;
    m.published_max_skills = m.d.persisted.max_skills;   // as if published at startup
    REQUIRE(cap_number(m) != nullptr);

    Cmd cmd;
    REQUIRE_MESSAGE(type_cap(m, cmd, "500"), "Enter did not reach the Skills pane");
    REQUIRE(m.d.persisted.max_skills.has_value());
    CHECK(*m.d.persisted.max_skills == 500u);
    CHECK(agtest::fx::count<SaveSettings>(cmd) == 1);
    const auto* pub = agtest::fx::find<PublishSkillsCap>(cmd);
    REQUIRE(pub != nullptr);
    REQUIRE(pub->max_skills.has_value());
    CHECK(*pub->max_skills == 500u);
    // The library is re-read so the viewer shows the new cap's catalog.
    CHECK(has_task(cmd));

    // The help must name the value the pane JUST wrote, on the very rebuild
    // the commit arm performed — before any effect runs. The cap slot is still
    // on the old value here (the host installs it when it performs the
    // PublishSkillsCap above), so a help derived from the slot alone would
    // still read "64 · default".
    const auto* o = m.ui.panel.get<pn::SkillsSettings>();
    REQUIRE(o != nullptr);
    const auto* row = o->form.find("max_skills");
    REQUIRE(row != nullptr);
    CHECK(row->help.find("500") != std::string::npos);
    CHECK(row->help.find("settings") != std::string::npos);
    CHECK(row->help.find("64") == std::string::npos);
}

TEST_CASE("settings: a cap of 0 is UNLIMITED, not 'never set'") {
    // 0 engaged is the whole point of the feature: mapping it to nullopt
    // would silently flip the user back to the default 64.
    install_stub_deps();
    EnvCapRestore env;
    InstalledCapRestore cap;
    g_settings = store::Settings{};
    Model m = app::update(Model{}, Msg{OpenSkillsSettings{}}).first;
    m.published_max_skills = m.d.persisted.max_skills;
    REQUIRE(cap_number(m) != nullptr);

    Cmd cmd;
    REQUIRE_MESSAGE(type_cap(m, cmd, "0"), "Enter did not reach the Skills pane");
    REQUIRE(m.d.persisted.max_skills.has_value());
    CHECK(*m.d.persisted.max_skills == 0u);
    const auto* pub = agtest::fx::find<PublishSkillsCap>(cmd);
    REQUIRE(pub != nullptr);
    REQUIRE(pub->max_skills.has_value());
    CHECK(*pub->max_skills == 0u);
}

TEST_CASE("settings: an installed cap above the ceiling clamps in the row") {
    install_stub_deps();
    Model m;
    m.d.persisted.max_skills = std::size_t{999999};
    m = app::update(std::move(m), Msg{OpenSkillsSettings{}}).first;
    const auto* n = cap_number(m);
    REQUIRE(n != nullptr);
    CHECK(n->value == 4096);
}

TEST_CASE("settings: the cap row's help names the value in force and its source") {
    install_stub_deps();
    EnvCapRestore env;
    InstalledCapRestore cap;

    const auto help_with = [](std::optional<std::size_t> installed) {
        tools::skills::install_cap(installed);
        Model m = app::update(Model{}, Msg{OpenSkillsSettings{}}).first;
        const auto* o = m.ui.panel.get<pn::SkillsSettings>();
        if (!o) return std::string{"<no pane>"};
        const auto* f = o->form.find("max_skills");
        if (!f) return std::string{"<no row>"};
        return f->help;
    };

    // Nothing installed, nothing in the env: the default, said plainly.
    const auto plain = help_with(std::nullopt);
    CHECK(plain.find("64") != std::string::npos);
    CHECK(plain.find("default") != std::string::npos);

    // The setting in force.
    const auto set = help_with(std::size_t{128});
    CHECK(set.find("128") != std::string::npos);
    CHECK(set.find("settings") != std::string::npos);

    // 0 installed = unlimited. The cap the SLOT resolves to is 4096, so the
    // help must read the installed value to say this — current_cap() alone
    // would print "4096 · from settings".
    const auto unlimited = help_with(std::size_t{0});
    CHECK(unlimited.find("0") != std::string::npos);
    CHECK(unlimited.find("unlimited") != std::string::npos);
    CHECK(unlimited.find("4096") == std::string::npos);
    CHECK(unlimited.find("settings") != std::string::npos);

    // The env var WINS over the setting, and the code short-circuits before it
    // ever looks at the installed value — so this arm needs the env actually
    // set, which is the one thing EnvCapRestore takes away. With it set, a
    // pending setting must not be mentioned at all: naming "settings" here
    // would send the reader to a knob that cannot move the number.
    set_cap_env("500");
    const auto from_env = help_with(std::size_t{128});
    CHECK(from_env.find("AGENTTY_MAX_SKILLS") != std::string::npos);
    CHECK(from_env.find("500") != std::string::npos);
    CHECK(from_env.find("settings") == std::string::npos);
    CHECK(from_env.find("128") == std::string::npos);
}

TEST_CASE("settings: the General list has a Skills door that names the gap") {
    // The sibling of the Paste / Prefill / Web Search door tests. The cap text
    // is the whole point of this row, so it is asserted in the two states that
    // a "count the catalog" bug hides in: a library TRUNCATED by the cap, and
    // an installed 0 that means unlimited.
    install_stub_deps();
    EnvCapRestore env;
    InstalledCapRestore cap;

    // items_for returns a vector BY VALUE, so the row has to be copied out of
    // it — a pointer into the temporary dangles the moment the call returns.
    const auto door_row = [](const Model& m) -> std::optional<se::Item> {
        for (auto& i : se::items_for(m, se::Category::General))
            if (i.action == se::Action::OpenSkillsSettings) return i;
        return std::nullopt;
    };

    // (a) 200 on disk, cap 64. `library.skills` holds the 64 the cap let in, so
    // a row built from that vector would read "64 skills · cap 64 · default" —
    // indistinguishable from a library of exactly 64. The count must be the
    // INSTALLED one, and the gap is what makes the cap visible.
    {
        Model m;
        m.ui.library.skills_catalog.cataloged  = 64;
        m.ui.library.skills_catalog.installed  = 200;
        m.ui.library.skills_catalog.cap        = 64;
        m.ui.library.skills_catalog.cap_source = tools::skills::CapSource::Default;
        const auto d = door_row(m);
        REQUIRE(d.has_value());
        CHECK(d->primary == "Skills");
        CHECK(d->hint == "Enter: configure");
        CHECK(se::opens_pane(d->action));
        CHECK(d->secondary.starts_with("200 skills"));
        CHECK(d->secondary.find("cap 64") != std::string::npos);
        CHECK(d->secondary.find("default") != std::string::npos);
    }

    // (b) An installed 0 = unlimited. It resolves to kMaxSkillCount, so the row
    // must say "unlimited" rather than print 4096 as if the user had set it.
    {
        tools::skills::install_cap(std::size_t{0});
        Model m;
        m.ui.library.skills_catalog.cataloged  = 3;
        m.ui.library.skills_catalog.installed  = 3;
        m.ui.library.skills_catalog.cap        = tools::skills::kMaxSkillCount;
        m.ui.library.skills_catalog.cap_source = tools::skills::CapSource::Settings;
        const auto d = door_row(m);
        REQUIRE(d.has_value());
        CHECK(d->secondary.starts_with("3 skills"));
        CHECK(d->secondary.find("unlimited") != std::string::npos);
        CHECK(d->secondary.find("settings") != std::string::npos);
        CHECK(d->secondary.find("4096") == std::string::npos);
        // …and the count above is a TOTAL here: the walk reached the end of
        // the library, so the row must not cry truncation.
        CHECK(d->secondary.find("truncated") == std::string::npos);
    }

    // (b2) The shape the door used to get wrong: a 5000-skill library at the
    // walk's own ceiling. `installed` is cataloged + over_cap, so at cap ==
    // kMaxSkillCount nothing is over_cap and the count is a FLOOR — the row
    // used to read "4096 skills · cap 4096 · default" while the pane it opens
    // reported the walk truncated. The marker comes from the same predicate
    // the pane's incomplete() uses (CatalogStats::walk_truncated), not a
    // hand-rolled `uncounted > 0` here.
    {
        tools::skills::install_cap(std::size_t{0});
        Model m;
        m.ui.library.skills_catalog.cataloged  = tools::skills::kMaxSkillCount;
        m.ui.library.skills_catalog.installed  = tools::skills::kMaxSkillCount;
        m.ui.library.skills_catalog.cap        = tools::skills::kMaxSkillCount;
        m.ui.library.skills_catalog.cap_source = tools::skills::CapSource::Settings;
        m.ui.library.skills_catalog.uncounted  = 1;
        const auto d = door_row(m);
        REQUIRE(d.has_value());
        CHECK(d->secondary.starts_with("4096 skills"));
        CHECK(d->secondary.find("unlimited") != std::string::npos);
        CHECK(d->secondary.find("truncated") != std::string::npos);
        // The two states are independent, and the row says so: nothing was over
        // the cap, so the cap is not the reason and the row must not imply it.
        CHECK(m.ui.library.skills_catalog.skipped() == 0);
        CHECK(!m.ui.library.skills_catalog.capped());
    }

    // (c) A Model with no library loaded yet: zeroed stats must not read as
    // "0 skills · cap 0". The slot is put back to nothing first — block (b)
    // left it on 0, which would answer "unlimited" for a different reason and
    // hide whether the cap fallback works at all.
    {
        tools::skills::install_cap(std::nullopt);
        Model m;
        const auto d = door_row(m);
        REQUIRE(d.has_value());
        CHECK(d->secondary.find("cap 0") == std::string::npos);
        CHECK(d->secondary.find("cap 64") != std::string::npos);
        CHECK(d->secondary.find("default") != std::string::npos);
    }
}

TEST_CASE("threads: typing filters by title, Enter opens the filtered row") {
    install_stub_deps();
    Model m;
    for (const char* t : {"fix login bug", "settings search", "refactor login"}) {
        Thread th;
        th.id = ThreadId{t};
        th.title = t;
        m.d.threads.push_back(th);
    }
    m = app::update(std::move(m), Msg{OpenThreadList{}}).first;
    REQUIRE(m.ui.panel.get<pn::ThreadList>() != nullptr);
    for (char32_t c : std::u32string{U"login"}) m = press(std::move(m), ch(c));
    const auto* p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    CHECK(p->query == "login");
    const auto vis = ui::visible_threads(m.d.threads, p->query);
    REQUIRE(vis.size() == 2);
    // ↓ then ↓ wraps back to the first match.
    m = press(std::move(m), sk(maya::SpecialKey::Down));
    m = press(std::move(m), sk(maya::SpecialKey::Down));
    CHECK(m.ui.panel.get<pn::ThreadList>()->index == 0);
    // Esc clears the filter but stays open.
    m = press(std::move(m), sk(maya::SpecialKey::Escape));
    p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    CHECK(p->query.empty());
}

TEST_CASE("settings search: blank, backspace and paste behave") {
    install_stub_deps();
    Model m = app::update(Model{}, Msg{OpenSettingsList{settings::Category::General}}).first;
    const int hub_rows = static_cast<int>(settings::items_for(m, settings::Category::General).size());
    // A leading space is ignored, so the hub rows stay.
    m = press(std::move(m), ch(U' '));
    CHECK(m.ui.panel.get<pn::SettingsList>()->query.empty());
    // Paste lands in the search, not the composer.
    { auto msg = app::on_paste(m, maya::PasteEvent{"port\n"}); m = app::update(std::move(m), std::move(msg)).first; }
    auto* hub = m.ui.panel.get<pn::SettingsList>();
    REQUIRE(hub != nullptr);
    CHECK(hub->query == "port");
    CHECK(m.ui.composer.text.empty());
    CHECK_FALSE(settings::search(hub->index_rows, hub->query).empty());
    // Backspace to empty returns to the hub on a row you can act on.
    for (int i = 0; i < 4; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    hub = m.ui.panel.get<pn::SettingsList>();
    REQUIRE(hub != nullptr);
    CHECK(hub->query.empty());
    CHECK(hub->index >= 0);
    CHECK(hub->index < hub_rows);
    // No match: Enter does nothing and the hub stays open.
    for (char32_t c : std::u32string{U"zzqqxx"}) m = press(std::move(m), ch(c));
    m = press(std::move(m), sk(maya::SpecialKey::Enter));
    CHECK(m.ui.panel.get<pn::SettingsList>() != nullptr);
}

TEST_CASE("threads: paste goes into the filter") {
    install_stub_deps();
    Model m;
    Thread t;
    t.id = ThreadId{"a"};
    t.title = "alpha";
    m.d.threads.push_back(t);
    m = app::update(std::move(m), Msg{OpenThreadList{}}).first;
    { auto msg = app::on_paste(m, maya::PasteEvent{"alp"}); m = app::update(std::move(m), std::move(msg)).first; }
    REQUIRE(m.ui.panel.get<pn::ThreadList>() != nullptr);
    CHECK(m.ui.panel.get<pn::ThreadList>()->query == "alp");
    CHECK(m.ui.composer.text.empty());
}

namespace {
maya::KeyEvent ctrl(char32_t c) {
    maya::KeyEvent ev{maya::CharKey{c}, {}, {}};
    ev.mods.ctrl = true;
    return ev;
}

// What a key returned for the host to run, through the real key path.
agtest::fx::Store press_fx(Model& m, const maya::KeyEvent& ev) {
    agtest::fx::Store s;
    if (auto msg = app::on_key(m, ev)) {
        auto [next, cmd] = app::update(std::move(m), std::move(*msg));
        m = std::move(next);
        agtest::fx::run(cmd, s);
    }
    return s;
}

Model two_threads_open() {
    Model m;
    for (const char* id : {"p1", "p2"}) {
        Thread th;
        th.id = ThreadId{id};
        th.title = "[Pasted text \xc2\xb7 3 lines \xc2\xb7 99 B]";
        m.d.threads.push_back(th);
    }
    m.d.current.id = ThreadId{"other"};
    return app::update(std::move(m), Msg{OpenThreadList{}}).first;
}
} // namespace

TEST_CASE("threads: ^R renames the focused row, pre-filled") {
    install_stub_deps();
    Model m = two_threads_open();
    m = press(std::move(m), sk(maya::SpecialKey::Down));   // focus p2
    m = press(std::move(m), ctrl(U'r'));
    auto* p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    CHECK(p->renaming == "p2");
    CHECK(p->rename_input == m.d.threads[1].title);

    // Letters edit the draft, not the filter; ^D does nothing mid-edit.
    for (int i = 0; i < 64; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    for (char32_t c : std::u32string{U"auth fix"}) m = press(std::move(m), ch(c));
    CHECK(press_fx(m, ctrl(U'd')).deleted_threads.empty());
    p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    CHECK(p->query.empty());
    CHECK(p->confirm_remove.empty());
    CHECK(p->rename_input == "auth fix");

    const auto fx = press_fx(m, sk(maya::SpecialKey::Enter));
    REQUIRE(fx.renamed_threads.size() == 1);
    CHECK(fx.renamed_threads[0].id.value == "p2");
    CHECK(fx.renamed_threads[0].title == "auth fix");
    CHECK(m.d.threads[1].title == "auth fix");
    CHECK(m.d.threads[0].title != "auth fix");
    p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);             // Enter saved; it did not open the thread
    CHECK(p->renaming.empty());
}

TEST_CASE("threads: a reload read before the rename landed keeps it") {
    install_stub_deps();
    Model m = two_threads_open();
    m = press(std::move(m), ctrl(U'r'));
    for (int i = 0; i < 64; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    for (char32_t c : std::u32string{U"mine"}) m = press(std::move(m), ch(c));
    const auto fx = press_fx(m, sk(maya::SpecialKey::Enter));
    REQUIRE(fx.renamed_threads.size() == 1);
    const ThreadId id = fx.renamed_threads[0].id;
    const auto at = fx.renamed_threads[0].renamed_at;
    CHECK(at > 0);
    auto row = [&](const Model& mm) -> const Thread& {
        return *std::ranges::find(mm.d.threads, id, &Thread::id);
    };
    CHECK(row(m).renamed_at == at);

    // The list comes back from disk with the old title: the writer hasn't
    // stored the rename yet. The newer rename in memory wins.
    std::vector<Thread> from_disk = m.d.threads;
    for (auto& t : from_disk)
        if (t.id == id) { t.title = "[Pasted text \xc2\xb7 3 lines \xc2\xb7 99 B]"; t.renamed_at = 0; }
    m = app::update(std::move(m), Msg{ThreadsLoaded{std::move(from_disk)}}).first;
    CHECK(row(m).title == "mine");

    // A rename from disk that is newer (another agentty) does replace it.
    from_disk = m.d.threads;
    for (auto& t : from_disk)
        if (t.id == id) { t.title = "theirs"; t.renamed_at = at + 10; }
    m = app::update(std::move(m), Msg{ThreadsLoaded{std::move(from_disk)}}).first;
    CHECK(row(m).title == "theirs");
}

TEST_CASE("threads: a generated title names the open thread, cleaned") {
    install_stub_deps();
    Model m;
    m.d.current.id    = ThreadId{"t-auto"};
    m.d.current.title = "[Pasted text \xc2\xb7 3 lines \xc2\xb7 99 B]";
    m.d.threads.push_back(m.d.current);
    m.s.titling = m.d.current.id;

    // Quotes, a trailing period and a line break are stripped.
    agtest::fx::Store fx;
    auto [next, cmd] = app::update(std::move(m),
        Msg{ThreadTitleGenerated{ThreadId{"t-auto"}, "\"Fix the login bug.\"\n"}});
    m = std::move(next);
    agtest::fx::run(cmd, fx);
    CHECK(m.d.current.title == "Fix the login bug");
    CHECK(m.d.current.auto_titled);
    CHECK(m.d.threads[0].title == "Fix the login bug");
    CHECK(m.s.titling.value.empty());
    REQUIRE(fx.saved_threads.size() == 1);
    CHECK(fx.saved_threads[0].title == "Fix the login bug");

    // A failed request (empty title) keeps the name it has, and isn't
    // asked again: a model that can't answer would cost a request a turn.
    m.d.current.title = "kept"; m.d.current.auto_titled = false;
    m = app::update(std::move(m), Msg{ThreadTitleGenerated{ThreadId{"t-auto"}, ""}}).first;
    CHECK(m.d.current.title == "kept");
    CHECK(m.d.current.auto_titled);
    CHECK(app::detail::maybe_auto_title(m).is_none());
}

TEST_CASE("threads: a generated title never replaces a chosen name") {
    install_stub_deps();
    Model m;
    m.d.current.id         = ThreadId{"t-mine"};
    m.d.current.title      = "my name";
    m.d.current.renamed_at = 1'800'000'000;
    m.d.threads.push_back(m.d.current);
    m = app::update(std::move(m),
        Msg{ThreadTitleGenerated{ThreadId{"t-mine"}, "Model title"}}).first;
    CHECK(m.d.current.title == "my name");
    CHECK(m.d.threads[0].title == "my name");

    // Nor one for a thread you switched away from.
    m.d.current.id = ThreadId{"elsewhere"};
    m.d.threads[0].renamed_at = 0;
    m = app::update(std::move(m),
        Msg{ThreadTitleGenerated{ThreadId{"t-mine"}, "Model title"}}).first;
    CHECK(m.d.threads[0].title == "my name");
}

TEST_CASE("threads: a title is asked for once, after the first reply") {
    install_stub_deps();
    Model m;
    m.d.current.id = ThreadId{"t-ask"};
    m.d.current.auto_title_ok = true;   // a thread started since titling
    Message u; u.role = Role::User; u.text = "how do I fix the login bug";
    m.d.current.messages.push_back(u);
    CHECK(app::detail::maybe_auto_title(m).is_none());   // no reply yet

    Message a; a.role = Role::Assistant; a.text = "Check the session cookie.";
    m.d.current.messages.push_back(a);
    CHECK_FALSE(app::detail::maybe_auto_title(m).is_none());
    CHECK(m.s.titling == m.d.current.id);
    CHECK(app::detail::maybe_auto_title(m).is_none());   // already asked

    m.s.titling = {};
    m.d.current.auto_titled = true;
    CHECK(app::detail::maybe_auto_title(m).is_none());   // already titled

    m.d.current.auto_titled = false;
    m.d.current.renamed_at  = 1;
    CHECK(app::detail::maybe_auto_title(m).is_none());   // the user named it

    m.d.current.renamed_at = 0;
    m.d.persisted.auto_title = false;
    CHECK(app::detail::maybe_auto_title(m).is_none());   // turned off
}

TEST_CASE("threads: old threads and forks are never auto-titled") {
    install_stub_deps();
    Model m;
    m.d.current.id = ThreadId{"t-old"};
    Message u; u.role = Role::User; u.text = "an old chat";
    Message a; a.role = Role::Assistant; a.text = "a reply";
    m.d.current.messages = {u, a};
    // Saved before titling existed: no flag, so continuing it keeps its name.
    CHECK(app::detail::maybe_auto_title(m).is_none());

    // A fork: its first User message is the fork note, and it's named after
    // its parent. It starts with the flag off.
    Model f;
    f.d.current.id = ThreadId{"t-fork"};
    f.d.current.title = "Fork: an old chat";
    Message note; note.role = Role::User; note.fork_note = true;
    note.text = "This conversation is a fork of an earlier one";
    f.d.current.messages = {note, a};
    CHECK(app::detail::maybe_auto_title(f).is_none());
}

TEST_CASE("threads: a new thread is eligible, a fresh one from ^N too") {
    install_stub_deps();
    Model m;
    m.d.current.messages.push_back(Message{});
    m = app::update(std::move(m), Msg{NewThread{}}).first;
    CHECK(m.d.current.auto_title_ok);
}

TEST_CASE("threads: clearing a rename goes back to the automatic name") {
    install_stub_deps();
    Model m;
    m.d.current.id = ThreadId{"t-c"};
    m.d.current.title = "my name";
    m.d.current.renamed_at = 1'700'000'000;   // a rename from 2023
    Message u; u.role = Role::User; u.text = "fix the login bug\nand more";
    Message a; a.role = Role::Assistant; a.text = "ok";
    m.d.current.messages = {u, a};
    m.d.threads.push_back(m.d.current);
    m = app::update(std::move(m), Msg{OpenThreadList{}}).first;

    // ^R, empty the draft, Enter.
    m = press(std::move(m), ctrl(U'r'));
    for (int i = 0; i < 64; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    const auto fx = press_fx(m, sk(maya::SpecialKey::Enter));
    REQUIRE(fx.renamed_threads.size() == 1);
    CHECK(fx.renamed_threads[0].name_is_auto);
    CHECK(fx.renamed_threads[0].renamed_at > 1'700'000'000);   // beats the old rename
    CHECK(m.d.current.title == "fix the login bug and more");   // the first-line name
    CHECK_FALSE(m.d.current.user_named());
    // And it gets an auto title after the next reply.
    CHECK_FALSE(app::detail::maybe_auto_title(m).is_none());
}

TEST_CASE("threads: a clear on a thread you never named writes nothing") {
    install_stub_deps();
    Model m = two_threads_open();
    m = press(std::move(m), ctrl(U'r'));
    for (int i = 0; i < 64; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    CHECK(press_fx(m, sk(maya::SpecialKey::Enter)).renamed_threads.empty());
}

TEST_CASE("threads: the title prompt skips the fork note and injected context") {
    install_stub_deps();
    Model m;
    m.d.model_id.value = "test-model";
    Message note; note.role = Role::User; note.fork_note = true; note.text = "fork note";
    Message mine; mine.role = Role::User; mine.text = "the real question";
    Message a; a.role = Role::Assistant; a.text = "an answer";
    m.d.current.messages = {note, mine, a};
    // Not empty: it found a typed message to title from.
    CHECK_FALSE(app::cmd::generate_thread_title(m).is_none());
    Model only_note;
    only_note.d.current.messages = {note, a};
    CHECK(app::cmd::generate_thread_title(only_note).is_none());
}

TEST_CASE("threads: an auto title says so in a toast and in the list") {
    install_stub_deps();
    Model m;
    m.d.current.id = ThreadId{"t-n"};
    m.d.threads.push_back(m.d.current);
    m = app::update(std::move(m),
        Msg{ThreadTitleGenerated{ThreadId{"t-n"}, "Login bug"}}).first;
    CHECK(m.s.status.find("Login bug") != std::string::npos);
    CHECK(m.s.status.find("/rename") != std::string::npos);
}

TEST_CASE("settings: chat names toggles auto titling") {
    install_stub_deps();
    Model m;
    const bool before = m.d.persisted.auto_title;
    m = app::update(std::move(m), Msg{ToggleAutoTitle{}}).first;
    CHECK(m.d.persisted.auto_title != before);
    const auto rows = settings::items_for(m, settings::Category::General);
    CHECK(std::ranges::any_of(rows, [](const auto& r) { return r.primary == "Chat names"; }));
}

TEST_CASE("threads: rename Esc, empty and unchanged write nothing") {
    install_stub_deps();
    Model m = two_threads_open();
    const std::string before = m.d.threads[0].title;

    // Esc cancels the edit and keeps the picker open.
    m = press(std::move(m), ctrl(U'r'));
    m = press(std::move(m), ch(U'x'));
    m = press(std::move(m), sk(maya::SpecialKey::Escape));
    REQUIRE(m.ui.panel.get<pn::ThreadList>() != nullptr);
    CHECK(m.ui.panel.get<pn::ThreadList>()->renaming.empty());
    CHECK(m.d.threads[0].title == before);

    // Enter on the untouched draft is a no-op.
    m = press(std::move(m), ctrl(U'r'));
    CHECK(press_fx(m, sk(maya::SpecialKey::Enter)).renamed_threads.empty());

    // A blank draft on a thread you never named is a no-op (clearing a
    // name there has nothing to clear).
    m = press(std::move(m), ctrl(U'r'));
    for (int i = 0; i < 64; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    m = press(std::move(m), ch(U' '));
    CHECK(press_fx(m, sk(maya::SpecialKey::Enter)).renamed_threads.empty());
    CHECK(m.d.threads[0].title == before);
}

TEST_CASE("threads: rename paste is one line, capped, and renames the open thread") {
    install_stub_deps();
    Model m = two_threads_open();
    m.d.current.id = ThreadId{"p1"};
    m.d.current.title = m.d.threads[0].title;
    m = press(std::move(m), ctrl(U'r'));
    for (int i = 0; i < 64; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    { auto msg = app::on_paste(m, maya::PasteEvent{"one\ntwo"}); m = app::update(std::move(m), std::move(msg)).first; }
    auto* p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    CHECK(p->rename_input == "one two");
    CHECK(p->query.empty());
    CHECK(m.ui.composer.text.empty());

    { auto msg = app::on_paste(m, maya::PasteEvent{std::string(200, 'z')}); m = app::update(std::move(m), std::move(msg)).first; }
    p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    CHECK(p->rename_input.size() == persistence::kTitleMaxBytes);
    m = press(std::move(m), ch(U'q'));   // typing past the cap is refused
    CHECK(m.ui.panel.get<pn::ThreadList>()->rename_input.size() == persistence::kTitleMaxBytes);

    const auto fx = press_fx(m, sk(maya::SpecialKey::Enter));
    REQUIRE(fx.renamed_threads.size() == 1);
    // The open thread is re-saved from m.d.current every turn, so it must
    // carry the new title too or the next save writes the old one back.
    CHECK(m.d.current.title == fx.renamed_threads[0].title);
}

TEST_CASE("threads: rename edits at the caret, and arrows, Home/End and Delete work") {
    install_stub_deps();
    Model m;
    Thread th;
    th.id = ThreadId{"c1"};
    th.title = "caf\xc3\xa9 bug";          // a 2-byte code point mid-title
    m.d.threads.push_back(th);
    m.d.current.id = ThreadId{"other"};
    m = app::update(std::move(m), Msg{OpenThreadList{}}).first;
    m = press(std::move(m), ctrl(U'r'));
    auto draft = [&] { return m.ui.panel.get<pn::ThreadList>()->rename_input; };
    auto caret = [&] { return m.ui.panel.get<pn::ThreadList>()->rename_cursor; };
    CHECK(caret() == static_cast<int>(th.title.size()));   // opens at the end

    // Home, then fix the first letter: Delete forward, type the new one.
    m = press(std::move(m), sk(maya::SpecialKey::Home));
    CHECK(caret() == 0);
    m = press(std::move(m), sk(maya::SpecialKey::Delete));
    m = press(std::move(m), ch(U'C'));
    CHECK(draft() == "Caf\xc3\xa9 bug");
    CHECK(caret() == 1);

    // Right steps over the whole code point, never into the middle of it.
    for (int i = 0; i < 3; ++i) m = press(std::move(m), sk(maya::SpecialKey::Right));
    CHECK(caret() == 5);                     // past "af" and the 2-byte e
    m = press(std::move(m), sk(maya::SpecialKey::Left));
    CHECK(caret() == 3);
    m = press(std::move(m), sk(maya::SpecialKey::Delete));   // removes e-acute whole
    CHECK(draft() == "Caf bug");
    m = press(std::move(m), sk(maya::SpecialKey::Backspace)); // removes 'f'
    CHECK(draft() == "Ca bug");
    CHECK(caret() == 2);

    // Delete at the end, Backspace at the start: nothing to remove.
    m = press(std::move(m), sk(maya::SpecialKey::End));
    m = press(std::move(m), sk(maya::SpecialKey::Delete));
    m = press(std::move(m), sk(maya::SpecialKey::Home));
    m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    CHECK(draft() == "Ca bug");

    // A paste lands at the caret.
    { auto msg = app::on_paste(m, maya::PasteEvent{"[x] "}); m = app::update(std::move(m), std::move(msg)).first; }
    CHECK(draft() == "[x] Ca bug");
    CHECK(caret() == 4);
    // Alt+Left (thread quick-cycle elsewhere) only moves the caret here.
    maya::KeyEvent alt_left{maya::SpecialKey::Left, {}, {}};
    alt_left.mods.alt = true;
    m = press(std::move(m), alt_left);
    CHECK(caret() == 3);
    CHECK(m.ui.panel.get<pn::ThreadList>()->renaming == "c1");
    CHECK(m.d.current.id.value == "other");

    const auto fx = press_fx(m, sk(maya::SpecialKey::Enter));
    REQUIRE(fx.renamed_threads.size() == 1);
    CHECK(fx.renamed_threads[0].title == "[x] Ca bug");
}

TEST_CASE("threads: a capped paste mid-title keeps the text after the caret") {
    install_stub_deps();
    Model m = two_threads_open();
    m = press(std::move(m), ctrl(U'r'));
    m = press(std::move(m), sk(maya::SpecialKey::Home));
    const std::string before = m.ui.panel.get<pn::ThreadList>()->rename_input;
    { auto msg = app::on_paste(m, maya::PasteEvent{std::string(200, 'z')}); m = app::update(std::move(m), std::move(msg)).first; }
    const auto* p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    CHECK(p->rename_input.size() == persistence::kTitleMaxBytes);
    CHECK(p->rename_input.ends_with(before));
    CHECK(p->rename_cursor == static_cast<int>(persistence::kTitleMaxBytes - before.size()));
}

TEST_CASE("threads: opening a renamed thread before the rename lands keeps it") {
    install_stub_deps();
    Model m = two_threads_open();
    m = press(std::move(m), ctrl(U'r'));
    for (int i = 0; i < 64; ++i) m = press(std::move(m), sk(maya::SpecialKey::Backspace));
    for (char32_t c : std::u32string{U"kept"}) m = press(std::move(m), ch(c));
    m = press(std::move(m), sk(maya::SpecialKey::Enter));
    REQUIRE(m.d.threads[0].title == "kept");

    // The disk read raced the writer and still has the old title. A load
    // result only lands while it is the pending one (ThreadListSelect sets
    // that), so stand it up the same way.
    Thread loaded;
    loaded.id = ThreadId{"p1"};
    loaded.title = "[Pasted text \xc2\xb7 3 lines \xc2\xb7 99 B]";
    m.s.loading_thread = loaded.id;
    m.s.thread_loading = true;
    m = app::update(std::move(m), Msg{ThreadLoaded{std::move(loaded)}}).first;
    CHECK(m.d.current.id.value == "p1");
    CHECK(m.d.current.title == "kept");
}

TEST_CASE("settings rows: a cleared Embeddings port takes any number (#97)") {
    // The report: RAG > Embeddings > Port, Backspace to empty, then type a
    // number. Only numbers starting with 1 went in. Through the real pane,
    // real keys, and the render gate: every keystroke must also repaint.
    install_stub_deps();
    Model start;
    start.d.persisted.rag.embed_backend = "ollama";   // has a Port row
    Model m = app::update(std::move(start),
                          Msg{OpenRag{std::string{rag_settings::kFieldPort}}}).first;
    auto* rag = m.ui.panel.get<pn::Rag>();
    REQUIRE(rag != nullptr);
    auto* row = rag->embed.form.focused();
    REQUIRE(row != nullptr);
    REQUIRE(row->id == rag_settings::kFieldPort);

    auto h = app::AgenttyApp::visual_hash(m);
    const auto step = [&](const maya::KeyEvent& ev, const char* what) {
        m = press(std::move(m), ev);
        const auto h2 = app::AgenttyApp::visual_hash(m);
        CHECK_MESSAGE(h2 != h, what << " did not repaint");
        h = h2;
    };
    step(sk(maya::SpecialKey::Enter), "Enter");
    for (int i = 0; i < 5; ++i) step(sk(maya::SpecialKey::Backspace), "Backspace");
    for (char32_t c : std::u32string{U"8080"}) step(ch(c), "digit");
    m = press(std::move(m), sk(maya::SpecialKey::Enter));
    rag = m.ui.panel.get<pn::Rag>();
    REQUIRE(rag != nullptr);
    const auto* port = rag->embed.form.find(rag_settings::kFieldPort);
    REQUIRE(port != nullptr);
    CHECK(form::number_value(std::get<form::field::Number>(port->value)) == 8080);
}

TEST_CASE("settings rows: every Appearance row takes input") {
    // The theme row hands off to a browser (Enter), not arrows.
    exercise("Appearance", Msg{OpenAppearance{}},
             [](Model& m) -> form::Form* {
                 auto* o = m.ui.panel.get<pn::Appearance>();
                 return o ? &o->pane.form : nullptr;
             });
}

TEST_CASE("settings rows: every Sandbox row takes input") {
    // Under bwrap most rows are locked on purpose. Pick claybin the way a
    // user does, then every row it unlocks must take input.
    Model m;
    m.d.persisted.sandbox.backend = sandbox_cfg::LinuxBackend::Claybin;
    m.d.persisted.sandbox.configured = true;
    exercise("Sandbox", Msg{OpenSandbox{}},
             [](Model& m) -> form::Form* {
                 auto* o = m.ui.panel.get<pn::Sandbox>();
                 return o ? &o->pane.form : nullptr;
             }, {}, std::move(m));
}

TEST_CASE("settings rows: every Smart Mode row takes input") {
    exercise("Smart Mode", Msg{OpenSmartMode{}},
             [](Model& m) -> form::Form* {
                 auto* o = m.ui.panel.get<pn::SmartMode>();
                 return o ? &o->form : nullptr;
             });
}

TEST_CASE("settings rows: every RAG row takes input") {
    exercise("RAG", Msg{OpenRag{}},
             [](Model& m) -> form::Form* {
                 auto* o = m.ui.panel.get<pn::Rag>();
                 return o ? &o->embed.form : nullptr;
             });
}

TEST_CASE("settings rows: every Web Search row takes input") {
    exercise("Web Search", Msg{OpenWebSearch{}},
             [](Model& m) -> form::Form* {
                 auto* o = m.ui.panel.get<pn::WebSearch>();
                 return o ? &o->form : nullptr;
             });
}
