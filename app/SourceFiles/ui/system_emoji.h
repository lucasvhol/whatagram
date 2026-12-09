// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

namespace Ui::Whatagram {

// lib_ui draws emoji from sprite sheets. Telegram's sheets are not bundled
// (licence not reviewed), so Whatagram renders its own set from the system
// emoji font (Segoe UI Emoji) once, into lib_ui's set format, and selects
// it. Without any set, lib_ui's tables are uninitialized and any emoji in
// a message crashes the text parser.
//
// Call after style::StartManager(). Generates the set on first run (in a
// child process: lib_ui's emoji tables can be initialized only once per
// process), then calls Ui::Emoji::Init().
void InitEmoji(const QString &emojiCacheFolder);

// The child process entry: `Whatagram --generate-emoji <set folder>`.
// Returns the process exit code, or -1 if `args` is not this command.
[[nodiscard]] int MaybeRunEmojiGenerator(const QStringList &args);

} // namespace Ui::Whatagram
