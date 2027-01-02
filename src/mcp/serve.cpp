// xibe::mcp::serve_stdio — expose xibe's native tools OVER MCP.
//
// The inverse of bridge.cpp. We build one mcp::Server (a table of what we
// answer), register every tool in tools::native_registry() that xibe's
// settings allow (tools::withheld_by_policy) as an MCP tool, and serve it over
// stdio on an rpc::Peer. A registered tool's
// handler round-trips through tool::DynamicDispatch::execute(name, args) — the
// SAME dispatch the agent loop uses — so output budgets, the empty-args guard,
// and crash isolation all apply identically. The result (an ExecResult =
// expected<ToolOutput, ToolError>) is projected onto an mcp::CallToolResult.
//
// Effects → annotations is the reverse of bridge.cpp's effects_for(): a tool
// that neither writes the filesystem nor execs is advertised readOnlyHint:true
// (and not destructive); anything that writes/execs is destructiveHint:true.
// These are HINTS for the client's own UX — xibe's permission policy still
// lives wholly on the consuming side. The schema is the tool's own JSON schema
// decoded straight into mcp::JsonSchema.
//
// The heavy mcp-cpp templates stay confined to this TU (it's part of the
// xibe_mcp object library); the xibe-facing header is mcp-cpp-free.

#include <maya/core/target.hpp>
#include "xibe/mcp/serve.hpp"
#include "xibe/version.hpp"

#include "xibe/tool/tool.hpp"        // DynamicDispatch
#include "xibe/tool/registry.hpp"    // registry(), ToolDef
#include "xibe/tool/effects.hpp"
#include "xibe/domain/profile.hpp"

#include <mcp/mcp.hpp>

#include "xibe/rpc/peer.hpp"
#include "xibe/util/sendable.hpp"   // json is Sendable

#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <stop_token>
#include <string>
#include <vector>

#include <maya/runtime.hpp>

#if MAYA_OS_WINDOWS
#  include <fcntl.h>
#  include <io.h>
#endif


