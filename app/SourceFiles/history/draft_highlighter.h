// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"

namespace Ui {
class InputField;
} // namespace Ui

namespace History {

// Settings > Writing and translation, in a field a message is written in:
// - Format as you type: *bold* and others look as when sent;
// - Check spelling: mistakes are underlined, and their right-click menu
//   starts with what the word could have been.
// `names` are the "@Full Name" mentions put in the field: never mistakes.
void SetupDraftHighlighter(
	not_null<Ui::InputField*> field,
	Fn<std::vector<QString>()> names = nullptr);

} // namespace History
