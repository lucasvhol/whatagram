// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/draft_highlighter.h"

#include "settings/settings_preferences.h"
#include "ui/spell_check.h"
#include "ui/wa_markup.h"
#include "ui/text/text_entity.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QPointer>
#include <QtCore/QSignalBlocker>
#include <QtCore/QTimer>
#include <QtGui/QAction>
#include <QtGui/QContextMenuEvent>
#include <QtGui/QAbstractTextDocumentLayout>
#include <QtGui/QFontDatabase>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPaintEvent>
#include <QtGui/QSyntaxHighlighter>
#include <QtGui/QTextBlock>
#include <QtGui/QTextCursor>
#include <QtGui/QTextDocument>
#include <QtGui/QTextLayout>
#include <QtWidgets/QMenu>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QTextEdit>

#include <algorithm>
#include <optional>

namespace History {
namespace {

using Checker = Ui::Whatagram::SpellChecker;
using Ui::Whatagram::WordRange;

constexpr auto kSuggestionsWaitMs = 400;

// The checker tells one listener about new answers, every field needs them.
// Called only while spelling is checked: it loads the dictionaries.
[[nodiscard]] rpl::producer<> SpellingAnswers() {
	static const auto stream = [] {
		const auto result = new rpl::event_stream<>();
		Checker::Instance().setUpdated([=] { result->fire({}); });
		return result;
	}();
	return stream->events();
}

// Under a mistake. Not Qt's own underline: that one is so thin and smoothed
// that little of its color is left.
void PaintWave(QPainter &p, QPointF from, double width) {
	const auto half = style::ConvertScaleExact(2.);
	const auto swing = style::ConvertScaleExact(2.2); // half of it is seen
	auto path = QPainterPath(from);
	auto up = true;
	for (auto x = 0.; x + half / 2. < width; x += half, up = !up) {
		path.quadTo(
			from + QPointF(x + half / 2., up ? -swing : swing),
			from + QPointF(x + half, 0.));
	}
	p.drawPath(path);
}

// Where a part of the line begins and ends. Next to text that runs the other
// way a cursor position has two places, so there it is what was drawn.
[[nodiscard]] std::pair<double, double> EdgesOf(
		const QTextLine &line,
		int from,
		int till,
		bool bothWays) {
	if (!bothWays) {
		return { line.cursorToX(from), line.cursorToX(till) };
	}
	auto rect = QRectF();
	for (const auto &run : line.glyphRuns(from, till - from)) {
		rect = rect.united(run.boundingRect());
	}
	return { rect.left(), rect.right() };
}

[[nodiscard]] bool HasRightToLeft(const QString &text) {
	return ranges::any_of(text, [](QChar ch) {
		return (ch.direction() == QChar::DirR) || (ch.direction() == QChar::DirAL);
	});
}

// The formatting is only in the layout and the lines under mistakes are only
// painted, neither is in the document: what is sent, saved and undone stays
// the plain text.
class DraftHighlighter final : public QSyntaxHighlighter {
public:
	DraftHighlighter(not_null<Ui::InputField*> field, Fn<std::vector<QString>()> names)
	: QSyntaxHighlighter(field->rawTextEdit()->document())
	, _field(field)
	, _edit(field->rawTextEdit().get())
	, _names(std::move(names)) {
		_refresh.setSingleShot(true);
		_edit->viewport()->installEventFilter(this);
		connect(document(), &QTextDocument::contentsChange, this, [=](int from, int removed, int added) {
			moveWrong(from, removed, added);
		});
		connect(document(), &QTextDocument::contentsChanged, this, [=] {
			_typing = true;
			if ((_formatting || _spelling) && !_refresh.isActive()) {
				_refresh.start(0);
			}
		});
		connect(_edit, &QTextEdit::cursorPositionChanged, this, [=] {
			// Moved without typing: the word that was typed is finished.
			if (_typing && !_refresh.isActive()) {
				finishWord();
			}
		});
		connect(&_refresh, &QTimer::timeout, this, [=] {
			refreshSpelling();
			if (_formatting) {
				// Also when only formats changed (the Formatting menu): the
				// overlay must be laid out again over the new char formats, or
				// a toggled tag stays invisible until the next keystroke.
				findSpans();
				apply();
			}
		});
	}

