# Prompt caching — why long sessions got expensive, and the contract that keeps them cheap — design

## TL;DR

- An agent re-sends its whole conversation on every request. A provider only
  charges full price for the part it has not seen before: the rest is served
  from the **prompt cache** at a tenth of the price. The cache only works for
  a prompt whose **start stays byte-for-byte the same** from one request to
  the next.
- agentty broke that rule. It rewrote old tool results on most requests
  (shrinking them as they aged, replacing a file read once a later read
  covered it, marking a read stale after an edit). Every rewrite made the
  provider re-cache everything after the changed result, often 300k–600k
  tokens, a few seconds after it had cached the same bytes.
- On one heavy user's two weeks (24k requests, Opus with a 1M-token window),
  **re-caching was 64% of all usage**. 88% of it happened less than five
  minutes after the previous request, so it was not cache expiry. A Claude
  subscription meant to last a week ran out in two days.
- Fixed in `83899b0b` (after v0.9.75): sent history is **append-only**. Old
  results are shrunk in occasional **batches**, only when the space saved
  pays for the one re-cache (`wire::plan_results`). Replayed on real threads,
  every request reuses the whole previous prompt, and prompt cost fell by
  20–46%.
- Some cache-breakers remain (below). Each one has a rule in
  [The contract](#the-contract) that new code must keep.

## How prompt caching works

Everything below is Anthropic's model; OpenAI's (automatic, with
`prompt_cache_key` routing) follows the same prefix rule.

- **It caches a prefix.** The request is read in a fixed order: `tools`,
  then `system`, then `messages`. A cache entry covers everything up to a
  **breakpoint** (a `cache_control` marker on a block). A later request hits
  that entry only if every byte up to the breakpoint is identical.
- **Where a change lands decides what it costs.**
  - Changing the tool list loses the whole cache.
  - Changing the system prompt loses the system prompt and every message.
  - Changing one message loses that message and everything after it.
  - A different model has a different cache.
- **Breakpoints:** at most four per request. When looking for a hit, the
  provider checks your breakpoints and about 20 block boundaries back from
  each one. agentty places them:
  - on the system prompt and the tool list, with a 1-hour lifetime;
  - on an **anchor** message, which only moves every 20 messages so it keeps
    hitting, also with a 1-hour lifetime;
  - on the newest message, with a 5-minute lifetime.
- **Prices**, relative to normal input (1×):

  | | Cost |
  |---|---|
  | Writing to the cache, 5-minute lifetime | 1.25× |
  | Writing to the cache, 1-hour lifetime | 2× |
  | **Reading from the cache** | **0.1×** |
  | Output | 5× |

  Writing an entry costs **20×** what reading it back costs. On a long
  thread, cache writes are the whole bill, so the most important metric is
  how much of each prompt is read back instead of written.

## What happened

### What it looked like

From `scripts/usage_audit.py` over 14 days:

| Part of each request | Share of usage |
|---|---|
| Cache writes (history re-cached) | 64% |
| Cache reads | 32% |
| Output, including thinking | 3.8% |
| Uncached input | 0.0% |

The typical prompt was 366k tokens; one in ten was over 818k.

`scripts/cache_bust_audit.py` looked at every request that wrote more than
20k tokens, and how long after the previous request it came:

| Gap since previous request | Share of big writes |
|---|---|
| under 5 minutes | 88% |
| 5 minutes to 1 hour | 9% |
| over 1 hour | 3% |

It also measured how much of the previous prompt each one lost: 78% lost
almost all of it.

A thread looked like this, request by request:

```
read 509,435  wrote  28,880        <- fine: only the new turn is written
read  29,156  wrote 509,593        <- only system + tools survived
read 538,749  wrote     646
read 522,129  wrote  20,325
...
read  29,156  wrote 521,830        <- again, three requests later
```

### Why

`tests/wire_cache_probe.cpp` rebuilds every request a thread made, through
agentty's real request builder, and finds the first byte that differs from
the previous request. The breaks were all old tool results being rewritten:

```
prev: ..."tool_use_id":"toolu_011n...","content":"   233\t    bool read_client(...
this: ..."tool_use_id":"toolu_011n...","content":"[stale: this file was changed by a later tool call; ...
```

Three features did this, all meant to save tokens:

| Feature | Rewrote a result when | Effect on the cache |
|---|---|---|
| **Fading** (`cap_tool_result_aged`) | it became the 9th-newest result, which is every request with a new result | re-cached everything after the 9th-newest result |
| **Read collapsing** (`supersede_reads`) | a later read of the same file covered it | re-cached everything after the earlier read |
| **Stale banner** | an edit touched the file it read | same |

Each feature saves a few kilobytes on that one request and then costs 20×
that saving on every byte after it. A contributor measured the fade case in
December (38% of requests) and corrected a code comment that claimed fading
was cache-safe; the behaviour itself stayed.

## The fix: append-only history, batched settling

`wire::plan_results` (`include/agentty/provider/wire_supersede.hpp`) decides
for every request which results may differ from how they were first sent.
All four request builders use it: Anthropic, OpenAI-compatible, Responses
and Ollama.

1. **A result ships exactly as it was first sent**, capped only at the full
   64 KiB budget, which depends on its own bytes and nothing else. It never
   changes as the thread grows.
2. **A settle line** divides history. Results behind it fade and collapse as
   before, but only relative to that settled part. Nothing behind the line
   changes until the line moves.
3. **The line moves only when it pays.** Settling rewrites history, which
   costs about 2·H (H = the tokens after the first rewritten result, written
   again). It saves about 0.1·R on every later request (R = tokens
   reclaimed, which would otherwise be read from the cache). So it pays back
   after about 20·H/R requests. The line advances when the reclaimable bytes
   reach `max(256 KiB, history / 4)`:
   - payback is always within about 80 requests;
   - a small thread still settles before it crowds the window;
   - the newest 8 results are never settled;
   - a batch of parallel tool calls is never split across the line.
4. **It is a pure function of the messages**, walked oldest first. Adding a
   message never changes an earlier decision. Subagents, ACP and a restarted
   agentty all compute the same line, with no extra saved state.

This is the same trade Anthropic's context editing makes
(`clear_tool_uses_20250919` with `trigger` / `keep` / `clear_at_least`): clear
in chunks big enough to be worth breaking the cache once.

### Measured

`wire_cache_probe` on the last 60 requests of three real threads, before and
after:

| Thread | Requests reusing the whole previous prompt | Prompt cost (Mtok-equivalent) |
|---|---|---|
| b4e09d5b | 38 → **60** of 60 | 5.6 → 4.5 (−20%) |
| 1e4cde85 | 46 → **60** of 60 | 11.3 → 7.1 (−37%) |
| 935e9057 | 34 → **60** of 60 | 10.7 → 5.8 (−46%) |

The test `wire: sent history is append-only between settles` (in
`wire_golden_test.cpp`) drives a 400-request session of reads, re-reads,
edits and big greps. It requires:
- at most 1 request in 20 rewrites sent history;
- long sessions still settle;
- the final request is under a third of the raw result bytes.

## The contract

Rules for any code that builds a request. Breaking one shows up as cache
writes in `scripts/usage_audit.py`, and as breaks in `wire_cache_probe`.

1. **Sent history is append-only.** A message's bytes, once sent, change only
   at a settle point decided by `wire::plan_results`. Never rewrite an old
   message based on what came after it, on its age rank, or on the clock.
2. **The system prompt and tool list are the same for the whole thread.**
   Anything that changes per turn goes in that turn's newest user message,
   and is stored on the message so it reads the same on later requests. The
   Smart Mode `<turn-size>` note is an example (`Message::turn_tier`).
3. **Serialisation is deterministic.** No timestamps, random ids, hash-map
   iteration order or locale-dependent formatting in prompt bytes. Fixed
   strings for markers such as `kSupersededReadPointer`.
4. **Load tools without changing the list.** On Anthropic, every tool is
   always sent; the ones not yet loaded carry `defer_loading`, and
   `tool_search` answers with `tool_reference` blocks.
5. **Don't delete things to "save context" per request.** Deleting retrieved
   context or old blocks rewrites history just as a rewrite does. Avoid
   repeats when retrieving instead (proactive retrieval skips passages
   already in the thread).
6. **Measure before and after.** Run `wire_cache_probe` on a real thread for
   any change to request building.

## Still open

Ranked by measured share of the same user's two weeks (same telemetry as
above). None of these is fixed yet.

