// fork_view.cpp — the fork picker overlay.
//
// Three rows: how proactive RAG behaves in the fork. A fork always starts
// FRESH (near-zero context; the parent transcript is readable on demand),
// so the only choice is RAG behaviour. Enter forks with the highlighted
// row. Own TU, matching rag_settings_view.

#include "xibe/runtime/view/panels.hpp"
#include "panels_common.hpp"   // kPanel* widths, panel_viewport_h

#include "xibe/runtime/view/helpers.hpp"
#include "xibe/runtime/view/hints.hpp"   // key_hints
#include "xibe/runtime/view/palette.hpp"
#include "xibe/runtime/panel/fork.hpp"

#include <maya/widget/xibe/panel.hpp>

#include <string>
#include "xibe/runtime/view/look.hpp"
#include <maya/widget/xibe/rows.hpp>

namespace pn = xibe::ui::panel;

namespace xibe::ui {

namespace fp = xibe::fork_panel;

namespace {

struct RowSpec { const char* label; const char* help; };

// Labels keyed BY CHOICE, not by position. A positional table has to be
// kept in the same order as the enum by hand; a total switch cannot drift,
// and adding a Choice makes the compiler demand its label.
[[nodiscard]] constexpr RowSpec row_spec(fp::Choice c) noexcept {
    switch (c) {
        case fp::Choice::RagPerTurn:
            return {"RAG per turn",   "fresh thread · retrieve context before every turn"};
        case fp::Choice::FirstTurnRag:
            return {"First-turn RAG", "fresh thread · retrieve once, up front"};
        case fp::Choice::RagOff:
            return {"RAG off",        "fresh thread · no retrieval"};
    }
    return {"RAG off", "fresh thread · no retrieval"};
}

} // namespace

Element fork_panel(const Model& m) {
    const auto* o = m.ui.panel.get<pn::Fork>();
    if (!o) return maya::Panel::empty();

    Panel::Config cfg;
    cfg.title      = " Fork thread ";
    cfg.accent     = info;
    cfg.min_width  = panel_detail::kPanelStandard;
    // Height is CONTENT-sized, not the shared viewport: this is a fixed,
    // four-choice menu with nothing to scroll, so clamping it to a scrollable
    // list's height would leave dead rows under the last choice.
    cfg.viewport_h = fp::kChoiceCount + 2;
    cfg.scroll     = nullptr;
    cfg.selected   = static_cast<int>(o->choice);

    // Walk the enumeration the cursor moves through — one list, no parallel
    // table to keep in order.
    for (const fp::Choice c : fp::kChoices) {
        const RowSpec spec = row_spec(c);
        Panel::Item row;
        row.leading       = spec.label;
        row.leading_style = fg_of(fg);
        row.trailing      = spec.help;
        row.trailing_style = fg_dim(muted);
        panel_detail::clip_description(row);
        cfg.items.push_back(std::move(row));
    }

    cfg.footer.push_back(ui::pane::Gap{});
    cfg.footer.push_back(ui::pane::Help{"A fork starts FRESH (near-zero context) · the old transcript is "
        "readable on demand."});
    // The shared key_hints idiom, not a hand-built run: this one spelled its
    // own spacing and could not shed keys under width pressure, so on a
    // narrow pane it overflowed instead of dropping the least important hint
    // like every other panel's footer does.
    cfg.footer.push_back(key_hints({
        {ui::mark::updown, "choose", 5},   // ↑↓
        {"Enter", "fork", 4},
        {"Esc", "close", 3},
    }));

    return Panel{std::move(cfg)}.build();
}

} // namespace xibe::ui
