#pragma once
// Workspace file enumeration — walk the active workspace root and
// return relative paths suitable for the @mention picker, attachment
// resolution, and any other UI that surfaces "files the user might
// want to reference".
//
// Lives under workspace/ rather than runtime/ because it's pure
// filesystem I/O (same family as tool/util/fs_helpers.cpp): the
// runtime owns the UI state (mention::Open holds the captured
// snapshot), but the act of walking the disk is a separate concern.

#include <cstddef>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "xibe/util/snapshot.hpp"

namespace xibe {

// Walk the workspace, return up to `cap` workspace-relative file
// paths with binary files / common build & VCS dirs filtered out.
//
// Returns a SNAPSHOT: O(1) to hand out (a refcount bump, not a deep copy of
// every path), and the returned handle keeps its buffer alive for as long as
// the caller holds it — so a background republish can never pull the rug out
// from under a reader. See util/snapshot.hpp.
[[nodiscard]] util::Snapshot<std::vector<std::string>>
list_workspace_files(std::size_t cap = 5000);

// Build the workspace file list (single-flight, safe to call repeatedly).
// Synchronous: run it on a background task at startup. After it lands,
// list_workspace_files() and the picker's first open are instant. Returns
// early, publishing nothing, once `stop` is requested.
void prewarm_workspace_files(std::stop_token stop = {}, std::size_t cap = 5000);

// Drops the CALLING thread to the lowest scheduling priority the platform
// offers (SCHED_IDLE on Linux, background QoS on macOS). For SPECULATIVE
// work only — the `@`/`#` prewarms build caches for pickers the user may
// never open, so they must run on cores nothing else wants.
//
// Exists because "background thread" was only ever true of the THREAD: the
// symbol scan fanned out to min(cores, 12) workers at full priority and
// pinned every core for ~6 s at launch (1129% measured on a 2864-file
// tree), which is issue #38 and half of #36. Priority, not thread count,
// is what makes work actually background.
//
// When this ends, or `stop` is requested while it lives, the thread gets its
// priority back (where the system allows it): quitting waits for the thread,
// and on a busy machine an idle one may not run for seconds, not even to see
// the stop or to exit.
//
// Never spawn a process, or take a lock others wait on, under it: a child
// inherits the priority, and whoever waits for it then waits for an idle
// machine.
class PrewarmPriority {
public:
    explicit PrewarmPriority(const std::stop_token& stop);
    ~PrewarmPriority() { raise_(); }
    PrewarmPriority(const PrewarmPriority&) = delete;
    PrewarmPriority& operator=(const PrewarmPriority&) = delete;
private:
    std::function<void()> raise_;
    std::stop_callback<std::function<void()>> on_stop_;
};

// Non-blocking: has the file list been built yet? The composer opens the
// `@` picker INSTANTLY and shows an "indexing…" hint until this is true.
[[nodiscard]] bool files_ready();

// Record that the user referenced `path` (selected it in the picker), so a
// later `@` ranks it near the top. Frecency — recently-used-first.
void note_file_referenced(std::string_view path);

// ── Git awareness ────────────────────────────────────────
// A file's relationship to git — the strongest "this file matters right
// now" signal. Computed once at prewarm; drives both ranking (dirty files
// float to the top of a blank `@`) and the row tag the picker renders.
enum class GitTag {
    None,
    Modified,           // worktree change (dirty)  — highest priority
    Staged,             // index change (git add'd)
    Untracked,          // new file, not yet tracked
    RecentlyCommitted,  // touched in the last ~20 commits (weaker)
};

// The git tag for a workspace-relative path (None when clean/unknown or
// the signal walk hasn't landed). Cheap map lookup, safe on any thread.
[[nodiscard]] GitTag file_git_tag(std::string_view path);

// Rebuild the git-status map SYNCHRONOUSLY against the current project
// root. Runs two `git` subprocesses (8 s timeout apiece) on the calling
// thread, so this is for the prewarm walk and for tests that just mutated a
// fixture repo — NEVER for a reducer.
void refresh_git_signals();

// Rebuild the git-status map on a background task. THE form a reducer wants:
// it returns immediately, and a request arriving while a rebuild is already
// in flight COALESCES into it rather than spawning a rival.
//
// That coalescing is the whole point. The composer's `@` handler used to call
// the synchronous form from a bare detached thread, so holding `@` spawned a
// thread and two `git` processes per keystroke, all racing to publish into
// one map. Single-flight now lives in Model::UI::git_refresh_inflight,
// not in a rule each caller has to remember.
void refresh_git_signals_async();

// A one-word label + whether this path is "hot" (dirty/staged/untracked)
// for the picker's row rendering. Empty label ⇒ no tag.
[[nodiscard]] std::string_view git_tag_label(GitTag tag);

// Case-insensitive substring filter over a path list. Returned
// indices point into the original `files` vector — the dispatcher
// uses one to resolve cursor → path identically to how the view
// rendered the rows.
[[nodiscard]] std::vector<std::size_t>
filter_files(const std::vector<std::string>& files, std::string_view query);

} // namespace xibe
