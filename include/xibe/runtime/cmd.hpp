#pragma once
// xibe::Cmd — the effect row, declared once.
//
// jaal puts a program's effects IN ITS TYPE (D2): `Cmd<Msg, a, b, c>` says
// which effects this program may return, and a host must handle every one
// of them or the program won't compile against it. That is the property
// that makes the ACP host tractable — the compiler lists what it still owes
// instead of us finding out at runtime.
//
// So the row lives here, in one place, and everything else says `Cmd`.
//
// Three groups:
//
//   jaal core     quit, send, after, task, now, random — always available,
//                 no need to name them (D6: the core row is always in).
//   maya terminal set_title, commit_scrollback, write_clipboard, suspend,
//                 ... — things only a TERMINAL can do. A non-terminal host
//                 (ACP) will not serve these, which is exactly why they are
//                 listed: the compiler will say so.
//   xibe's own save_settings, save_thread, ... — things only THIS app
//                 does. Added as the Deps seam is dismantled (step 7 in
//                 docs/design/jaal-rewrite.md).

#include <maya/runtime.hpp>
#include <maya/host/effects.hpp>
#include <maya/host/sources.hpp>   // maya::KeyEvent / PasteEvent / ...

#include <string>
#include <string_view>

#include "xibe/domain/conversation.hpp"   // ImageContent
#include "xibe/domain/id.hpp"
#include "xibe/domain/ui_prefs.hpp"   // Scrollback: whether a content swap replays
#include "xibe/util/sendable.hpp"       // Id<Tag>, fs::path, EffectSet
#include "xibe/util/io.hpp"
#include "xibe/io/http.hpp"               // http::CancelTokenPtr
#include "xibe/provider/selection.hpp"    // provider::Selection
#include "xibe/runtime/msg.hpp"
#include "xibe/runtime/store_fx.hpp"   // save_thread, write_file, …

// ── xibe's value types, as jaal sees them ──────────────────────────────
// Id<Tag>, fs::path and EffectSet are opted in by util/sendable.hpp, which
// any guarded value can include. The ones below need heavier headers, so
// they live with the Msg tree that carries them.

// LazyBytes and ImageContent are opted in next to ImageContent
// (domain/conversation.hpp), so the io layer can queue them too.


// http::CancelTokenPtr is opted in next to the type (io/http.hpp).

// provider::Selection is opted in next to its definition (selection.hpp).

// ── the message tree, as jaal routes it ───────────────────────────────
// Msg is a variant of 24 DOMAIN variants, not one flat list of leaves.
// xibe grouped
// them because a flat Msg pinned sizeof(Msg) to the heaviest leaf and cost
// ~19 s to rebuild after touching one. jaal's D36 is that shape, measured on
// this app: one domain TU rebuilds in 1.19 s, the loop TU went 6.9 s -> 1.77 s.
//
// jaal descends the tree on its own, so by default it wants an update() for
// every LEAF and says so, one diagnostic per missing case with the path it
// took (Msg -> AppearanceMsg -> AppearanceThemeCommit). We don't want that:
// each domain has ONE reducer that takes the whole domain variant and visits
// it itself, in its own TU. That is what handled_as_group declares.
//
// It opts in BY NAME rather than being inferred, and D36 explains why: a
// catch-all `template <class M> update(Model&, M)` matches a group type as
// happily as a leaf, so inferring it would let a catch-all silently claim
// every domain and switch off the exhaustiveness check underneath. Naming
// each one keeps the check on for every leaf we HAVEN'T grouped.
#define XIBE_MSG_GROUP(T) \
    template <> inline constexpr bool maya::handled_as_group<::xibe::msg::T> = true;

XIBE_MSG_GROUP(ComposerMsg)
XIBE_MSG_GROUP(StreamMsg)
XIBE_MSG_GROUP(ToolMsg)
XIBE_MSG_GROUP(ToolOutputMsg)
XIBE_MSG_GROUP(ProvidersMsg)
XIBE_MSG_GROUP(ModelsMsg)
XIBE_MSG_GROUP(ThreadListMsg)
XIBE_MSG_GROUP(PaletteMsg)
XIBE_MSG_GROUP(MentionMsg)
XIBE_MSG_GROUP(SymbolMsg)
XIBE_MSG_GROUP(CodeBlockMsg)
XIBE_MSG_GROUP(CheckpointMsg)
XIBE_MSG_GROUP(RagMsg)
XIBE_MSG_GROUP(StatsMsg)
XIBE_MSG_GROUP(SettingsListMsg)
XIBE_MSG_GROUP(ForkMsg)
XIBE_MSG_GROUP(TodoMsg)
XIBE_MSG_GROUP(AgentsMsg)
XIBE_MSG_GROUP(LoginMsg)
XIBE_MSG_GROUP(DiffReviewMsg)
XIBE_MSG_GROUP(SmartModeMsg)
XIBE_MSG_GROUP(WebSearchMsg)
XIBE_MSG_GROUP(PasteSettingsMsg)
XIBE_MSG_GROUP(SkillsSettingsMsg)
XIBE_MSG_GROUP(PrefillMsg)
XIBE_MSG_GROUP(PluginEditMsg)
XIBE_MSG_GROUP(AppearanceMsg)
XIBE_MSG_GROUP(SandboxMsg)
XIBE_MSG_GROUP(MetaMsg)

