// skills_settings.cpp — Settings → Skills: the catalog cap.
//
// NOT the read-only skills viewer (that one is `Skills` / `OpenSkills`): this
// is the pane that edits how many skills the model is shown. A pure form pane,
// the same shape as Paste — it holds no config of its own and is rebuilt from
// the Model, and publish_derived tells the discovery pass when the cap moved.

#include "agentty/runtime/app/update/internal.hpp"
#include "agentty/runtime/app/cmd_factory.hpp"
#include "agentty/runtime/app/update.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include <maya/core/overload.hpp>

#include "agentty/runtime/panel/form_keys.hpp"
#include "agentty/tool/skills.hpp"

namespace pn  = agentty::ui::panel;

namespace agentty::app::detail {

using maya::overload;

namespace {

// The user-facing promise: the value IN FORCE and where it came from. Three
// answers, because "which knob do I turn" differs: raise the env var, edit
// this row, or accept the default.
//
// The Settings arm reads `s.max_skills` — the value the PANE holds — and only
// falls back to the process-global slot. It has to: the commit arm rebuilds
// synchronously inside the reducer, but the slot is installed later, by the
// host performing the PublishSkillsCap that publish_derived batches on the
// same Cmd (update.cpp, host.hpp's install_cap). Reading the slot here would
// print the PREVIOUS cap for one frame after every save — "64 · default"
// immediately after the user set 500 — which is exactly the promise this pane
// exists to keep.
//
// The 0-unlimited case still reads `installed_cap()`: compute_cap()
// (tool/skills.cpp) resolves an installed `0` to kMaxSkillCount, so the
// resolved cap alone would print "4096 · from settings" for the one setting
// this pane exists to offer.
[[nodiscard]] std::string effective_cap_help(const tools::skills::ResolvedCap& eff,
                                             const store::Settings& s) {
    using tools::skills::CapSource;
    constexpr char kDot[] = " \xc2\xb7 ";   // · (UTF-8, kept as bytes)
    switch (eff.source) {
        // The env var wins over the setting, so a pending edit changes nothing.
        case CapSource::Env:
            return std::to_string(eff.cap) + kDot + "from AGENTTY_MAX_SKILLS";
        case CapSource::Settings:
        case CapSource::Default:
            break;   // the setting-derived answer below covers both
    }
    const auto pending = s.max_skills ? s.max_skills : tools::skills::installed_cap();
    if (pending) {
        if (*pending == 0)
            return std::string{"0"} + kDot + "unlimited" + kDot + "from settings";
        // Clamped the way compute_cap() clamps, so the number shown is the
        // number in force rather than the number typed.
        const auto cap = std::clamp(*pending, std::size_t{8}, tools::skills::kMaxSkillCount);
        return std::to_string(cap) + kDot + "from settings";
    }
    return std::to_string(eff.cap) + kDot + "default";
}

} // namespace

form::Form skills_settings_form(const store::Settings& s) {
    form::Builder b{" Skills "};
    b.subtitle("how many skills the model is shown \xc2\xb7 0 = all of them");
    b.number("max_skills", "catalog cap",
             static_cast<std::int64_t>(s.max_skills.value_or(tools::skills::kMaxSkills)),
             0, static_cast<std::int64_t>(tools::skills::kMaxSkillCount),
             /*help=*/ effective_cap_help(tools::skills::current_cap(), s));
    return b.build();
}

form::Form skills_form_for_search(const Model& m) {
    return skills_settings_form(m.d.persisted);
}

namespace {

void rebuild(const Model& m, pn::SkillsSettings& o) {
    form::rebuild(o.form, skills_settings_form(m.d.persisted));
}

} // namespace

Cmd skills_settings_update(Model& m, msg::SkillsSettingsMsg sm) {
    return std::visit(overload{
        [&](OpenSkillsSettings& e) -> Cmd {
            pn::SkillsSettings o;
            o.form = skills_settings_form(m.d.persisted);
            (void)form::focus_row(o.form, e.focus);
            m.ui.panel.descend(std::move(o));
            return Cmd::none();
        },
        [&](CloseSkillsSettings) -> Cmd {
            ascend(m);
            return Cmd::none();
        },
        [&](SkillsSettingsPaste& e) -> Cmd {
            if (auto* o = m.ui.panel.get<pn::SkillsSettings>())
                (void)form::paste_into_focused(o->form, e.text);
            return Cmd::none();
        },
        [&](SkillsSettingsKey& e) -> Cmd {
            auto* o = m.ui.panel.get<pn::SkillsSettings>();
            if (!o) return Cmd::none();
            const auto applied = form::keys::apply(o->form, e.action);
            if (applied.close)
                return skills_settings_update(m, msg::SkillsSettingsMsg{CloseSkillsSettings{}});
            // Mid-edit keystrokes must leave the form alone (see web_search.cpp).
            if (applied.settled < 0) return Cmd::none();

            const auto* row = o->form.find("max_skills");
            const auto* n   = row ? std::get_if<form::field::Number>(&row->value) : nullptr;
            if (!n) {
                rebuild(m, *o);
                return Cmd::none();
            }
            // `0` is an ENGAGED value — "unlimited", not "never set". Mapping
            // it to nullopt would silently flip the user back to the default
            // 64, which is the one thing this pane exists to prevent.
            const std::optional<std::size_t> next{
                static_cast<std::size_t>(form::number_value(*n))};
            if (next == m.d.persisted.max_skills) {
                rebuild(m, *o);
                return Cmd::none();
            }
            m.d.persisted.max_skills = next;
            // The viewer's catalog is built with the old cap, so re-read it.
            Cmd out = Cmd::batch(save_record(m), cmd::load_library());
            rebuild(m, *o);
            o->form.dirty = false;   // just saved: don't say "unsaved"
            return out;
        },
    }, sm);
}

} // namespace agentty::app::detail
