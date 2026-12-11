// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"
#include <gsl/pointers>

#include <QtCore/QLocale>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QString>

#include <functional>

class QTextEdit;

namespace History {

// `text` with its first grapheme in title case when that grapheme starts
// with a lowercase letter ("hi" -> "Hi", "ǆ" -> "ǅ", Turkish "i" -> "İ");
// otherwise `text` unchanged. Combining marks after the letter stay.
[[nodiscard]] QString CapitalizedFirst(
	const QString &text,
	const QLocale &locale = QLocale());

// Whether the first word looks like a web or mail address, which stays
// lowercase ("www.", "https://", "name@host", "site.com/...").
[[nodiscard]] bool LooksLikeAddress(const QString &word);

// Capitalizes the first letter typed into an empty field:
// - only a single typed character (key press or IME commit), never a
//   paste, a draft restore, setText() or an undo;
// - as its own undo step, so Ctrl+Z gives the lowercase letter back, and
//   after that the field is left alone until it is emptied again;
// - undone again (D2) while the first word turns out to be an address.
class AutoCapitalizer final : public QObject {
public:
	AutoCapitalizer(
		gsl::not_null<QTextEdit*> edit,
		std::function<bool()> enabled,
		std::function<QLocale()> locale = nullptr);

	// Applies pending work now (it is otherwise queued after the key
	// press that caused it). For tests.
	void flush();

protected:
	bool eventFilter(QObject *watched, QEvent *e) override;

private:
	void typed(const QString &text);
	void process();
	void replaceFirst(const QString &with);
	void contentsChanged(int position, int removed, int added);

	QPointer<QTextEdit> _edit;
	std::function<bool()> _enabled;
	std::function<QLocale()> _locale;
	QString _typed;
	bool _wasEmpty = false;
	bool _pending = false;
	bool _applying = false;
	bool _inKey = false;
	// What we put first (to revert for an address), while it stands.
	QString _capital;
	QString _original;
	// The user undid our capital: leave this text alone.
	bool _respectLowercase = false;
};

} // namespace History
