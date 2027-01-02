#pragma once
// xibe::provider::wire — superseded-read collapse.
//
// A read-heavy coding loop reads the same files repeatedly: read foo.cpp,
// edit it, read it again; or re-read the same slice after a detour. Every
// earlier read whose bytes a LATER turn re-served or invalidated carries a
// stale full-fidelity body on the wire that the model no longer needs — it
// already has fresher state from the newer turn. Age-fading
// (wire::cap_tool_result_aged) eventually shrinks it, but only after
// kFullResultWindow turns; until then a 60 KiB read replays in full every
// turn. Collapsing those stale reads to a one-line pointer IMMEDIATELY is the
// single largest token reclaim in real coding sessions.
//
// "Stale" is the whole game, and it is narrower than "same path": a later
// read of a DIFFERENT slice does not carry the earlier slice's lines, so it
// cannot stand in for it. See the span logic below.
//
// This lives in its own header (not wire.hpp, which is deliberately
// dependency-light framing) because it needs the domain types. All four
// transports (Anthropic, OpenAI-compat, ChatGPT/Codex, Ollama) share it so
// the policy \u2014 like the fade policy \u2014 exists once.

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "xibe/domain/conversation.hpp"
#include "xibe/provider/wire.hpp"   // cap_tool_result_aged