| What | Share | Why it breaks the cache or costs | Proposed fix |
|---|---|---|---|
| **Very large live contexts** | 12% of usage above 350k, 20% above 200k | Even with a perfect cache, every request reads the whole history at 0.1×. At 800k tokens that is 80k token-equivalents per request, and a cache miss re-bills all of it. Auto-compaction used to run only at 95% of the window. | **Done:** auto-compaction caps the live context at 200k (`compaction::kAutoCap`; Settings → Auto-compact: off / auto / 50% / 65% / 80% / 95% of the conversation room). Per request, compacting at T costs about a + b·(S+T)/2 + g·C/(T−S). Measured on 22k requests (Opus 5.5): a warm-cache request costs about 8k + 0.06 × prompt tokens, g ≈ 2k per request, S ≈ 44k after a compaction; the optimum is flat near 100-150k, and 200k costs about 15% more per request, 400k 45%, 950k 150%. It only fires when a turn ends. Switching to a model with a smaller window compacts at once when the thread no longer fits its trigger, instead of the next request dropping the oldest turns. |
| **Idle gaps of 5–60 minutes** | 3.6% | The newest-message breakpoint lasts 5 minutes. After a longer pause, only the anchor (up to 20 messages back) still hits. | **Measured, not done:** a 1-hour lifetime on the newest message would save 3.8% on pauses but cost 2.6% on every request's newly written part. That nets about 1%, and less once the re-cache bug is gone, because then every request has a newly written part. |
| **Memory and instruction files change mid-thread** | 1.0% over two weeks; after the append-only fix, 4 of the 7 whole-prompt re-caches left (each 530k–870k tokens, about 17% of that stretch's prompt cost) | Learned memory, CLAUDE.md / AGENTS.md and the skills list sat in the system prompt and were re-read every request. A `remember` call, an edit to AGENTS.md (including by another agentty session), or recall bumping a fact's hit count (which reorders the block) re-cached the **entire** conversation: only the tools were read back. | **Done:** the files and memory the prompt shows are read once per thread and compaction (`prefill::gather_pinned`, keyed on thread id + compaction count; the ACP server keys on its session's thread). A change reaches the prompt at the next compaction or in a new thread. The model knows what it remembered: the call is in the transcript. |
| **Switching model or thinking settings** | not measured (this user never switched) | The cache belongs to one model. Anthropic also documents that changing thinking settings invalidates cached messages. Smart Mode routing to another model starts cold, and changing effort per turn may do the same (unverified for the `effort` parameter). | Keep one model per thread, and route other work to subagents, which have their own small contexts. Check effort changes with the probe before using them to save money. |
| **Providers without `defer_loading`** | not measured | Loading a tool through `tool_search` adds it to the tool list, which is the start of the prompt. | Load tools in batches. A stable order is already in place. |
| **Edit results repeat the call** | 7.2% of tool-output bytes | An edit's diff repeats, line for line, the `old_text` / `new_text` the model just sent, which are already in the request. | **Done:** for an edit whose every hunk matched exactly (91% of edits), the copy sent to the model folds those lines into one marker (`wire::compact_edit_echo`). Context lines, line numbers and the match report stay; fuzzy matches keep the full diff; the TUI card is unchanged. |
| **The main thread rarely delegates** | not measured | 52 `task` calls in two weeks; a typical message takes 17 requests (one in ten over 100), each re-reading the whole context. Read-only subagents already run one tier down (Sonnet under Opus), deliberately not Haiku. | Open: prompt the main model to hand broad reading to an explorer, and measure answer quality before making it the default. |

## What you can do today

- **Run a build with `83899b0b` or later.** Up to v0.9.75, every agentty has
  the bug.
- **Edits to AGENTS.md / CLAUDE.md take effect at the next compaction** or in
  a new thread; `/compact` applies them now.
- **Compact at milestones** with `/compact`. Auto-compaction now keeps the
  live context under 200k (Settings → Auto-compact), but a task boundary is a
  better moment than a token count.
- **Stay on one model per thread.** Use subagents (`task`) for broad reading
  and searching: their context is small and is thrown away when they finish.
- **Check your own numbers:**

  ```sh
  DAYS=14 scripts/usage_audit.py        # where usage went, by token kind / model / thread
  DAYS=14 scripts/cache_bust_audit.py   # big re-caches, by gap and by how much was lost
  build/agentty_standalone_tests wire_cache_probe ~/.agentty/threads/<id>.jsonl [samples] [window] [skip_last]
  ```

  These figures come from the telemetry each assistant message stores
  (`cache_r`, `cache_w`, `in`, `out`). If the share of cache writes is well
  above about 15% on a long thread, something is still rewriting history,
  and the probe shows the exact bytes where it happens.

## References

- Anthropic, *Prompt caching*: prefix order (tools → system → messages),
  breakpoints and the ~20-block lookback, 5-minute and 1-hour lifetimes and
  their prices, and what invalidates what (including thinking settings).
- Anthropic, *Context editing* (`clear_tool_uses_20250919`: `trigger`,
  `keep`, `clear_at_least`, `exclude_tools`): clearing old tool results
  breaks the cache, so clear only in chunks large enough to repay it.
- Manus, *Context Engineering for AI Agents: Lessons from Building Manus*
  (2025): the cache hit rate is the single most important metric for an
  agent. Keep the prompt prefix stable, keep context append-only, serialise
  deterministically, mark breakpoints explicitly, and mask tools rather than
  remove them.
- In this repo:
  - `include/agentty/provider/wire_supersede.hpp`: `plan_results`, the settle
    rule.
  - `src/provider/anthropic/wire_body.cpp`: breakpoints and their lifetimes.
  - `tests/wire_cache_probe.cpp`, `tests/wire_golden_test.cpp`.
  - `scripts/usage_audit.py`, `scripts/cache_bust_audit.py`.