namespace xibe::mcp {

namespace {

using ::mcp::Json;

// Reverse of bridge.cpp's effects_for(): describe a native tool to a remote
// client via MCP annotations. A tool that does not write the filesystem and
// does not exec is read-only (it may still ReadFs / Net — those observe, not
// mutate). Anything with WriteFs or Exec is flagged destructive so a cautious
// client can gate it. idempotentHint/openWorldHint are left unset (unknown).
::mcp::ToolAnnotations annotations_for(tools::EffectSet fx) {
    using tools::Effect;
    ::mcp::ToolAnnotations a;
    const bool mutates = fx.has(Effect::WriteFs) || fx.has(Effect::Exec);
    a.readOnlyHint    = !mutates;
    a.destructiveHint = mutates;
    // A tool that touches the network reaches beyond the local closed world.
    a.openWorldHint   = fx.has(Effect::Net);
    return a;
}

// Project xibe's ExecResult onto an MCP CallToolResult. Success → the
// tool's text as a single content block; if the tool produced a FileChange
// (write/edit), surface its summary as structuredContent so a remote caller
// that wants the diff metadata can read it without it polluting the text the
// model sees. Failure → isError:true with the rendered ToolError as text (the
// spec's convention for tool-level, non-protocol errors).
::mcp::CallToolResult to_call_result(tools::ExecResult&& r) {
    ::mcp::CallToolResult out;
    if (!r) {
        out.isError = true;
        out.content = {::mcp::text(r.error().render())};
        return out;
    }
    out.content = {::mcp::text(r->text.empty() ? std::string{"(no output)"}
                                               : std::move(r->text))};
    if (r->change.has_value()) {
        const auto& c = *r->change;
        out.structuredContent = Json{
            {"path",    c.path},
            {"added",   c.added},
            {"removed", c.removed},
        };
    }
    return out;
}

// Build the mcp::Tool spec (schema + annotations + description) for one ToolDef.
::mcp::Tool spec_for(const tools::ToolDef& def) {
    ::mcp::Tool t;
    t.name        = def.name.value;
    t.description = def.description;
    // The tool's JSON schema decodes straight into mcp::JsonSchema (type is
    // always "object"; properties + required pass through verbatim).
    if (def.input_schema.is_object())
        t.inputSchema = ::mcp::from_json<::mcp::JsonSchema>(def.input_schema);
    t.annotations = annotations_for(def.effects);
    return t;
}

} // namespace

int serve_stdio(const maya::unlocked& cap) {
    ::mcp::Server server(
        ::mcp::Implementation{"xibe", ::xibe::version(),
                              std::string("xibe native tools"),
                              ::mcp::Nothing, ::mcp::Nothing, ::mcp::Nothing});
    server.set_capabilities(::mcp::ServerCapabilities{
        .tools = ::mcp::ToolsCapability{},
    });
    server.set_instructions(
        "xibe's native coding tools served over MCP: file read/edit/write, "
        "shell (bash), code search (grep/glob/find_definition), web fetch/search, "
        "diagnostics, and git. Filesystem tools are sandboxed to the workspace "
        "the xibe process was launched in.");

    // MCP 2026-07-28 stateless core: advertise `server/discover` cacheability.
    // Our tool catalog is static for the process lifetime (built once from
    // tools::registry()), so a modern client may cache the discover result for
    // an hour and skip re-enumerating on reconnect. The discover handler and
    // per-request `_meta` reading come with mcp::Server.
    server.set_discover_cache(::mcp::CacheHint{3'600'000, "public"});

    // Register every native tool xibe's own settings allow. xibe is the
    // parent: a tool switched off for the model (Settings → Web Search) is
    // not offered to another MCP client either — not listed, so not callable
    // through this server. The policy is read once here (env overrides
    // applied), matching the static catalog the discover cache advertises;
    // the dispatch closure still refuses web_search when off, as a backstop.
    // The handler routes through the very same DynamicDispatch the agent loop
    // uses, so behaviour is identical.
    //
    // Lock order: calls are answered on the one worker below, which holds
    // nothing and has an `unlocked` of its own. mcp-cpp's Server invokes the
    // tool closure inside server.handle(c), with a signature it fixes (no
    // capability). So the
    // worker parks a pointer to its capability in this frame-local slot for the
    // duration of handle(), and the closure reads it back: the capability
    // never outlives the call that proved it, and never leaves the thread.
    struct CallScope { const maya::unlocked* cap = nullptr; std::stop_token stop; };
    auto scope = std::make_shared<CallScope>();
    std::size_t n = 0, withheld = 0;
    for (const auto& def : tools::native_registry()) {
        if (tools::withheld_by_policy(def)) { ++withheld; continue; }
        const std::string name = def.name.value;
        server.register_tool(spec_for(def),
            [name, scope](const Json& args) -> ::mcp::CallToolResult {
                if (!scope->cap)
                    return to_call_result(std::unexpected(tools::ToolError::unknown(
                        "tool called outside a request")));
                tools::CallContext ctx;
                ctx.cancel.push_back(scope->stop);
                return to_call_result(
                    tool::DynamicDispatch::execute(*scope->cap, name, args, ctx));
            });
        ++n;
    }

    if (withheld)
        std::fprintf(stderr,
            "xibe: MCP server ready on stdio (%zu tools; %zu withheld by "
            "settings)\n", n, withheld);
    else
        std::fprintf(stderr, "xibe: MCP server ready on stdio (%zu tools)\n", n);

    // Calls are answered one at a time, in arrival order, on a worker of their
    // own. The reader stays free, so a ping is answered and a cancel (or the
    // client going away) reaches a tool while it runs.
    struct Serving {
        std::function<std::string(const maya::unlocked&, std::stop_token, const ::mcp::Call&)> answer;
        std::function<void(const ::mcp::Notification&)> note;
        rpc::Peer* peer = nullptr;   // set before the first frame is read
        // The calls not answered yet, by id (as JSON text), with their stops.
        maya::guarded<std::map<std::string, std::stop_source>> open;
    };
    static Serving serving;   // one server per process; jobs are captureless
    serving.answer = [&server, scope](const maya::unlocked& c, std::stop_token stop,
                                      const ::mcp::Call& call) {
        scope->cap  = std::addressof(c);
        scope->stop = std::move(stop);
        struct Clear { CallScope& s; ~Clear() { s.cap = nullptr; s.stop = {}; } } clear{*scope};
        return server.handle(call);
    };
    serving.note = [&server](const ::mcp::Notification& n) { server.handle(n); };
    maya::pool worker{/*max_workers=*/1};

    rpc::Dispatch d;
    d.on_call = [&worker](const maya::unlocked& c, const ::mcp::Call& call)
        -> ::mcp::Maybe<std::string> {
        if (call.method == ::mcp::to_server::Ping::name)
            return jsonrpc::reply(call.id, Json::object());
        serving.open.with(c, [](auto& open, std::string id) { open.try_emplace(std::move(id)); },
                          ::mcp::to_json(call.id).dump());
        worker.post([](const maya::unlocked& cap, std::stop_token, std::string id,
                       std::string method, Json params) {
            const auto stop = serving.open.with(cap, [](auto& open, std::string k) {
                const auto it = open.find(k);
                return it == open.end() ? std::stop_source{} : it->second;
            }, id);
            const ::mcp::Call call{::mcp::from_json<jsonrpc::Id>(Json::parse(id)),
                                   std::move(method), std::move(params)};
            // Cancelled while it waited: it never starts, and the spec wants no
            // answer to a cancelled request.
            if (!stop.stop_requested()) {
                auto frame = serving.answer(cap, stop.get_token(), call);
                if (!stop.stop_requested()) serving.peer->reply_frame(cap, std::move(frame));
            }
            serving.open.with(cap, [](auto& open, std::string k) { open.erase(k); }, std::move(id));
        }, ::mcp::to_json(call.id).dump(), call.method, call.params);
        return ::mcp::Nothing;
    };
    d.on_notification = [&worker](const maya::unlocked& c, const ::mcp::Notification& note) {
        if (note.method == ::mcp::Cancelled::name) {
            const auto id = note.params.find("requestId");
            if (id == note.params.end()) return;
            auto stop = serving.open.with(c, [](auto& open, std::string k) {
                const auto it = open.find(k);
                return it == open.end() ? std::stop_source{std::nostopstate} : it->second;
            }, id->dump());
            stop.request_stop();
            return;
        }
        // In order with the calls: `initialized` comes before the first tool.
        worker.post([](const maya::unlocked&, std::stop_token, std::string method, Json params) {
            serving.note(::mcp::Notification{std::move(method), std::move(params)});
        }, note.method, note.params);
    };
    std::cout.flush();
#if MAYA_OS_WINDOWS
    // Text mode would turn every '\n' of the framing into "\r\n".
    _setmode(_fileno(stdin),  _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    rpc::Peer peer(rpc::fd_channel(0, 1), std::move(d), "mcp-serve");
    serving.peer = &peer;
    peer.start();
    peer.wait_closed(cap);   // run until stdin closes
    // Nobody is left to answer: stop what runs, drop what waits.
    for (auto& stop : serving.open.with(cap, [](auto& open) {
             std::vector<std::stop_source> all;
             for (auto& [_, s] : open) all.push_back(s);
             return all;
         }))
        stop.request_stop();
    (void)worker.shutdown(cap);
    peer.stop(cap);
    return 0;
}

} // namespace xibe::mcp