	void setFormatting(bool on) {
		if (_formatting != on) {
			_formatting = on;
			if (on) {
				findSpans();
			}
			apply();
		}
	}

	void setSpelling(bool on) {
		if (_spelling == on) {
			return;
		}
		_spelling = on;
		_answers.destroy();
		if (on) {
			SpellingAnswers() | rpl::on_next([=] {
				refreshSpelling();
			}, _answers);
		}
		refreshSpelling();
	}

	void finishWord() {
		_typing = false;
		refreshSpelling();
	}

	[[nodiscard]] std::optional<WordRange> wrongAt(int position) const {
		const auto i = ranges::find_if(_wrong, [&](const WordRange &word) {
			return (position >= word.offset) && (position <= word.offset + word.length);
		});
		return (i != end(_wrong)) ? std::make_optional(*i) : std::nullopt;
	}

protected:
	bool eventFilter(QObject *object, QEvent *e) override {
		if (e->type() != QEvent::Paint
			|| object != _edit->viewport()
			|| _painting
			|| _wrong.empty()) {
			return QSyntaxHighlighter::eventFilter(object, e);
		}
		// The field paints its text first.
		_painting = true;
		QCoreApplication::sendEvent(object, e);
		_painting = false;
		paintWrong(static_cast<QPaintEvent*>(e)->region());
		return true;
	}

private:
	void paintWrong(const QRegion &region) {
		auto p = QPainter(_edit->viewport());
		p.setClipRegion(region);
		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(QPen(
			st::attentionButtonFg->c,
			style::ConvertScaleExact(1.2),
			Qt::SolidLine,
			Qt::RoundCap,
			Qt::RoundJoin));
		p.setBrush(Qt::NoBrush);
		const auto scrolled = QPointF(
			_edit->horizontalScrollBar()->value(),
			_edit->verticalScrollBar()->value());
		const auto visible = QRectF(region.boundingRect());
		auto block = QTextBlock();
		auto geometry = QRectF();
		auto bothWays = false;
		for (const auto &word : _wrong) {
			if (!block.isValid() || !block.contains(word.offset)) {
				block = document()->findBlock(word.offset);
				if (!block.isValid() || !block.layout()) {
					continue;
				}
				geometry = document()->documentLayout()->blockBoundingRect(block).translated(-scrolled);
				bothWays = HasRightToLeft(block.text());
			}
			if (!block.layout() || !geometry.intersects(visible)) {
				continue;
			}
			const auto origin = geometry.topLeft();
			const auto till = std::min(
				word.offset + word.length - block.position(),
				block.length() - 1);
			// A word longer than a line is on several.
			for (auto i = word.offset - block.position(); i < till;) {
				const auto line = block.layout()->lineForTextPosition(i);
				const auto end = line.isValid()
					? std::min(till, line.textStart() + line.textLength())
					: i;
				if (end <= i) {
					break;
				}
				// Of a long text most is scrolled away. The wave reaches out of
				// its line, so it goes when the letters above it do.
				const auto top = origin.y() + line.y();
				if (top < visible.bottom()
					&& top + line.height() > visible.top()
					&& top + line.ascent() > 0) {
					const auto [a, b] = EdgesOf(line, i, end, bothWays);
					const auto under = line.y() + line.ascent() + style::ConvertScaleExact(3.);
					PaintWave(p, origin + QPointF(std::min(a, b), under), std::abs(b - a));
				}
				i = end;
			}
		}
	}

	// Until the text is checked again the lines stay with their words.
	void moveWrong(int from, int removed, int added) {
		if (removed == added) {
			return;
		}
		_wrong.erase(ranges::remove_if(_wrong, [&](const WordRange &word) {
			return (word.offset < from + removed) && (from < word.offset + word.length);
		}), end(_wrong));
		for (auto &word : _wrong) {
			if (word.offset >= from + removed) {
				word.offset += added - removed;
			}
		}
	}

	void refreshSpelling() {
		auto wrong = findWrong();
		const auto same = ranges::equal(wrong, _wrong, [](const WordRange &a, const WordRange &b) {
			return (a.offset == b.offset) && (a.length == b.length);
		});
		if (!same) {
			_wrong = std::move(wrong);
			_edit->viewport()->update();
		}
	}

