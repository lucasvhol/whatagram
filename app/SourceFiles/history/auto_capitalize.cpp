// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/auto_capitalize.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QTextBoundaryFinder>
#include <QtGui/QInputMethodEvent>
#include <QtGui/QKeyEvent>
#include <QtGui/QTextCursor>
#include <QtGui/QTextDocument>
#include <QtWidgets/QTextEdit>

namespace History {
namespace {

[[nodiscard]] int FirstGraphemeLength(const QString &text) {
	if (text.isEmpty()) {
		return 0;
	}
	auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
	const auto end = finder.toNextBoundary();
	return (end > 0) ? int(end) : 1;
}

[[nodiscard]] QString FirstWord(const QString &text) {
	auto length = 0;
	while (length < text.size() && !text.at(length).isSpace()) {
		++length;
	}
	return text.left(length);
}

// Typed text, not a control key (Ctrl+V, Ctrl+Z, Backspace, Enter...).
[[nodiscard]] bool IsTypedText(const QString &text) {
	if (text.isEmpty()) {
		return false;
	}
	for (const auto ch : text) {
		if (ch.category() == QChar::Other_Control) {
			return false;
		}
	}
	return true;
}

} // namespace

QString CapitalizedFirst(const QString &text, const QLocale &locale) {
	if (text.isEmpty()) {
		return text;
	}
	const auto high = text.at(0);
	const auto pair = high.isHighSurrogate()
		&& text.size() > 1
		&& text.at(1).isLowSurrogate();
	const auto code = pair
		? QChar::surrogateToUcs4(high, text.at(1))
		: char32_t(high.unicode());
	if (QChar::category(code) != QChar::Letter_Lowercase) {
		return text;
	}
	const auto language = locale.language();
	const auto dotted = (code == U'i')
		&& (language == QLocale::Turkish
			|| language == QLocale::Azerbaijani);
	const auto title = dotted ? U'İ' : QChar::toTitleCase(code);
	if (title == code) {
		return text;
	}
	return QString::fromUcs4(&title, 1) + text.mid(pair ? 2 : 1);
}

bool LooksLikeAddress(const QString &word) {
	const auto lower = word.toLower();
	if (lower.isEmpty()) {
		return false;
	}
	for (const auto prefix : {
			u"http:"_q, u"https:"_q, u"ftp:"_q, u"mailto:"_q,
			u"www."_q, u"tg:"_q, u"file:"_q }) {
		if (lower.startsWith(prefix)) {
			return true;
		}
	}
	if (lower.contains(u"://"_q)) {
		return true;
	}
	static const auto mail = QRegularExpression(
		u"^[^@\\s]+@[^@\\s]+$"_q);
	if (mail.match(lower).hasMatch()) {
		return true;
	}
	static const auto domain = QRegularExpression(
		u"^[a-z0-9-]+(\\.[a-z0-9-]+)*\\."
		"(com|net|org|io|dev|app|co|me|br|gov|edu|info|ai|gg|tv|ly|uk|de|pt)"
		"([/:?#].*)?$"_q);
	return domain.match(lower).hasMatch();
}

AutoCapitalizer::AutoCapitalizer(
	gsl::not_null<QTextEdit*> edit,
	std::function<bool()> enabled,
	std::function<QLocale()> locale)
: QObject(edit.get())
, _edit(edit.get())
, _enabled(std::move(enabled))
, _locale(std::move(locale)) {
	edit->installEventFilter(this);
	connect(
		edit->document(),
		&QTextDocument::contentsChange,
		this,
		[=](int position, int removed, int added) {
			contentsChanged(position, removed, added);
		});
}

bool AutoCapitalizer::eventFilter(QObject *watched, QEvent *e) {
	if (watched == _edit) {
		if (e->type() == QEvent::KeyPress) {
			typed(static_cast<QKeyEvent*>(e)->text());
		} else if (e->type() == QEvent::InputMethod) {
			const auto im = static_cast<QInputMethodEvent*>(e);
			if (im->preeditString().isEmpty()) {
				typed(im->commitString());
			}
		}
	}
	return QObject::eventFilter(watched, e);
}

void AutoCapitalizer::typed(const QString &text) {
	if (!IsTypedText(text) || !_edit) {
		return;
	}
	_inKey = true;
	if (!_pending) {
		// Keys typed before the queued pass runs keep the first one's
		// state: that is the one that may start the text.
		_typed = text;
		_wasEmpty = _edit->document()->isEmpty();
		_pending = true;
		QMetaObject::invokeMethod(this, [=] {
			if (_pending) {
				process();
			}
		}, Qt::QueuedConnection);
	}
}

void AutoCapitalizer::flush() {
	if (_pending) {
		process();
	}
}

void AutoCapitalizer::contentsChanged(int position, int removed, int added) {
	if (_applying || !_edit) {
		return;
	}
	const auto document = _edit->document();
	if (document->isEmpty()) {
		// Emptied (sent, cleared, deleted): a fresh start.
		_respectLowercase = false;
		_capital.clear();
		_original.clear();
		return;
	}
	if (_capital.isEmpty() || position >= _capital.size()) {
		return;
	}
	// Our capital was edited. Back to what was typed, not by typing (an
	// undo, or a correction): the user wants it lowercase.
	const auto text = document->toPlainText();
	if (!_inKey && text.startsWith(_original)) {
		_respectLowercase = true;
	}
	_capital.clear();
	_original.clear();
	Q_UNUSED(removed);
	Q_UNUSED(added);
}

void AutoCapitalizer::process() {
	_pending = false;
	_inKey = false;
	if (!_edit) {
		return;
	}
	const auto text = _edit->document()->toPlainText();
	if (!_capital.isEmpty()) {
		if (!text.startsWith(_capital)) {
			_capital.clear();
			_original.clear();
		} else if (LooksLikeAddress(FirstWord(text))) {
			// D2: "Www.site.com" goes back to "www.site.com".
			replaceFirst(_original);
			_capital.clear();
			_original.clear();
			return;
		} else if (FirstWord(text).size() < text.size()) {
			// The first word is done: nothing more to reconsider.
			_capital.clear();
			_original.clear();
		}
		return;
	}
	if (!_wasEmpty || _respectLowercase || !_enabled || !_enabled()) {
		return;
	}
	_wasEmpty = false;
	const auto length = FirstGraphemeLength(text);
	const auto first = text.left(length);
	if (first != _typed.left(length) || length != _typed.size()) {
		return;
	}
	if (LooksLikeAddress(FirstWord(text))) {
		return;
	}
	const auto locale = _locale ? _locale() : QLocale();
	const auto capital = CapitalizedFirst(first, locale);
	if (capital == first) {
		return;
	}
	_original = first;
	replaceFirst(capital);
	_capital = capital;
}

void AutoCapitalizer::replaceFirst(const QString &with) {
	const auto document = _edit->document();
	const auto length = _capital.isEmpty()
		? _original.size()
		: _capital.size();
	auto cursor = QTextCursor(document);
	cursor.setPosition(0);
	cursor.setPosition(length, QTextCursor::KeepAnchor);
	const auto format = cursor.charFormat();
	_applying = true;
	// Its own edit block: one undo step, never merged with the typing.
	cursor.beginEditBlock();
	cursor.insertText(with, format);
	cursor.endEditBlock();
	_applying = false;
}

} // namespace History
