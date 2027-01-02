#pragma once
// xibe::modelsdev — background snapshot of the models.dev community
// capability database (https://models.dev/api.json).
//
// models.dev is the open, community-maintained model-metadata DB (used in
// production by OpenCode). Its schema names exactly the fact xibe needs
// for heterogeneous providers: per-model `reasoning` plus
// `reasoning_options: [{type:"effort", values:[...]}]` — the EXACT effort
// enum a model accepts, which varies wildly (full six-tier ladders, binary
// {high,max}, toggle-only, none).
//
// refresh() fetches api.json (24h disk cache under config_dir()), parses it,
// and pushes per-model facts into the catalog registries:
//   set_catalog_reasoning(id, bool)        — reasoning on/off declaration
//   set_catalog_effort_set(id, bitmask)    — the declared effort enum
// Ids are recorded BARE (models.dev keys are provider-scoped; xibe model
// ids are bare wire ids) — both the "provider/model" key and its tail after
// the last '/' are registered so either spelling resolves.
//
// The precedence pipeline in resolved_caps() places these declarations below
// user overrides and below learned-from-rejection facts, above from_id
// inference. So: a brand-new model ships → the community updates models.dev →
// xibe picks it up within a day, no release needed. Failures are silent
// (a metadata refresh must never surface as an error).

#include <stop_token>
#include <string>
#include <string_view>

#include <maya/runtime.hpp>

namespace xibe::modelsdev {

// Load the cached snapshot from disk (if any) into the catalog registries.
// Cheap; call at startup before the first render.
// Registers nothing once `stop` is requested.
void load_cached(const std::stop_token& stop = {});

// Fetch a fresh snapshot if the cache is older than ~24h, then (re)load it.
// Blocking — run on a background worker (Cmd::task). Returns the number of
// models registered (0 on any failure, and once `stop` is requested).
int refresh(const std::stop_token& stop = {});

// Run load_cached() + refresh() on an owned thread after a short delay, so a
// process that exits at once (pipe-EOF smoke test, --version) never starts the
// network call. The thread is joined by join_background_refresh(), which
// main() calls before teardown; a detached thread still inside refresh()'s
// HTTP call while the CRT frees statics is a use-after-free (Windows
// 0xC0000005 on the CI pipe smoke test — same class as the blob-gc fix).
void start_background_refresh(bool no_net = false);
// Cancel and join. Idempotent, no-op if start never ran. Joins: `unlocked`.
void join_background_refresh(const maya::unlocked& cap) noexcept;

} // namespace xibe::modelsdev

namespace xibe { struct CatalogBatch; }
namespace xibe::modelsdev {
// Parse an api.json document into `out` without publishing it. For tests:
// lets the parsed facts be compared without touching the global registries.
// Returns models registered.
int parse_into(std::string_view body, CatalogBatch& out, const std::stop_token& stop = {});
} // namespace xibe::modelsdev
