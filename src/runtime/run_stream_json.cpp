// xibe run --output-format json|stream-json: Claude Code's headless shapes.
// See include/xibe/runtime/run_stream_json.hpp.

#include "xibe/util/json_get.hpp"
#include "xibe/runtime/run_stream_json.hpp"

#include <algorithm>

namespace xibe::run_cli {

using json = nlohmann::json;
using Status = tools::OneShotResult::Status;

std::optional<OutputFormat> parse_output_format(std::string_view s) {
    if (s == "text")        return OutputFormat::Text;
    if (s == "json")        return OutputFormat::Json;
    if (s == "stream-json") return OutputFormat::StreamJson;
    return std::nullopt;
}

json init_event(const tools::OneShotInit& ini, const InitContext& ctx) {
    json mcp = json::array();
    for (const auto& m : ctx.mcp_servers) mcp.push_back({{"name", m.name}, {"status", m.status}});
    return {
        {"type",           "system"},
        {"subtype",        "init"},
        {"session_id",     ini.session_id},
        {"cwd",            ctx.cwd},
        {"model",          ini.model},
        {"tools",          ini.tools},
        {"mcp_servers",    std::move(mcp)},
        {"permissionMode", ctx.permission_mode},
        {"apiKeySource",   "none"},
    };
}

namespace {

json block_json(const tools::OneShotBlock& b) {
    using K = tools::OneShotBlock::Kind;
    switch (b.kind) {
        case K::Thinking: return {{"type", "thinking"}, {"thinking", b.text}};
        case K::Text:     return {{"type", "text"}, {"text", b.text}};
        case K::ToolUse:
            return {{"type", "tool_use"}, {"id", b.id}, {"name", b.name},
                    {"input", b.input.is_object() ? b.input : json::object()}};
    }
    return {{"type", "text"}, {"text", b.text}};
}

}  // namespace

json assistant_event(std::string_view session_id, const tools::OneShotAssistant& a) {
    json content = json::array();
    for (const auto& b : a.content) content.push_back(block_json(b));
    return {
        {"type",       "assistant"},
        {"session_id", session_id},
        {"message", {
            {"id",            a.id},
            {"type",          "message"},
            {"role",          "assistant"},
            {"model",         a.model},
            {"content",       std::move(content)},
            {"stop_reason",   a.stop_reason.empty() ? json(nullptr) : json(a.stop_reason)},
            {"stop_sequence", nullptr},
            {"usage", {
                {"input_tokens",                a.input_tokens},
                {"output_tokens",               a.output_tokens},
                {"cache_creation_input_tokens", a.cache_creation_input_tokens},
                {"cache_read_input_tokens",     a.cache_read_input_tokens},
            }},
        }},
        {"parent_tool_use_id", nullptr},
    };
}

json tool_result_event(std::string_view session_id, const tools::OneShotToolResult& t) {
    return {
        {"type",       "user"},
        {"session_id", session_id},
        {"message", {
            {"role", "user"},
            {"content", json::array({{
                {"type",        "tool_result"},
                {"tool_use_id", t.tool_use_id},
                {"content",     t.content},
                {"is_error",    t.is_error},
            }})},
        }},
        {"parent_tool_use_id", nullptr},
    };
}

json result_event(const tools::OneShotResult& r) {
    const char* subtype = r.ok()                         ? "success"
                        : r.status == Status::TurnLimit  ? "error_max_turns"
                                                         : "error_during_execution";
    // xibe counts cache reads and writes inside input_tokens; Claude's usage
    // reports the uncached part alone, next to the two cache counts.
    const long long fresh_in = std::max(0LL, r.input_tokens - r.cache_read_tokens
                                                 - r.cache_creation_tokens);
    json j = {
        {"type",            "result"},
        {"subtype",         subtype},
        {"is_error",        !r.ok()},
        {"duration_ms",     r.duration_ms},
        {"duration_api_ms", r.api_ms},
        {"num_turns",       r.turns},
        {"result",          r.text},
        {"session_id",      r.session_id},
        // xibe keeps no price list; 0 says "not tracked", never a guess.
        {"total_cost_usd",  0.0},
        {"usage", {
            {"input_tokens",                fresh_in},
            {"output_tokens",               r.output_tokens},
            {"cache_creation_input_tokens", r.cache_creation_tokens},
            {"cache_read_input_tokens",     r.cache_read_tokens},
        }},
        {"permission_denials", json::array()},
    };
    if (!r.model.empty())
        j["modelUsage"] = {{r.model, {
            {"inputTokens",              fresh_in},
            {"outputTokens",             r.output_tokens},
            {"cacheReadInputTokens",     r.cache_read_tokens},
            {"cacheCreationInputTokens", r.cache_creation_tokens},
            {"costUSD",                  0.0},
            {"contextWindow",            r.context_window},
        }}};
    else
        j["modelUsage"] = json::object();
    if (!r.ok()) j["errors"] = json::array({r.error});
    return j;
}

std::string to_line(const json& j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::optional<std::string> prompt_from_stream_json(std::string_view input) {
    std::string out;
    auto append = [&](std::string_view s) {
        if (s.empty()) return;
        if (!out.empty()) out += "\n\n";
        out += s;
    };
    while (!input.empty()) {
        const auto nl = input.find('\n');
        std::string_view line = input.substr(0, nl);
        input.remove_prefix(nl == std::string_view::npos ? input.size() : nl + 1);
        if (line.find_first_not_of(" \t\r") == std::string_view::npos) continue;
        json j = json::parse(line, nullptr, /*allow_exceptions=*/false);
        if (j.is_discarded()) return std::nullopt;
        if (!j.is_object() || util::json_or(j, "type", std::string{}) != "user") continue;
        const auto msg = j.find("message");
        if (msg == j.end() || !msg->is_object()) continue;
        const auto content = msg->find("content");
        if (content == msg->end()) continue;
        if (content->is_string()) {
            append(content->get_ref<const std::string&>());
        } else if (content->is_array()) {
            for (const auto& part : *content)
                if (part.is_object() && util::json_or(part, "type", std::string{}) == "text"
                    && part.contains("text") && part["text"].is_string())
                    append(part["text"].get_ref<const std::string&>());
        }
    }
    return out;
}

}  // namespace xibe::run_cli