	void apply() {
		const auto blocker = QSignalBlocker(document());
		rehighlight();
	}

	void findSpans() {
		const auto text = document()->toPlainText();
		if (text != _raw) {
			_raw = text;
			_spans = Ui::Whatagram::WhatsAppDraftSpans(_raw);
		}
	}

	enum class Code {
		None,
		Some,
		All,
	};
	// The field gives the tag of a ``` block only with the whole paragraph.
	[[nodiscard]] Code codeIn(int from, int till) const {
		const auto part = _field->getTextWithTagsPart(from, till);
		auto result = Code::None;
		for (const auto &tag : part.tags) {
			for (const auto &single : TextUtilities::SplitTags(tag.id)) {
				if (single.startsWith(Ui::InputField::kTagPre)) {
					return Code::All;
				} else if (single == Ui::InputField::kTagCode) {
					result = Code::Some;
				}
			}
		}
		return result;
	}

	// Formatted as code: the backticks are already gone from the text.
	void removeCode(std::vector<WordRange> &words) const {
		auto block = QTextBlock();
		auto code = Code::None;
		std::erase_if(words, [&](const WordRange &word) {
			if (!block.isValid() || !block.contains(word.offset)) {
				block = document()->findBlock(word.offset);
				code = codeIn(block.position(), block.position() + block.length() - 1);
			}
			return (code == Code::All)
				|| (code == Code::Some
					&& codeIn(word.offset, word.offset + word.length) != Code::None);
		});
	}

	// Not a text full of mistakes, but one in a language that Windows has no
	// dictionary for here. A word alone doesn't tell, so mistyped it isn't
	// marked: that is the price for not marking every "Obrigado!".
	[[nodiscard]] bool foreign(const QString &text, int wrong, int known) {
		using Fit = Checker::Fit;
		switch (Checker::Instance().fit(text)) {
		case Fit::Ours: _foreign = false; break;
		case Fit::Foreign: _foreign = true; break;
		case Fit::Unsure: _foreign = (wrong * 2 > known); break;
		case Fit::Unknown: break; // as it was, until the answer
		}
		return _foreign;
	}

	[[nodiscard]] std::vector<WordRange> findWrong() {
		if (!_spelling) {
			return {};
		}
		const auto text = document()->toPlainText();
		if (text.isEmpty()) {
			_foreign = true; // the next one is a new text
		}
		const auto cursor = _edit->textCursor().position();
		const auto names = namesIn(text);
		auto &checker = Checker::Instance();
		auto result = std::vector<WordRange>();
		auto known = 0;
		for (const auto &word : Ui::Whatagram::SpellWords(text)) {
			const auto till = word.offset + word.length;
			if (_typing && till == cursor) {
				continue; // still being typed
			}
			const auto named = ranges::any_of(names, [&](const WordRange &name) {
				return (word.offset < name.offset + name.length) && (name.offset < till);
			});
			if (named) {
				continue;
			}
			const auto state = checker.check(text.mid(word.offset, word.length));
			if (state == Checker::State::Unknown) {
				continue;
			}
			++known;
			if (state == Checker::State::Wrong) {
				result.push_back(word);
			}
		}
		if (!result.empty() && foreign(text, int(result.size()), known)) {
			result.clear();
		}
		removeCode(result);
		return result;
	}

	[[nodiscard]] std::vector<WordRange> namesIn(const QString &text) const {
		auto result = std::vector<WordRange>();
		for (const auto &name : _names ? _names() : std::vector<QString>()) {
			if (name.isEmpty()) {
				continue;
			}
			for (auto i = text.indexOf(name); i >= 0; i = text.indexOf(name, i + name.size())) {
				result.push_back({ int(i), int(name.size()) });
			}
		}
		return result;
	}