#undef XIBE_MSG_GROUP

// Every top-level domain must be a declared group. A missed one still
// compiles (jaal descends and each leaf converts back up to the domain
// handler), which is how SandboxMsg went unregistered unnoticed.
namespace xibe::msg_groups {
template <class V> struct all_domains_grouped;
template <class... Ds> struct all_domains_grouped<std::variant<Ds...>> {
    static constexpr bool value = (maya::handled_as_group<Ds> && ...);
};
static_assert(all_domains_grouped<::xibe::MsgBase>::value,
              "a Msg domain is missing its XIBE_MSG_GROUP line above");
} // namespace xibe::msg_groups

namespace xibe {

/// Every effect an xibe reducer may return.
///
/// Add to this row when you add an effect; the host that can't run it stops
/// compiling, with `require_host_for` naming the effect and the program.
using Cmd = maya::Cmd<Msg,
    // ── maya's terminal effects ──────────────────────────────────
    maya::commit_scrollback,   // hand inline rows to the terminal's scrollback
    maya::commit_overflow,     // the same, for every row already scrolled off
    maya::write_clipboard,     // OSC 52 write
    maya::query_clipboard,     // OSC 52 read; reply arrives as a paste
    maya::emit_host_sequence,  // a formed control sequence (editor hooks)
    maya::reset_inline,        // drop the inline frame, start fresh below it
    maya::force_redraw,        // repaint from scratch
    maya::set_mouse,           // mouse reporting on/off
    maya::suspend,             // hand the tty to a child (editor, pager)
    // ── xibe's own: persistence ───────────────────────────────
    // These were calls through the Deps seam, which made every reducer that
    // saved impure. As effects they are values the reducer returns and the
    // host runs — see runtime/store_fx.hpp.
    save_thread,
    delete_thread,
    rename_thread,
    write_file,
    remove_git_files,
    save_settings,
    // ── xibe's own: publishing Model-derived state to worker threads ──
    // Returned by the dispatch seam, never by a reducer — see Model::
    // published_subagent for why syncing isn't a step a reducer performs.
    publish_subagent,
    publish_selection,
    publish_web_search_policy,
    publish_paste_config,
    publish_tool_loading,
    publish_skills_cap,
    publish_questions,
    // ── xibe's own: credentials ───────────────────────────────
    install_auth,
    save_credentials,
    save_codex_credentials,
    load_auth_view,
    account_op
>;

/// xibe's subscriptions: only jaal's core sources (every, stream).
/// Terminal input isn't a subscription any more (jaal D43); it arrives
/// through XibeApp::on(model, event), see app/program.hpp.
using Sub = maya::Sub<Msg>;

// ── spelling the terminal effects ──────────────────────────────────────
// jaal builds an effect by handing its PAYLOAD to the Cmd: `Cmd(SetTitle{s})`.
// That reads fine at one call site and poorly at forty, and the old runtime
// spelled these as named factories (`Cmd<Msg>::write_clipboard(s)`), so keep
// the names. They're free — each is one constructor call.
//
// These live in xibe::app::cmd, the same namespace as the app's own effect
// factories (runtime/app/cmd_factory.hpp): a reducer says `cmd::run_tool(...)`
// and `cmd::write_clipboard(...)` without caring which side of the seam an
// effect comes from. That is the point of a row — the program lists what it
// needs and the host's and the app's own effects sit together.
namespace app::cmd {

[[nodiscard]] inline Cmd write_clipboard(std::string text) {
    return Cmd(maya::WriteClipboard{std::move(text)});
}
[[nodiscard]] inline Cmd query_clipboard(maya::ClipboardDialect d = maya::ClipboardDialect::automatic) {
    return Cmd(maya::QueryClipboard{d});
}
[[nodiscard]] inline Cmd emit_osc(int code, std::string_view payload) {
    return Cmd(maya::osc(code, payload));
}
[[nodiscard]] inline Cmd emit_host_sequence(std::string seq) {
    return Cmd(maya::EmitHostSequence{std::move(seq)});
}
// Wipe the inline region and REPRINT the thread's history above the new
// frame at the current width: for a rewrap, after a width change left rows
// laid out at the old one.
[[nodiscard]] inline Cmd reset_inline() {
    return Cmd(maya::ResetInline{.replay_history = true});
}
// Wipe the inline region for a CONTENT SWAP (thread switch, new thread,
// fork, rewind). Whether history is reprinted above it is Appearance ›
// Scrollback's call: Auto (the default) reprints nothing -- the rehydrated
// live canvas already shows the newest screens, and replaying a long thread
// to the terminal's own length (tmux: 100k rows) wrote ~14 MB, 3+ s, on
// every switch. An explicit level (1k / 5k / 20k / whole thread) is the
// user asking for that much scroll-up on open, and gets it.
[[nodiscard]] inline Cmd swap_content_inline(ui_prefs::Scrollback level) {
    return Cmd(maya::ResetInline{.replay_history = level != ui_prefs::Scrollback::Auto});
}
// What has scrolled off the top stays as it is: for content that replaces the
// frame, whose own first rows would otherwise be taken for those and skipped.
[[nodiscard]] inline Cmd commit_overflow() {
    return Cmd(maya::CommitOverflow{});
}
[[nodiscard]] inline Cmd force_redraw() {
    return Cmd(maya::ForceRedraw{});
}
[[nodiscard]] inline Cmd set_mouse(bool on) {
    return Cmd(maya::SetMouse{on});
}

/// Commit a harvested scrollback debt; nothing to do when it's empty.
/// The typed ScrollbackDebt is the point — only maya's ledger can mint one,
/// so a reducer can't commit a row count that drifts from the wire.
[[nodiscard]] inline Cmd commit_scrollback(maya::ScrollbackDebt debt) {
    return maya::commit_from<Cmd>(debt);
}

// ── effects that do IO ──────────────────────────────────────────────────────────
// A task whose body gets an Io: body(Io, Sink<Msg>, stop_token, args...),
// or, when it takes locks, body(Io, const maya::unlocked&, Sink<Msg>,
// stop_token, args...). Same rules as Cmd::task (captureless, Sendable
// args). This is how a reducer asks for IO: it returns the task, and the
// worker gets the Io -- and, because a worker thread starts holding no lock,
// the `unlocked` capability that lets it take locks in rank order. The
// reducer itself never gets either.
namespace io_detail {
template <class Body, class... Args>
concept IoCapBody =
    std::is_convertible_v<Body, void (*)(Io, const maya::unlocked&, maya::Sink<Msg>,
                                         std::stop_token, Args...)>;
template <class Body, class... Args>
concept IoPlainBody =
    std::is_convertible_v<Body, void (*)(Io, maya::Sink<Msg>, std::stop_token, Args...)>;

// The task body jaal runs: a captureless lambda (so it converts to a function
// pointer, which is jaal's task contract), taking the fresh worker thread's
// `unlocked` first (core/fx.hpp). It adds the Io, and forwards the capability
// to bodies that take locks.
template <class Body, class... Args>
inline constexpr auto run_io = [](const maya::unlocked& cap, maya::Sink<Msg> out,
                                  std::stop_token st, Args... args) {
    if constexpr (IoCapBody<Body, Args...>)
        Body{}(IoAccess::grant(), cap, std::move(out), std::move(st), std::move(args)...);
    else
        Body{}(IoAccess::grant(), std::move(out), std::move(st), std::move(args)...);
};
template <class Body, class... Args>
concept IoBody = IoCapBody<Body, Args...> || IoPlainBody<Body, Args...>;
}  // namespace io_detail

template <class Body, class... Args>
    requires io_detail::IoBody<Body, Args...>
[[nodiscard]] Cmd io_task(Body, Args... args) {
    return Cmd::task(io_detail::run_io<Body, Args...>, std::move(args)...);
}

/// io_task on a thread of its own, for work that may never return.
template <class Body, class... Args>
    requires io_detail::IoBody<Body, Args...>
[[nodiscard]] Cmd io_task_isolated(Body, Args... args) {
    return Cmd::task_isolated(io_detail::run_io<Body, Args...>, std::move(args)...);
}

/// A Sub::stream whose body gets an Io: body(Io, Sink<Msg>, stop_token, args...).
template <class Body, class... Args>
    requires io_detail::IoBody<Body, Args...>
[[nodiscard]] Sub io_stream(std::string key, Body, Args... args) {
    return Sub::stream(std::move(key), io_detail::run_io<Body, Args...>, std::move(args)...);
}

}  // namespace app::cmd

}  // namespace xibe