namespace xibe::provider::wire {

// The deterministic pointer a superseded read collapses to. FIXED text (no
// byte counts / positions) so a given superseded read always serialises
// identically — the prompt cache never churns on it.
//
// It is used for exactly ONE case: a later read of the same path carried
// every line this one held. So it can say that and nothing vaguer. (It used to
// also stand in for "the file was edited since", which sent the model hunting
// for a later read that did not exist.)
inline constexpr std::string_view kSupersededReadPointer =
    "(this read's content was dropped to save context: a later read of the "
    "same file in this conversation carries all of these lines.)";

// The one-line banner prefixed to a read whose file a LATER edit/write/move
// changed. The body is kept (age-fading still shrinks it in time): the edit's
// result is a diff, not the file, so the pre-edit read is often the only copy
// of the lines the edit didn't touch. Dropping it, as this layer used to, left
// the model blind to the rest of the file. Fixed text, so no cache churn.
inline constexpr std::string_view kStaleReadBanner =
    "[stale: this file was changed by a later tool call; the lines below are "
    "from BEFORE that change. Line numbers may have shifted — re-read before "
    "editing near the changed region.]\n";

// The file path a tool call targets, if any. Empty for non-file tools.
// read/edit/write/remove/move all carry the target in `path` (or an alias).
//
// Normalised to one absolute spelling, because the collapse compares paths as
// strings: without it a later `edit` on "/abs/src/x.cpp" does not supersede an
// earlier `read` of "src/x.cpp", and the wire keeps serving pre-edit bytes as
// if they were current.
[[nodiscard]] inline std::string tool_target_path(const ToolUse& tc) {
    if (!tc.args.is_object()) return {};
    for (const char* key : {"path", "file_path", "filepath", "filename"}) {
        auto it = tc.args.find(key);
        if (it == tc.args.end() || !it->is_string()) continue;
        std::string p = it->template get<std::string>();
        if (p.empty()) continue;
        std::filesystem::path fp{p};
        if (fp.is_relative()) {
            static const std::filesystem::path cwd = [] {
                std::error_code ec;
                auto c = std::filesystem::current_path(ec);
                return ec ? std::filesystem::path{} : c;
            }();
            if (!cwd.empty()) fp = cwd / fp;
        }
        return fp.lexically_normal().generic_string();
    }
    return {};
}

// ── what a read result actually put on the wire ──────────────────────────
//
// The collapse used to key on the PATH alone, which quietly assumed every
// read of a file is a substitute for every other read of it. It is not: a
// window read carries one slice, and `read` is explicitly built for paging a
// big file slice by slice. So reading a second region erased the first, and
// the model got a pointer to a result that never held those lines. That is
// unrecoverable mid-turn — it reads as "the read tool is broken" and the model
// either re-reads in a loop or falls back to `cat`. Measured over 40 recent
// threads: 121 of 3323 reads came back as a pointer this way.
//
// So a read is collapsed only when a later read's span CONTAINS it.

inline constexpr int kWholeFile = std::numeric_limits<int>::max();

// A 1-based inclusive line span. `known == false` means "can't tell": such a
// result neither supersedes nor is superseded by another read, because a
// missed collapse only costs tokens while a wrong one costs the bytes.
struct ReadSpan {
    bool known = false;
    int  lo    = 1;
    int  hi    = 0;
};

[[nodiscard]] inline bool covers(const ReadSpan& outer, const ReadSpan& inner) noexcept {
    return outer.known && inner.known
        && outer.lo <= inner.lo && outer.hi >= inner.hi;
}

// Ground truth, read off the body. `read` prints a `[showing lines A-B of N]`
// footer whenever it withheld anything, so its ABSENCE means the whole file
// is in this result.
//
// nullopt  = the body says nothing either way, ask the args.
// unknown  = the body says it carries no line range at all (an outline, or a
//            past-the-end offset) — nothing to compare, stop here.
[[nodiscard]] inline std::optional<ReadSpan>
read_span_from_output(std::string_view out) {
    constexpr auto npos = std::string_view::npos;
    // An outline is a symbol index, not file content: it cannot stand in for
    // any line range, not even the one it was asked for.
    if (out.find("# Outline of ") != npos) return ReadSpan{};
    if (out.find("is past the end of the file") != npos) return ReadSpan{};

    constexpr std::string_view kTag = "[showing lines ";
    const auto at = out.rfind(kTag);
    if (at == npos) {
        if (out.empty()) return ReadSpan{};
        return ReadSpan{true, 1, kWholeFile};
    }
    const char* p = out.data() + at + kTag.size();
    const char* e = out.data() + out.size();
    int lo = 0;
    const auto r1 = std::from_chars(p, e, lo);
    if (r1.ec != std::errc{} || r1.ptr == e || *r1.ptr != '-') return std::nullopt;
    int hi = 0;
    const auto r2 = std::from_chars(r1.ptr + 1, e, hi);
    if (r2.ec != std::errc{} || hi < lo) return std::nullopt;
    return ReadSpan{true, lo, hi};
}

// Fallback for a body we can't read (a thread saved by an older build, a
// reworded footer). Mirrors parse_read_args in mcp-cpp's fs.cpp. If that
// drifts, this only gets more conservative — the body parse above is what
// runs on a current build.
[[nodiscard]] inline ReadSpan read_span_from_args(const nlohmann::json& args) {
    if (!args.is_object()) return {};
    if (auto it = args.find("symbol");
        it != args.end() && it->is_string() && !it->template get<std::string>().empty())
        return {};   // a symbol's lines aren't knowable from the args

    auto num = [&](std::initializer_list<const char*> keys) -> std::optional<int> {
        for (const char* k : keys) {
            auto it = args.find(k);
            if (it != args.end() && it->is_number_integer())
                return it->template get<int>();
        }
        return std::nullopt;
    };
    const auto off = num({"offset", "start_line", "start", "from_line"});
    const auto lim = num({"limit", "num_lines", "max_lines", "count"});
    const auto end = num({"end_line", "to_line", "endLine"});

    if (off && *off < 0) return {};   // tail read: no absolute span
    const int lo = (off && *off > 0) ? *off : 1;
    if (end && *end >= lo) return ReadSpan{true, lo, *end};
    if (lim && *lim > 0)   return ReadSpan{true, lo, lo + *lim - 1};
    // No end: a start-anchored read gets a focused window, a bare read(path)
    // gets the whole-file default.
    if (off) return ReadSpan{true, lo, lo + 249};
    return ReadSpan{true, 1, 2000};
}

[[nodiscard]] inline ReadSpan read_span(const ToolUse& tc) {
    if (auto s = read_span_from_output(tc.output())) return *s;
    return read_span_from_args(tc.args);
}

// Did this tool result actually CARRY the file's bytes?
//
// Most read results do, including a CACHE HIT: the fs layer replays the exact
// text it served before under a `[cached — unchanged …]` tag, so that result
// is a full copy and may supersede an older one like any other.
//
// What cannot supersede is a POINTER: a result whose body only says "look at
// an earlier tool_result". The fs layer used to answer every repeat that way,
// and this collapse plus that sentinel broke each other -- read #1 was
// superseded the moment read #2 existed, and read #2 carried no bytes, so the
// content appeared in NO tool result on the wire. Measured; the model's own
// words were "the two sentinels point at each other, and there is no tool
// result anywhere containing the file's text", after which it fell back to
// `cat`. Claude Code has the same failure open as issues #53578 / #60684.
//
// The fs layer now serves content instead of a pointer, so this guard should
// never fire on a current build. It stays for two reasons: a thread SAVED by
// an older build rehydrates with the old sentinel text, and the invariant --
// a pointer cannot replace the thing it points at -- is worth enforcing
// structurally rather than trusting the layer below not to regress.
[[nodiscard]] inline bool read_result_has_body(const ToolUse& tc) {
    std::string_view out = tc.output();
    while (!out.empty() && (out.front() == '\n' || out.front() == ' '))
        out.remove_prefix(1);
    if (out.empty()) return false;
    // Anchored, not searched. These sentinels replace the WHOLE body, and
    // this repo's own sources quote them — a substring search called a
    // genuine read of this very header "bodyless", which then hid it from
    // the edit-invalidation path and served pre-edit bytes as current.
    // `[cached` is deliberately absent: that body holds the real text.
    static constexpr std::string_view kUnchanged =
        "File unchanged since last read";   // legacy, no longer emitted
    return !out.starts_with(kSupersededReadPointer)
        && !out.starts_with(kUnchanged);
}

// Tools that change a file. Only these make an earlier read stale; a grep,
// outline or read_filter of the same path reads it and changes nothing.
[[nodiscard]] inline bool changes_file(std::string_view tool) noexcept {
    for (std::string_view w : {"edit", "write", "remove", "move", "apply_patch",
                               "multi_edit", "replace", "rewrite_structural"})
        if (tool == w) return true;
    return false;
}

// Classify earlier `read` results whose file was touched again LATER in the
// thread.
//
//   collapsed  a later read of the same path carried every line this one did,
//              so the body is redundant: replace it with kSupersededReadPointer.
//   stale      a later edit/write/move/remove changed the file. Keep the body
//              with kStaleReadBanner in front: the edit result is a diff, so
//              this read may be the only copy of the untouched lines.
//
// The model must SEE a read before it can be collapsed. A read and the call
// that would supersede it in the SAME assistant message (one parallel batch)
// reach the model together. Collapsing there replaced bytes the model had
// never seen with a pointer, on the very first request that carried them, so
// a batched read came back empty. Same-batch pairs are therefore only
// eligible once a later assistant message exists, i.e. once the model has had
// the full result in front of it at least once.
//
// The MOST RECENT read of each span is never collapsed (that's the live copy
// the model reasons over). Only terminal, successful reads participate; error
// reads are left untouched (they never fade either — the model needs the full
// failure text).
struct SupersededReads {
    std::unordered_set<std::string> collapsed;
    std::unordered_set<std::string> stale;

