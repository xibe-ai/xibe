// The git review card, handed to maya's Permission widget: its [y] allow and
// [n] deny are this card's allow and undo. All drawing is in maya
// (widget/xibe/permission.hpp).

#include "xibe/runtime/view/thread/turn/git_review.hpp"

#include <utility>

#include <maya/widget/xibe/permission.hpp>

namespace xibe::ui {

maya::Element git_review_card(const std::string& command,
                              const std::vector<std::string>& paths, bool compact) {
    maya::Permission::Config cfg;
    cfg.tool_name = "shell";
    cfg.verb = "created files in a git directory";
    std::string desc = command.empty() ? std::string{} : "$ " + command + "\n";
    for (const auto& p : paths) desc += "+ " + p + "\n";
    if (!desc.empty()) desc.pop_back();
    cfg.description = std::move(desc);
    cfg.compact = compact;
    cfg.note = compact ? "n deletes them, y keeps them"
             : "git runs these outside the sandbox; the agent waits for your answer. "
               "n (or Esc) deletes them and tells the agent, y keeps them.";
    return maya::Permission{std::move(cfg)}.build();
}

} // namespace xibe::ui
