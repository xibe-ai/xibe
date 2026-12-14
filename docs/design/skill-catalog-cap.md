# Skill catalog cap as a setting

## Intent

The tier-1 skill catalog is capped at 64 skills (`skills::kMaxSkills`), and the
only way to change that today is `AGENTTY_MAX_SKILLS` in the environment. On
this machine that cap hides most of the library: **194** `SKILL.md` files under
`~/.agentty/skills`, so 130 skills are invisible to the model unless the
variable is exported before every launch. A knob nobody can find in the UI is
not a setting.

## Goals

- The cap is a **persisted setting**, editable in the TUI, applied live.
- `0` means **unlimited** — the honest value for a library nobody wants to trim.
- `AGENTTY_MAX_SKILLS` still wins, exactly like `AGENTTY_TOOL_PROFILE` wins over
  Settings → Tool profile.
- The Skills pane names the knob that is actually in force (setting or env),
  not only the env var.

## Non-goals

- Per-skill enable/disable. That is a different feature (and the Plugins pane's
  shape), not this one.
- Any change to discovery, parsing, trust gating, or on-demand loading.
- A CLI setter. `agentty config skills` stays informational; the setting is the
  source of truth.

## Anti-goals

- A setting that silently disagrees with the environment: both must be visible
  together, with the one in force named.
- A cap that hides skills from the **count**. The panel reports the true total
  today (`over_cap`, `unreadable`, `shadowed`); raising or lowering the cap must
  never change what "how many skills do I have" answers.
- Selling "unlimited" as free. Every listed skill costs its description tokens
  on every turn.

## Approaches

| # | Approach | Trade-off |
|---|----------|-----------|
| **A** | Setting + a `Settings → Skills` form pane with a bounded number row (`0` = unlimited), live-applied | Matches every other setting, no maya change (`field::Number` exists). Cost: new overlay kind + key routing, ~8 files |
| B | Setting only, set through `agentty config skills --max N` | Smallest diff, but invisible in the TUI — the reader still has to know the flag |
| C | A plus `+`/`-` on the Skills pane's "over the cap" line | Best in-context affordance, but the pane is deliberately read-only; it would break that model and its snapshot tests |

**A** was picked. B leaves the discoverability problem unsolved, which is the
reason for the change; C is a follow-up that can be built on top of A later
without rework.

## Design

**1. The setting.** `store::Settings` gains
`std::optional<std::size_t> max_skills` — absent means "default 64", `0` means
unlimited, `8..4096` means a cap. A plain `size_t` cannot express that
three-way state, and "0 = unlimited" and "0 = unset" must not collapse. JSON key
`max_skills`, written only when set, the way `tool_loading` is.

**2. Resolution.** `skills::resolve_catalog_cap()` keeps its single call site
(`skills::all(Io)`) and its shape: env → slot → `kMaxSkills`. The env value
keeps its existing clamp (8..4096, garbage keeps the default); the slot value
`0` resolves to `kMaxSkillCount` (4096), the walk's own ceiling, so "unlimited"
means "everything discoverable" rather than a new magic number.

**3. The live path**, mirroring `tool_loading`:
`skills::install_cap(std::optional<std::size_t>)` stores into a slot;
`skills::seed_cap(Io)` reads settings once at startup, next to
`tool_loading::seed(io)`; a `PublishSkillsCap` cmd installs it; `publish_derived`
(`src/runtime/app/update.cpp`) compares against the last published value and
emits it. A change also emits `cmd::load_library()` so the pane and the slash
list re-read.

**4. The cache needs no new invalidation.** `skills::all` already keys its
result on the cap, because the cap is an input to the result, not just to the
traversal (`src/tool/skills.cpp:729-735`).

**5. The control.** New `ListOpen::Pane::Skills` and a form pane built by
`build_skills_form(const store::Settings&)`: one `field::Number` row, id
`max_skills`, range `0..4096`, help naming the effective value and its source
("unlimited · from settings", "128 · from AGENTTY_MAX_SKILLS", "64 · default").
A General hub door row opens it. The overlay gets its own kind and key routing,
copied from the smallest existing form pane (Paste/Prefill). Committing the edit
saves the record and publishes the cap.

**6. The pane's prose.** `src/runtime/panel/skills.cpp` says "N skills over the
cap of M" and currently points at `AGENTTY_MAX_SKILLS`; it must point at
whichever knob is in force.

**7. Tests.** `skills_engine_test` (slot: unlimited vs capped),
`settings_roundtrip_test` (JSON round-trip, and absent → default),
`settings_default_test` (default is still 64), `skills_panel_test` (the new
hint text), `ui_snapshots` for the new pane, and `no_ui_in_agentty` must stay
green — the pane is Configs, drawn by maya.

**8. Docs.** `docs/website/environment.md` (env still wins),
`docs/website/skills.md` (the cap section), `CHANGELOG.md`.

## What is left to the builder

- The exact help-line wording and the confirmation toast.
- Whether the pane also shows the catalog's token cost on the same row. It
  should, since "unlimited" is the one value whose price is not obvious.