    [[nodiscard]] bool is_collapsed(const std::string& id) const {
        return collapsed.contains(id);
    }
    [[nodiscard]] bool is_stale(const std::string& id) const {
        return !collapsed.contains(id) && stale.contains(id);
    }
};

// Ids that name more than one result of the conversation. Some gateways mint
// "bash:0" for the first call of every request, so an id alone can't say which
// result is meant: acting on one would fade or blank the newest of them too.
[[nodiscard]] inline std::unordered_set<std::string>
repeated_ids(const std::vector<Message>& msgs) {
    std::unordered_set<std::string> seen, twice;
    for (const auto& m : msgs)
        if (m.role == Role::Assistant)
            for (const auto& tc : m.tool_calls)
                if (!seen.insert(tc.id.value).second) twice.insert(tc.id.value);
    return twice;
}

[[nodiscard]] inline SupersededReads
supersede_reads(const std::vector<Message>& msgs, std::size_t end) {
    end = std::min(end, msgs.size());
    struct Live { std::string id; ReadSpan span; std::size_t msg; };
    std::unordered_map<std::string, std::vector<Live>> live;   // path -> live reads
    SupersededReads out;

    // The last assistant message: a batch BEFORE it has been seen in full.
    std::size_t last_asst = 0;
    bool any_asst = false;
    for (std::size_t i = 0; i < end; ++i)
        if (msgs[i].role == Role::Assistant) { last_asst = i; any_asst = true; }
    if (!any_asst) return out;

    // May a call in message `by` act on a read from message `of`?
    auto may_supersede = [&](std::size_t of, std::size_t by) {
        return of < by || (of == by && by < last_asst);
    };

    for (std::size_t mi = 0; mi < end; ++mi) {
        const auto& m = msgs[mi];
        if (m.role != Role::Assistant) continue;
        for (const auto& tc : m.tool_calls) {
            const std::string path = tool_target_path(tc);
            if (path.empty()) continue;

            const bool is_read = tc.name.value == "read";
            // grep/outline/read_filter on the path neither cover a read's
            // bytes nor change the file: leave the read alone.
            if (!is_read && !changes_file(tc.name.value)) continue;
            // A failed/rejected edit changed nothing.
            if (!is_read && (!tc.is_terminal() || tc.is_failed() || tc.is_rejected()))
                continue;
            const bool ok_read = is_read
                && tc.is_terminal() && !tc.is_failed() && !tc.is_rejected();
            // A read that served only a sentinel is a pointer to an earlier
            // result, so it must neither supersede that result nor become the
            // live copy -- doing either is what stranded the bytes entirely.
            const bool carries_body = !is_read || read_result_has_body(tc);
            if (!carries_body) continue;

            auto& bucket = live[path];
            if (!is_read) {
                // The file changed: every earlier read of it is stale whatever
                // range it held. They stay in the bucket so a later read that
                // covers them can still collapse them outright.
                for (const auto& l : bucket)
                    if (may_supersede(l.msg, mi)) out.stale.insert(l.id);
                continue;
            }
            const ReadSpan span = read_span(tc);
            std::erase_if(bucket, [&](const Live& l) {
                if (!covers(span, l.span) || !may_supersede(l.msg, mi)) return false;
                out.collapsed.insert(l.id);
                return true;
            });
            // Unknown-span reads go in the bucket too: a read can't collapse
            // them (covers() is false), but a later EDIT marks them stale.
            if (ok_read) bucket.push_back({tc.id.value, span, mi});
        }
    }
    if (!out.collapsed.empty() || !out.stale.empty())
        for (const auto& id : repeated_ids(msgs)) {
            out.collapsed.erase(id);
            out.stale.erase(id);
        }
    return out;
}

[[nodiscard]] inline SupersededReads supersede_reads(const std::vector<Message>& msgs) {
    return supersede_reads(msgs, msgs.size());
}

[[nodiscard]] inline SupersededReads supersede_reads(const Thread& t) {
    return supersede_reads(t.messages);
}

// ── When old results may be rewritten (the prompt-cache contract) ─────────────
//
// Collapsing, stale-marking and fading all REWRITE a result that has already
// been sent. A provider caches a request's PREFIX, so a rewrite re-bills
// everything after it as a cache write (2x input on the 1h TTL, vs 0.1x for a
// read). Applied continuously -- the fade cliff moves with every new result,
// and a later read collapses an earlier one -- that was a rewrite on about a
// quarter of all requests, each re-writing a 300k-600k token history. Measured
// on one user's two weeks: cache writes were 64% of all usage, 88% of them
// less than 5 minutes after the previous request.
//
// So history is append-only, and rewriting happens in BATCHES that pay for
// themselves (Anthropic's context editing makes the same trade with a trigger
// and clear_at_least). A rewrite costs ~2H (H = the history after it, written
// again) and saves ~0.1R per later request (R = tokens reclaimed, which would
// otherwise be cheap cache reads), so it pays back after ~20H/R requests. The
// settle line therefore advances only when the reclaimable bytes reach
// max(kSettleMinReclaim, a quarter of the history): payback within ~80
// requests, and a small history still settles before it crowds the window.
//
// The newest kSettleKeep results, and everything not yet settled, ship
// verbatim (capped only at the full budget, which depends on their bytes
// alone). Settled results fade and collapse, decided over the settled prefix
// alone, so nothing changes between settles. The plan is a pure function of
// the messages, walked in order: appending never moves an earlier decision,
// every transport, subagents and ACP agree, and a restart changes nothing.
inline constexpr int         kSettleKeep        = kFullResultWindow;
inline constexpr std::size_t kSettleMinReclaim  = 256u * 1024u;

struct ResultPlan {
    std::size_t settled_msgs = 0;   // msgs[0, settled_msgs) may be rewritten
    SupersededReads superseded;     // decided over that prefix only
    std::unordered_set<std::string> settled;   // ids of the settled results

