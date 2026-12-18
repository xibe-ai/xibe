---
title: CLI Reference
description: Every xibe subcommand and flag.
nav_section: User Manual
nav_order: 60
slug: cli
---

This page lists every xibe subcommand and flag. Start with the five commands below. The tables after them are the full reference.

## The five commands most people use

```bash
xibe                                # start in the current folder
xibe -m claude-opus-4-5             # pick a model
xibe --provider openai -m gpt-4o    # use another backend
xibe run "add a --dry-run flag"     # one prompt, answer on stdout, no UI
xibe login                          # sign in (works over SSH)
xibe --sandbox off                  # turn off the OS sandbox for bash
```

More examples:

```bash
xibe -w ~/code/project              # work in another folder
xibe --provider kimi                # sign in with Kimi (no API key)
xibe --provider deepseek -m deepseek-v4-pro   # DeepSeek (DEEPSEEK_API_KEY)
xibe --provider ollama              # local model, no key, no cloud
xibe -k sk-ant-…                    # key for this session only, never saved
xibe --sandbox on                   # refuse to run bash without a sandbox
```

## Subcommands

| Command | What it does |
|---|---|
| `xibe` | Start an interactive thread in the workspace. |
| `xibe login` | Sign in without the UI. Works over SSH. |
| `xibe logout` | Delete saved credentials. |
| `xibe status` | Show what is saved and which auth source xibe will use: the Anthropic credential, the account registry, the saved provider keys (presets and custom hosts), and the ChatGPT, Copilot and Kimi sign-ins. |
| `xibe run [prompt]` | Run one prompt with tools and print only the answer. For scripts and CI. See [below](#xibe-run). |
| `xibe prompt [--json] [--full]` | Show what one request would carry, without sending it: the system prompt by section, each tool's size and whether it is sent up front or on demand, and the total. No network. See [Tools](/docs/tools#tool-profiles-what-rides-every-request). |
| `xibe airgap user@host` | Run the agent on a remote host through an SSH SOCKS tunnel. See [Air-gap flags](#air-gap-flags). |
| `xibe acp` | Run headless as an [Agent Client Protocol](/docs/acp) agent for Zed (JSON-RPC over stdio). |
| `xibe sessions` | List Codex and Claude Code sessions xibe can continue, newest first. `--dump N` shows how session `N` reads as an xibe thread. Open them with [[Ctrl+J]]. See [Coming from Codex or Claude Code](/docs/switching). |
| `xibe paste …` | Clipboard tools. See [xibe paste](#xibe-paste). |
| `xibe mcp-serve` | Serve xibe's native tools over [MCP](/docs/mcp) (stdio). Point any MCP client at it. |
| `xibe mcp-login <server> [--metadata <url>] [--client-id <id>]` | Authorize an OAuth-gated MCP server from `mcp.json` (OAuth 2.1 + PKCE in your browser). `--metadata` and `--client-id` override discovery. |
| `xibe mcp-logout <server>` | Delete a stored MCP server token. |
| `xibe mcp-status` | List configured MCP servers and whether each is authorized. |
| `xibe mcp import [--from junie\|claude\|cursor\|vscode\|codex]` | Copy another tool's MCP servers into `~/.xibe/mcp.json`. With no `--from`, list what each tool offers. `--dry-run` (or `-n`) shows the change; `--force` replaces a server xibe already has. See [MCP](/docs/mcp#importing-from-other-tools). |
| `xibe plugin add\|list\|remove\|approve` | Manage [plugins](/docs/plugins). A plugin is an MCP server in any language. Example: `xibe plugin add today --python today.py`. Other sources: `--uvx pkg`, `--npx pkg`, `--http <url>`, `-- cmd args`. `--project` targets the repo config. Plugins never run until you approve them. |
| `xibe skill add\|list\|remove\|approve` | Manage installed [Agent Skills](/docs/skills). |
| `xibe skills` | List discovered [Agent Skills](/docs/skills) with spec-lint warnings. Exits 1 on warnings, so CI can use it. |
| `xibe hooks [list]` | Show configured lifecycle [hooks](/docs/hooks) and whether they are approved. |
| `xibe hooks approve` | Inspect and approve the active hooks file. Hooks never run unapproved; any change needs approval again. |
| `xibe diagnostics` | Write a redacted bug-report bundle (build info, provider, log tail) to `~/.xibe/logs/xibe-diagnostics.txt`. See [Logging](/docs/logging#reporting-a-bug). |
| `xibe config` | Show every folder xibe reads or writes, where it is, and its size. `xibe config <name>` (e.g. `threads`, `mcp`) shows one. See [Storage](/docs/storage). |
| `xibe config env` | Show every storage variable and its value. |
| `xibe config move <dir> <path>` | Move a folder's data, then print the `export` line to add. It refuses while xibe runs and checks the copy. `default` moves it back. |
| `xibe config doctor` | Check that folders are usable, secrets are private, and storage variables are valid. Exits 1 if something needs fixing. |
| `xibe config clean [--yes]` | List files that older versions left behind. `--yes` deletes them. |
| `xibe rag-bench [dir]` | Benchmark [`search_docs` retrieval](/docs/retrieval#measuring-retrieval) on your own files: recall@k, MRR and nDCG per pipeline stage. Uses the auto-found docs folder unless you pass a directory. |
| `xibe rag-eval <cases.json>` | Run a judged evaluation of `search_code` against your cases file. |
| `xibe update [--check]` | Update xibe to the latest release. `--check` only reports whether an update exists. Builds from when it was called agentty update to xibe the same way; the `agentty` command keeps working. |
| `xibe version`, `--version`, `-V` | Print `xibe <version>` and exit. |
| `xibe help`, `--help`, `-h` | Print usage and exit. |

## Global flags

These match `xibe --help`, which prints:

```run
xibe --help
```

| Flag | Effect |
|---|---|
| `-m`, `--model <id>` | Model id for the session, e.g. `claude-opus-4-5`. Saved for next time. |
| `--provider <p>` | LLM backend. `anthropic` is the default. Other choices are OpenAI-compatible: `openai` · `chatgpt` · `codex` · `copilot` · `kimi` · `deepseek` · `gemini` · `xai` · `mistral` · `groq` · `openrouter` · `together` · `cerebras` · `fireworks` · `ollama` · `llama.cpp`. You can also pass a raw `host:port`, or a full URL `https://host/path` for a server with a path prefix. Saved like `-m`. Switch live with `^P`. See [Providers & Models](/docs/providers). |
| `-k`, `--key <key>` | API key for this session only. Never written to disk. |
| `--auth-header <name>` | For OpenAI-compatible gateways that don't accept `Authorization: Bearer` (e.g. `X-API-Key`). The key from `-k` or `OPENAI_API_KEY` is sent raw under this header name. This session only. Default: Bearer. |
| `-w`, `--workspace <dir>` | Limit file tools to this folder (default: the current folder). Tools refuse paths outside it. `--workspace /` turns the limit off. |
| `--sandbox <mode>` | Run `bash` and `diagnostics` inside an OS sandbox (claybin; macOS falls back to sandbox-exec). `auto` (default) uses it if available. `on` refuses to run without it. `off` turns it off. |
| `--sandbox-backend <b>` | Sandbox engine. Only `claybin` is accepted; `bwrap` is kept as an alias and runs claybin. |
| `-p`, `--profile <mode>` | ACP permission tier (Zed shows the prompts). `ask` (default) prompts for write, exec and network. `minimal` also prompts for reads. `write` never prompts. |
| `--lang <code>` | UI language for this run. Beats `ui.lang` in settings.json and the `LC_ALL` / `LC_MESSAGES` / `LANGUAGE` / `LANG` variables. Falls back to English. |
| `--log-file <path>` | Write the diagnostic log here instead of `~/.xibe/logs/xibe.log` (or `$XIBE_LOGS_DIR`). `XIBE_LOG` sets what gets logged (default: warnings and errors), e.g. `XIBE_LOG=debug` or `XIBE_LOG=wire=trace`. See [Logging](/docs/logging). |
| `--events jsonl` | `xibe run` only. Streams events to stderr. See [Events](#events). |
| `-V`, `--version` | Print the xibe version and exit. |
| `-h`, `--help` | Print usage and exit. |

## xibe run

`xibe run` sends one prompt through the full agent loop (tools, sandbox, no UI) and prints the answer to stdout. Errors go to stderr, so you can capture stdout safely. If a run fails, the last stderr line is `xibe run: <status>: <reason>`.

```bash
xibe run "add a --dry-run flag to the cli"
git diff | xibe run "review this"          # piped input is added to the prompt
xibe run --agent reviewer -o review.md "review src/"
xibe run --json --timeout 10m --max-turns 40 "fix the failing test"
xibe run --read-only --no-network "review this repo for secrets"   # safe on untrusted code
xibe run --save "plan the migration" && xibe run --resume last "now do step 1"
```

With no prompt, or with `-`, the prompt is read from stdin.

| Flag | Effect |
|---|---|
| `--agent <type>` | Role: `general` (default), `explorer`, `reviewer`, `tester`, `coder`, or one of your own [subagents](/docs/subagents). |
| `--json` | Print one JSON object: `status`, `result`, `error`, `model`, `turns`, `tool_calls`, `tool_errors`, `usage` (tokens, plus `last_input_tokens` and `context_window`), `duration_ms`. |
| `--output-format <f>` | `text` (default), `json` or `stream-json`: the same shapes as Claude Code's headless mode. See [Claude Code compatible output](#claude-code-compatible-output). `--json` overrides it. |
| `--input-format <f>` | `text` (default) or `stream-json`: stdin carries Claude Code user messages, one JSON object per line, joined into the prompt. |
| `-o`, `--output <file>` | Write the answer (or the JSON) to a file instead of stdout. |
| `--max-turns <n>` | Stop after `n` model turns. Default 80, or 32 for read-only roles. |
| `--timeout <d>` | Stop after `90`, `90s`, `5m` or `1h`. Default 15m. A running tool is killed when time is up. |
| `--effort <level>` | Let the model think: `low`, `medium`, `high`, `xhigh`, `max` or `auto`. Clamped to what the model supports. Off by default. |
| `--read-only` | Only tools that read. Writes, commands and network tools are hidden from the model and refused if it asks anyway. |
| `--no-network` | Commands run with no network (an empty network namespace), and network tools are refused. Needs the claybin sandbox; without it the run won't start. |
| `--save` | Keep the run so `--resume` can continue it. Runs are kept apart from your threads (`threads/runs/`) and don't show in [[Ctrl+J]]. The id is in `--json` output and in `-v`. |
| `--resume <id\|last>` | Continue a saved run with a new prompt. `last` is the newest run. The result is saved back to the same run. An id from [[Ctrl+J]] continues that thread instead, and it stays in the list. |
| `-v`, `--verbose` | Print stats on stderr at the end, including how full the context window got. |
| `--events jsonl` | One JSON line per event on stderr. See [Events](#events). |

Ctrl-C or SIGTERM stops the run and kills the running tool. A second Ctrl-C exits at once.

### Claude Code compatible output

Scripts written for `claude -p` work against xibe. `--print` means `run` (`-p` is `--profile` in xibe, so use the long form), and `--output-format` prints Claude Code's shapes:

```bash
xibe --print --output-format json "summarize this project" | jq -r .result
xibe --print --output-format stream-json "fix the failing test" | jq -c 'select(.type=="assistant")'
```

- `json`: one object at the end: `{"type":"result","subtype":"success"|"error_max_turns"|"error_during_execution","is_error","duration_ms","duration_api_ms","num_turns","result","session_id","total_cost_usd","usage":{"input_tokens","output_tokens","cache_creation_input_tokens","cache_read_input_tokens"},"modelUsage","permission_denials"}`, plus `errors` on failure.
- `stream-json`: one JSON object per line, flushed as it happens. First `{"type":"system","subtype":"init","session_id","cwd","model","tools","mcp_servers","permissionMode","apiKeySource"}`, then a `{"type":"assistant","message":{"content":[text | tool_use | thinking blocks],"stop_reason","usage"},…}` per model reply and a `{"type":"user","message":{"content":[{"type":"tool_result","tool_use_id","content","is_error"}]},…}` per tool call, and last the same `result` object as `json`.
- `session_id` is the run's thread id; with `--save` it is the id `--resume` takes.
- `total_cost_usd` is always `0`: xibe keeps no price list. `usage.input_tokens` counts only uncached input, as Claude Code's does.
- Exit codes are the same as for text output. With `-o`, the whole stream is written to the file at the end.

### Events

With `--events jsonl`, stderr gets one JSON object per line during the run. stdout still gets only the answer.

```json
{"ev":"turn","turn":1,"seq":0}
{"ev":"reasoning","turn":1,"text":"the test fails because…","seq":1}
{"ev":"tool","tool":"read","ms":3,"ok":true,"args_sha":"1a2b3c4d","seq":2}
{"ev":"text","turn":2,"text":"Fixed it by…","seq":3}
```

- `turn` marks each model turn. `text` and `reasoning` carry what the model writes. `tool` is one line per tool call.
- `args_sha` is a hash of the arguments, not the arguments. Use it to tell whether two calls were identical.
- `reasoning` appears when the provider streams the model's thinking. Models that reason on their own (deepseek-r1 and similar, which send `reasoning_content`) show it without a flag. For Claude, add `--effort` so it thinks at all.
- Text is sent one paragraph at a time. Join the lines of one kind, in order, to get the whole text.

```bash
xibe run --effort high --events jsonl "fix the flaky test" 2> events.jsonl
jq -r 'select(.ev=="reasoning") | .text' events.jsonl
```

### Exit codes

| Exit code | Meaning |
|---|---|
| 0 | Finished with an answer. |
| 1 | The agent failed or ran out of turns. Any partial answer is still printed. |
| 2 | Bad usage (unknown flag, bad value, no prompt). |
| 3 | Provider or auth problem. Also a rate limit the provider says lasts more than 15 minutes (a daily or plan quota); that ends the run at once. Shorter rate limits are retried up to 3 times, at most 30 s apart. |
| 4 | `--resume` found no such thread. |
| 5 | The model's context window filled up. stderr says how big the window was and how big the last prompt got. |
| 124 | Hit `--timeout`. |
| 130 / 143 | Stopped by Ctrl-C / SIGTERM. |

## Command palette and slash names

Type `/` at the start of the composer to get a menu of everything you can run by name: built-in actions (`/new`, `/compact`, `/model`, `/rename`, `/fork`, `/rewind`, `/review`, `/threads`, `/settings`, `/tools`, `/login`, `/quit`), your own commands, skills and MCP prompts. See [Slash Commands](/docs/slash-commands).

`^K` opens the fuzzy command palette with every action:

| Command | What it does |
|---|---|
| New thread | Start a fresh conversation. |
| Compact context | Replace the history with a structured summary to free up the context window. It runs on the cheapest capable model of the active provider, so it costs a fraction of a normal turn. |
| Review changes | Open the diff review pane (also `^R`). |
| Accept all / Reject all changes | Apply or discard every pending hunk. |
| Rewind to checkpoint | Go back to an earlier turn's worktree snapshot through a diff-preview picker. Needs a git repo and an idle session. See [Checkpoints](/docs/threads#checkpoints-rewind). |
| Cycle profile | Write → Ask → Minimal (also `S-Tab`). |
| Open model picker / Switch provider | Change the model (`^/`) or the backend (`^P`). |
| Open threads / Open plan | Browse saved conversations (`^J`) or view the todo plan (`^T`). |
| Run code block | Run a fenced block from the last reply (`^G`). |
| Login / Quit | Sign in, or exit xibe. |

## Air-gap flags

Flags for `xibe airgap`:

```run
xibe airgap --help
```

| Flag | Effect |
|---|---|
| `--setup` | Copy credentials to the remote on the first run. |
| `--acp` | Print a ready-to-paste Zed `agent_servers` config that tunnels `xibe acp` over ssh stdio. Flags after it go to the remote agent. See [Zed / ACP](/docs/acp#xibe-in-zed-on-an-air-gapped-remote). |
| `--clipboard-relay` | Forward this machine's clipboard agent for this session, so Ctrl+V on the remote pastes images and files. Not needed after `xibe paste setup`. |
| `--remote-xibe <path>` | Path to xibe on the remote, if it isn't on `PATH`. |

## xibe paste

The clipboard commands. Ctrl+V in the composer uses the same reader and settings. Full guide: [Clipboard & Images](/docs/clipboard).

| Command | What it does |
|---|---|
| `xibe paste [-o DIR]` | Print text, or save images and files (into `DIR`, else the save folder) and print their paths. Works locally and over ssh. Exits 1 when nothing could be read. |
| `xibe paste doctor` | Show the settings in effect, state folder, agent, display, ssh, forwarded sockets, and the result of a real paste. Exits 1 if that paste fails. |
| `xibe paste setup` | Run once on the machine you type on. Adds (or updates) the ssh hook block at the top of `~/.ssh/config` and starts the agent, so Ctrl+V over ssh reads that machine's clipboard. |
| `xibe paste agent` | Run the clipboard agent in the foreground (`setup` starts it in the background). |
| `xibe paste config [get\|set\|reset]` | The paste settings: `config set <key> <value>`, `config get <key>`, `config reset <key\|all>`. Same rows as Settings → Paste. See [Configuration → Paste](/docs/configuration#paste). |
| `xibe paste howto` | One-time macOS and Windows snippets that turn the clipboard into a `richpaste:1:` line, for terminals that never pass the clipboard on. |
| `xibe paste page` | Print the web page that does the same in any browser (also at [xibe.ai/paste](https://xibe.ai/paste)). |
| `xibe paste encode FILE` | Print `FILE` as one `richpaste:1:` line. |
| `xibe paste decode [DIR]` | Read such lines on stdin and save the files they carry. |
| `xibe paste help` | List all paste commands. |