	void highlightBlock(const QString &text) override {
		if (text.isEmpty()) {
			return;
		}
		const auto offset = currentBlock().position();
		const auto change = [&](int from, int length, Fn<void(QTextCharFormat&)> with) {
			const auto till = std::min(int(text.size()), from + length - offset);
			for (auto i = std::max(0, from - offset); i < till; ++i) {
				if (text[i] != QChar::ObjectReplacementCharacter) {
					auto style = format(i);
					with(style);
					setFormat(i, 1, style);
				}
			}
		};
		if (_formatting) {
			for (const auto &span : _spans) {
				change(span.offset(), span.length(), [&](QTextCharFormat &style) {
					switch (span.type()) {
					case EntityType::Bold: style.setFontWeight(QFont::Bold); break;
					case EntityType::Italic: style.setFontItalic(true); break;
					case EntityType::StrikeOut: style.setFontStrikeOut(true); break;
					case EntityType::Code:
					case EntityType::Pre: style.setFontFamilies({ QFontDatabase::systemFont(QFontDatabase::FixedFont).family() }); break;
					case EntityType::Invalid: style.setForeground(st::windowSubTextFg->c); break;
					default: break;
					}
				});
			}
		}
	}

	const not_null<Ui::InputField*> _field;
	const not_null<QTextEdit*> _edit;
	const Fn<std::vector<QString>()> _names;
	bool _formatting = false;
	bool _spelling = false;
	bool _typing = false;
	bool _foreign = true; // shown only once it is known not to be
	bool _painting = false;
	QTimer _refresh;
	QString _raw;
	EntitiesInText _spans;
	std::vector<WordRange> _wrong;
	rpl::lifetime _answers;
};

// First in the menu of an underlined word: what it could have been.
void AddSuggestions(
		not_null<QTextEdit*> edit,
		not_null<DraftHighlighter*> highlighter,
		const Ui::InputField::ContextMenuRequest &request) {
	highlighter->finishWord();
	const auto position = (request.event->reason() == QContextMenuEvent::Mouse)
		? edit->cursorForPosition(edit->viewport()->mapFromGlobal(request.event->globalPos())).position()
		: edit->textCursor().position();
	const auto range = highlighter->wrongAt(position);
	if (!range) {
		return;
	}
	const auto word = edit->document()->toPlainText().mid(range->offset, range->length);
	const auto menu = QPointer<QMenu>(request.menu.get());
	const auto show = std::make_shared<Fn<void()>>(request.awaitAsyncWork());
	const auto fill = crl::guard(edit.get(), [=, range = *range](const std::optional<QStringList> &list) {
		const auto done = std::exchange(*show, nullptr);
		if (!done) {
			return; // it was shown without them
		} else if (menu) {
			const auto before = menu->actions().value(0);
			const auto add = [&](const QString &label, Fn<void()> callback) {
				const auto action = new QAction(QString(label).replace(u'&', u"&&"_q), menu);
				action->setEnabled(callback != nullptr);
				if (callback) {
					QObject::connect(action, &QAction::triggered, edit, std::move(callback));
				}
				menu->insertAction(before, action);
			};
			for (const auto &suggestion : list.value_or(QStringList())) {
				add(suggestion, [=] {
					auto cursor = QTextCursor(edit->document());
					cursor.setPosition(range.offset);
					cursor.setPosition(range.offset + range.length, QTextCursor::KeepAnchor);
					if (cursor.selectedText() == word) {
						cursor.insertText(suggestion);
					}
				});
			}
			if (list && list->isEmpty()) { // not when the answer is late
				add(u"No suggestions"_q, nullptr);
			}
			add(u"Add to dictionary"_q, [=] {
				Checker::Instance().addToDictionary(word);
			});
			menu->insertSeparator(before);
		}
		done();
	});
	Checker::Instance().suggestions(word, [=](QStringList list) { fill(std::move(list)); });
	QTimer::singleShot(kSuggestionsWaitMs, edit, [=] { fill(std::nullopt); });
}

} // namespace

void SetupDraftHighlighter(
		not_null<Ui::InputField*> field,
		Fn<std::vector<QString>()> names) {
	const auto edit = field->rawTextEdit().get();
	// Owned by the document, like every QSyntaxHighlighter.
	const auto highlighter = new DraftHighlighter(field, std::move(names));
	const auto apply = [=] {
		highlighter->setFormatting(Window::FormatAsYouType());
		highlighter->setSpelling(Window::CheckSpelling());
	};
	apply();
	Window::SettingsChanges() | rpl::on_next(apply, field->lifetime());
	field->addContextMenuHook([=](Ui::InputField::ContextMenuRequest request) {
		if (Window::CheckSpelling()) {
			AddSuggestions(edit, highlighter, request);
		}
	});
}

} // namespace History