    // The age rank the cap is given: a settled result is old (it fades), any
    // other is new (full budget, its bytes alone decide its wire form).
    [[nodiscard]] int rank_of(const ToolUse& tc) const {
        return settled.contains(tc.id.value) ? kFullResultWindow : 0;
    }
};

[[nodiscard]] inline ResultPlan plan_results(const std::vector<Message>& msgs) {
    ResultPlan p;
    const std::size_t keep = static_cast<std::size_t>(kSettleKeep);
    // Per result: the message it sits in, and the bytes settling reclaims.
    std::vector<std::size_t> res_msg;
    std::vector<std::size_t> reclaim_prefix{0};   // prefix sums of reclaim
    std::size_t history = 0;      // wire bytes so far, settled results faded
    std::size_t settled_res = 0;  // results [0, settled_res) are settled
    for (std::size_t i = 0; i < msgs.size(); ++i) {
        const auto& m = msgs[i];
        history += m.text.size();
        if (m.role != Role::Assistant) continue;
        for (const auto& tc : m.tool_calls) {
            const std::size_t bytes = tc.output().size();
            history += bytes + tc.args_dump().size();
            res_msg.push_back(i);
            reclaim_prefix.push_back(reclaim_prefix.back()
                + (bytes > kToolResultFadedBudget ? bytes - kToolResultFadedBudget : 0));
        }
        // After each message: is there enough to settle to pay for a rewrite?
        const std::size_t n = res_msg.size();
        if (n <= keep + settled_res) continue;
        std::size_t upto = n - keep;
        // Settle whole messages only: never split a parallel batch.
        while (upto > settled_res && upto < n && res_msg[upto] == res_msg[upto - 1]) --upto;
        if (upto <= settled_res) continue;
        const std::size_t gain = reclaim_prefix[upto] - reclaim_prefix[settled_res];
        if (gain < std::max(kSettleMinReclaim, history / 4)) continue;
        settled_res = upto;
        history -= gain;
        p.settled_msgs = res_msg[upto - 1] + 1;
    }
    if (p.settled_msgs == 0) return p;
    p.superseded = supersede_reads(msgs, p.settled_msgs);
    for (std::size_t i = 0; i < p.settled_msgs; ++i)
        if (msgs[i].role == Role::Assistant)
            for (const auto& tc : msgs[i].tool_calls) p.settled.insert(tc.id.value);
    for (const auto& id : repeated_ids(msgs)) p.settled.erase(id);
    return p;
}

[[nodiscard]] inline ResultPlan plan_results(const Thread& t) {
    return plan_results(t.messages);
}

// ── An exact edit's diff repeats the call's own arguments ──────────────────────
//
// The edit tool answers with a unified diff (the TUI card draws it). When every
// edit matched EXACTLY, its '-' and '+' lines are byte-for-byte the old_text
// and new_text the model just sent, which already sit in the tool_use on the
// wire: the result carried them a second time, for every edit, on every later
// request (16% of tool-output bytes in one user's two weeks). The WIRE copy
// keeps everything the model can't derive -- the header (counts, lines), the
// context lines around each hunk, the match report -- and folds each run of
// changed lines into one marker. A fuzzy match keeps the full diff: there the
// applied text differs from what the model wrote, and the diff is the proof.
// A pure function of the result's own bytes, so it never moves the cache.
inline constexpr std::string_view kEditEchoMarker =
    "[changed lines: exactly this call's old_text \xe2\x86\x92 new_text]";

[[nodiscard]] inline std::string compact_edit_echo(std::string_view out) {
    const auto open = out.find("```diff\n");
    const auto match = out.find("\n\nMatch:");
    if (open == std::string_view::npos || match == std::string_view::npos || match < open)
        return std::string{out};
    // Every applied edit must be an exact match, and nothing may be flagged.
    if (out.find("\xe2\x9a\xa0") != std::string_view::npos) return std::string{out};
    for (std::size_t p = out.find("edits[", match); p != std::string_view::npos;
         p = out.find("edits[", p + 1)) {
        const auto colon = out.find(": ", p);
        if (colon == std::string_view::npos || out.substr(colon + 2, 6) != "exact ")
            return std::string{out};
    }
    const auto body = open + 8;
    const auto close = out.find("\n```", body);
    if (close == std::string_view::npos || close > match) return std::string{out};

    std::string res{out.substr(0, body)};
    bool in_run = false;
    std::size_t i = body;
    while (i < close) {
        std::size_t eol = out.find('\n', i);
        if (eol == std::string_view::npos || eol > close) eol = close;
        const std::string_view line = out.substr(i, eol - i);
        const bool header = line.starts_with("--- ") || line.starts_with("+++ ");
        const bool changed = !header && !line.empty() && (line[0] == '-' || line[0] == '+');
        if (header) {
            // the path is in the first line already
        } else if (changed) {
            if (!in_run) { res += kEditEchoMarker; res += '\n'; }
            in_run = true;
        } else {
            res += line; res += '\n';
            in_run = false;
        }
        i = eol + 1;
    }
    if (!res.empty() && res.back() == '\n') res.pop_back();
    res += out.substr(close);
    return res;
}

// The text a tool result carries on the wire before capping: its output,
// minus the edit echo above. Every transport starts from this.
[[nodiscard]] inline std::string wire_output(const ToolUse& tc) {
    if (tc.name.value == "edit" && std::holds_alternative<ToolUse::Done>(tc.status))
        return compact_edit_echo(tc.output());
    return tc.output();
}

// The ids whose body is REPLACED by the pointer (the collapsed set only).
[[nodiscard]] inline std::unordered_set<std::string>
superseded_read_ids(const std::vector<Message>& msgs) {
    return supersede_reads(msgs).collapsed;
}

[[nodiscard]] inline std::unordered_set<std::string>
superseded_read_ids(const Thread& t) {
    return superseded_read_ids(t.messages);
}

// Every transport renders a successful read result through this, so the
// policy exists once: pointer, stale banner + aged body, or nullopt (caller
// applies its normal aged cap).
[[nodiscard]] inline std::optional<std::string>
render_superseded(const SupersededReads& s, const ToolUse& tc,
                  std::string_view body, int recency_rank) {
    if (s.is_collapsed(tc.id.value)) return std::string{kSupersededReadPointer};
    if (s.is_stale(tc.id.value)) {
        std::string out{kStaleReadBanner};
        out += cap_tool_result_aged(body, recency_rank, /*is_error=*/false);
        return out;
    }
    return std::nullopt;
}

} // namespace xibe::provider::wire
