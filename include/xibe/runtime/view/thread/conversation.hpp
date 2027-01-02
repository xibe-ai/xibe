#pragma once
#include <maya/widget/xibe/conversation.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

// Build the Conversation config — list of Turn::Configs (one per
// visible message in the view window) plus an optional bottom
// in-flight indicator. Called from thread_config() when the thread
// is non-empty.
[[nodiscard]] maya::Conversation::Config conversation_config(const Model& m);

// A permission or git review card is up and doesn't fit on the screen with the
// composer and status bar under it: what you are asked to allow would be above
// the top edge. The card then draws compact and the view leaves the composer
// out. Reads the render context; false without one.
[[nodiscard]] bool prompt_cramped(const Model& m);

} // namespace xibe::ui
