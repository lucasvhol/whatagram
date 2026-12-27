// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef NOMINMAX
#define NOMINMAX
#endif // NOMINMAX

#include "ui/spell_check.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QLocale>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QStringView>
#include <QtCore/QThread>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#include <elscore.h>
#include <elssrvc.h>
#include <objbase.h>
#include <roapi.h>
#include <spellcheck.h>
#include <windows.system.userprofile.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>
#endif // Q_OS_WIN

namespace Ui::Whatagram {
namespace {

using namespace std::chrono_literals;

constexpr auto kSuggestionsLimit = 5;

// The start of a text tells its language, and typing on asks no more.
constexpr auto kFitLength = 2000;
constexpr auto kFitsLimit = 64;

// Results of a long text are shown as they come, but not one by one.
constexpr auto kDeliverEach = 100ms;

// How long quitting waits for a lookup that Windows doesn't finish.
constexpr auto kStopTimeout = 1000ms;

// ---- Words.

enum class Kind {
	Other,
	Letter,
	Mark, // a combining accent
	Digit,
	Joiner, // apostrophes, hyphens: part of a word between two letters
	Spoiler, // between two letters it makes a word not worth checking
};

struct Symbol {
	char32_t code = 0;
	int length = 1;
	Kind kind = Kind::Other;
};

[[nodiscard]] Kind KindOf(char32_t code) {
	switch (code) {
	case U'\'':
	case 0x2019: // right single quote, as an apostrophe
	case U'-':
	case 0x2010: // hyphen
	case 0x2011: // non-breaking hyphen
	case 0x00AD: // soft hyphen
	case 0x00B7: // Catalan "col·lecció"
	case 0x05F3: // Hebrew geresh, gershayim
	case 0x05F4:
	case 0x200C: // zero width (non-)joiner
	case 0x200D: return Kind::Joiner;
	case U'_':
	case QChar::ObjectReplacementCharacter: return Kind::Spoiler;
	}
	return QChar::isLetter(code)
		? Kind::Letter
		: QChar::isMark(code)
		? Kind::Mark
		: QChar::isNumber(code)
		? Kind::Digit
		: Kind::Other;
}

[[nodiscard]] Symbol SymbolAt(QStringView text, int i) {
	if (i >= text.size()) {
		return {};
	}
	const auto ch = text[i];
	if (ch.isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
		const auto code = QChar::surrogateToUcs4(ch, text[i + 1]);
		return { code, 2, KindOf(code) };
	}
	return { ch.unicode(), 1, KindOf(ch.unicode()) };
}

[[nodiscard]] bool InWord(Kind kind) {
	return (kind == Kind::Letter) || (kind == Kind::Digit);
}

// Without a dictionary to split them, a whole phrase would be one word.
[[nodiscard]] bool WrittenWithoutSpaces(char32_t code) {
	if (code < 0x0E00) {
		return false;
	}
	switch (QChar::script(code)) {
	case QChar::Script_Thai:
	case QChar::Script_Lao:
	case QChar::Script_Myanmar:
	case QChar::Script_Khmer:
	case QChar::Script_Han:
	case QChar::Script_Hiragana:
	case QChar::Script_Katakana:
	case QChar::Script_Bopomofo: return true;
	default: return false;
	}
}

// Whether "name.ending" is an address or a file and not two sentences
// without a space between them.
[[nodiscard]] bool KnownEnding(QStringView ending) {
	static constexpr auto kKnown = std::array{
		u"apk", u"app", u"biz", u"blog", u"cloud", u"club", u"com", u"csv",
		u"dev", u"doc", u"docx", u"edu", u"exe", u"gif", u"gov", u"html",
		u"info", u"jpeg", u"jpg", u"link", u"live", u"mil", u"mkv", u"mov",
		u"net", u"news", u"odt", u"online", u"org", u"page", u"pdf", u"png",
		u"ppt", u"pptx", u"rar", u"shop", u"site", u"store", u"tech", u"txt",
		u"wav", u"webp", u"wiki", u"xls", u"xlsx", u"xyz", u"zip",
	};
	auto lower = 0;
	auto upper = 0;
	for (const auto ch : ending) {
		if (ch >= u'a' && ch <= u'z') {
			++lower;
		} else if (ch >= u'A' && ch <= u'Z') {
			++upper;
		} else {
			return false;
		}
	}
	if (lower && upper) {
		return false; // "Fim.Eu vou"
	}
	return (ending.size() == 2) // the countries
		|| std::any_of(begin(kKnown), end(kKnown), [&](const char16_t *known) {
			return !ending.compare(QStringView(known), Qt::CaseInsensitive);
		});
}

[[nodiscard]] bool LooksLikeHost(QStringView run) {
	const auto dot = run.lastIndexOf(u'.');
	return (dot > 0)
		&& !run.contains(u"..")
		&& KnownEnding(run.mid(dot + 1));
}

// Ranges in the order of the text, never one over another.
class SkipFinder final {
public:
	explicit SkipFinder(QStringView text) : _text(text), _size(int(text.size())) {
	}

	[[nodiscard]] std::vector<WordRange> find() {
		auto i = 0;
		while (i < _size) {
			const auto symbol = SymbolAt(_text, i);
			auto till = i;
			if (symbol.code == U'`') {
				till = codeEnd(i);
			} else if ((symbol.code == U'@' || symbol.code == U'#')
				&& InWord(SymbolAt(_text, i + 1).kind)) {
				till = runEnd(i + 1, (symbol.code == U'@') ? u"._-" : u"_-");
			} else if (InWord(symbol.kind)) {
				const auto end = runEnd(i, u"._%+-");
				till = addressEnd(i, end);
				if (till == i) {
					i = end;
					continue;
				}
			}
			if (till > i) {
				_result.push_back({ i, till - i });
				i = till;
			} else {
				i += symbol.length;
			}
		}
		return std::move(_result);
	}

private:
	[[nodiscard]] QChar at(int i) const {
		return (i >= 0 && i < _size) ? _text[i] : QChar();
	}

	// The same rules as in ui/wa_markup.cpp: what is shown as code while it
	// is typed is what isn't checked.
	[[nodiscard]] int codeEnd(int from) {
		const auto fence = QStringView(u"```");
		if (!_noFence && _text.mid(from).startsWith(fence)) {
			const auto close = int(_text.indexOf(fence, from + 3));
			if (close < 0) {
				_noFence = true;
			} else {
				return close + 3;
			}
		}
		if (from < _noCodeTill
			|| at(from - 1).isLetterOrNumber()
			|| from + 1 >= _size
			|| at(from + 1).isSpace()
			|| at(from + 1) == u'`') {
			return from;
		}
		auto i = from + 2;
		for (; i < _size && _text[i] != u'\n'; ++i) {
			if (_text[i] == u'`'
				&& !_text[i - 1].isSpace()
				&& !at(i + 1).isLetterOrNumber()) {
				return i + 1;
			}
		}
		_noCodeTill = i; // don't look again from each ` of the line
		return from;
	}

	[[nodiscard]] int runEnd(int i, QStringView also) const {
		while (i < _size) {
			const auto symbol = SymbolAt(_text, i);
			if (!InWord(symbol.kind)
				&& symbol.kind != Kind::Mark
				&& !also.contains(_text[i])) {
				break;
			}
			i += symbol.length;
		}
		return i;
	}

	[[nodiscard]] int spaceAfter(int i) const {
		while (i < _size
			&& !_text[i].isSpace()
			&& _text[i] != QChar::ObjectReplacementCharacter
			&& _text[i] != u'"'
			&& _text[i] != u'<'
			&& _text[i] != u'>') {
			++i;
		}
		return i;
	}

	// Where the link or e-mail address that starts with this run ends, or
	// `from` if it isn't one.
	[[nodiscard]] int addressEnd(int from, int end) const {
		const auto run = _text.mid(from, end - from);
		const auto rest = _text.mid(end);
		if (rest.startsWith(u"://")
			|| (run.size() > 4 && run.startsWith(u"www.", Qt::CaseInsensitive))
			|| (rest.startsWith(u':') && !run.compare(u"mailto", Qt::CaseInsensitive))) {
			return spaceAfter(end);
		} else if (rest.startsWith(u'@') && InWord(SymbolAt(_text, end + 1).kind)) {
			return runEnd(end + 1, u"._-");
		}
		auto host = run;
		while (!host.isEmpty() && QStringView(u"._%+-").contains(host.back())) {
			host.chop(1);
		}
		if (!LooksLikeHost(host)) {
			return from;
		}
		const auto next = at(end);
		const auto more = (host.size() == run.size())
			&& (next == u'/'
				|| next == u'?'
				|| next == u'#'
				|| (next == u':' && at(end + 1).isDigit()));
		return more ? spaceAfter(end) : end;
	}

	const QStringView _text;
	const int _size = 0;
	std::vector<WordRange> _result;
	bool _noFence = false;
	int _noCodeTill = 0;
};

// ---- Lookups.

[[nodiscard]] bool Curly(const QString &word) {
	return word.contains(QChar(0x2019));
}

// One spelling for what is the same word, however it was typed.
[[nodiscard]] QString Plain(const QString &word) {
	const auto special = [](QChar ch) {
		return ch.unicode() == 0x00AD || ch.unicode() >= 0x0300;
	};
	if (std::none_of(word.begin(), word.end(), special)) {
		return word;
	}
	auto result = word.normalized(QString::NormalizationForm_C);
	result.remove(QChar(0x00AD));
	result.replace(QChar(0x2019), u'\'');
	result.replace(QChar(0x2010), u'-');
	result.replace(QChar(0x2011), u'-');
	return result;
}

[[nodiscard]] QChar::Script ScriptOf(const QString &word) {
	const auto text = QStringView(word);
	for (auto i = 0; i < int(text.size());) {
		const auto symbol = SymbolAt(text, i);
		const auto script = QChar::script(symbol.code);
		if (symbol.kind == Kind::Letter
			&& script != QChar::Script_Common
			&& script != QChar::Script_Inherited) {
			return script;
		}
		i += symbol.length;
	}
	return QChar::Script_Unknown;
}

// Unknown for a language this doesn't list: it is asked about every word.
[[nodiscard]] QChar::Script ScriptOfLanguage(const QString &tag) {
	switch (QLocale(tag).script()) {
	case QLocale::LatinScript: return QChar::Script_Latin;
	case QLocale::CyrillicScript: return QChar::Script_Cyrillic;
	case QLocale::GreekScript: return QChar::Script_Greek;
	case QLocale::HebrewScript: return QChar::Script_Hebrew;
	case QLocale::ArabicScript: return QChar::Script_Arabic;
	case QLocale::ArmenianScript: return QChar::Script_Armenian;
	case QLocale::GeorgianScript: return QChar::Script_Georgian;
	case QLocale::DevanagariScript: return QChar::Script_Devanagari;
	case QLocale::BengaliScript: return QChar::Script_Bengali;
	case QLocale::GurmukhiScript: return QChar::Script_Gurmukhi;
	case QLocale::GujaratiScript: return QChar::Script_Gujarati;
	case QLocale::OriyaScript: return QChar::Script_Oriya;
	case QLocale::TamilScript: return QChar::Script_Tamil;
	case QLocale::TeluguScript: return QChar::Script_Telugu;
	case QLocale::KannadaScript: return QChar::Script_Kannada;
	case QLocale::MalayalamScript: return QChar::Script_Malayalam;
	case QLocale::SinhalaScript: return QChar::Script_Sinhala;
	case QLocale::EthiopicScript: return QChar::Script_Ethiopic;
	case QLocale::KoreanScript: return QChar::Script_Hangul;
	default: return QChar::Script_Unknown;
	}
}

// All the languages as one. Background thread only.
class Speller final {
public:
	explicit Speller(SpellChecker::Languages languages) {
		for (auto &language : languages) {
			const auto tag = language->tag();
			_tags.push_back(tag);
			_entries.push_back({ std::move(language), ScriptOfLanguage(tag) });
		}
	}

	[[nodiscard]] const QStringList &tags() const {
		return _tags;
	}

	[[nodiscard]] bool right(const QString &word) {
		if (_added.contains(word)) {
			return true;
		}
		// A word that nobody here can judge isn't wrong: an English checker
		// alone would underline everything written in Russian.
		auto judged = false;
		for (const auto language : languagesFor(word)) {
			if (const auto mistakes = language->mistakes(word)) {
				if (mistakes->empty()) {
					return true;
				}
				judged = true;
			}
		}
		return !judged;
	}

	// The best of each language first, then the second ones, and so on.
	[[nodiscard]] QStringList suggestions(const QString &word) {
		auto lists = std::vector<QStringList>();
		auto longest = qsizetype(0);
		for (const auto language : languagesFor(word)) {
			lists.push_back(suggestions(language, word));
			longest = std::max(longest, lists.back().size());
		}
		auto result = QStringList();
		for (auto i = qsizetype(0); i != longest; ++i) {
			for (const auto &list : lists) {
				if (i < list.size() && list[i] != word && !result.contains(list[i])) {
					result.push_back(list[i]);
					if (result.size() == kSuggestionsLimit) {
						return result;
					}
				}
			}
		}
		return result;
	}

	void add(const QString &word) {
		// Once: any language that accepts a word makes it right.
		if (const auto languages = languagesFor(word); !languages.empty()) {
			languages.front()->add(word);
		}
		_added.insert(word);
	}

private:
	struct Entry {
		std::unique_ptr<SpellLanguage> language;
		QChar::Script script = QChar::Script_Unknown;
	};

	[[nodiscard]] std::vector<SpellLanguage*> languagesFor(const QString &word) const {
		const auto script = ScriptOf(word);
		auto result = std::vector<SpellLanguage*>();
		for (const auto &entry : _entries) {
			if (entry.script == QChar::Script_Unknown || entry.script == script) {
				result.push_back(entry.language.get());
			}
		}
		return result;
	}

	// Only a part of the word may be wrong, and the suggestions are for that
	// part alone ("known" for "well-knwon"): the rest is put back.
	[[nodiscard]] QStringList suggestions(SpellLanguage *language, const QString &word) {
		const auto mistakes = language->mistakes(word);
		if (!mistakes || mistakes->empty()) {
			return {};
		}
		auto base = word;
		for (auto i = mistakes->size() - 1; i != 0; --i) {
			const auto &part = (*mistakes)[i];
			const auto best = language->suggestions(word.mid(part.offset, part.length));
			if (!best.isEmpty()) {
				base.replace(part.offset, part.length, best.front());
			}
		}
		const auto &first = mistakes->front();
		auto result = language->suggestions(word.mid(first.offset, first.length));
		for (auto &suggestion : result) {
			suggestion = base.left(first.offset)
				+ suggestion
				+ base.mid(first.offset + first.length);
		}
		return result;
	}

	std::vector<Entry> _entries;
	QStringList _tags;
	QSet<QString> _added; // even if Windows couldn't save them
};

// ---- The language of a text.

[[nodiscard]] QString MainLanguage(const QString &tag) {
	return tag.section(u'-', 0, 0).toLower();
}

// A short text in one of them is often taken for another one.
[[nodiscard]] bool LookAlike(const QString &a, const QString &b) {
	static const auto groups = std::array{
		QStringLiteral("pt gl es ca it"),
		QStringLiteral("da nb nn no sv"),
		QStringLiteral("hr bs sr sl"),
		QStringLiteral("ru uk be bg"),
		QStringLiteral("cs sk"),
		QStringLiteral("nl af"),
		QStringLiteral("id ms"),
	};
	return std::any_of(groups.begin(), groups.end(), [&](const QString &group) {
		const auto list = group.split(u' ');
		return list.contains(a) && list.contains(b);
	});
}

[[nodiscard]] SpellChecker::Fit FitOf(const QStringList &found, const QStringList &ours) {
	using Fit = SpellChecker::Fit;
	if (found.isEmpty()) {
		return Fit::Unsure;
	}
	const auto language = MainLanguage(found.front());
	auto result = Fit::Foreign;
	for (const auto &tag : ours) {
		const auto our = MainLanguage(tag);
		if (our == language) {
			return Fit::Ours;
		} else if (LookAlike(our, language)) {
			result = Fit::Unsure;
		}
	}
	return result;
}

// ---- Windows.

#ifdef Q_OS_WIN

using Microsoft::WRL::ComPtr;

// The spell checker is a free-threaded class, and a thread without a message
// loop must not be a single-threaded apartment: it would block broadcasts.
class ComApartment final {
public:
	ComApartment() : _entered(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
	}
	ComApartment(const ComApartment &) = delete;
	ComApartment &operator=(const ComApartment &) = delete;
	~ComApartment() {
		if (_entered) {
			CoUninitialize();
		}
	}

private:
	const bool _entered = false;
};

[[nodiscard]] const wchar_t *Wide(const QString &text) {
	return reinterpret_cast<const wchar_t*>(text.utf16());
}

[[nodiscard]] QString TakeString(LPWSTR value) {
	const auto result = value ? QString::fromWCharArray(value) : QString();
	CoTaskMemFree(value);
	return result;
}

class WindowsLanguage final : public SpellLanguage {
public:
	WindowsLanguage(
		std::shared_ptr<ComApartment> apartment,
		ComPtr<ISpellChecker> checker,
		const QString &tag)
	: _apartment(std::move(apartment))
	, _checker(std::move(checker))
	, _tag(tag) {
	}

	QString tag() const override {
		return _tag;
	}

	std::optional<std::vector<WordRange>> mistakes(const QString &word) override {
		auto errors = ComPtr<IEnumSpellingError>();
		if (FAILED(_checker->Check(Wide(word), &errors)) || !errors) {
			return std::nullopt;
		}
		auto result = std::vector<WordRange>();
		auto error = ComPtr<ISpellingError>();
		while (errors->Next(error.ReleaseAndGetAddressOf()) == S_OK) {
			auto start = ULONG();
			auto length = ULONG();
			if (FAILED(error->get_StartIndex(&start))
				|| FAILED(error->get_Length(&length))
				|| start + length > ULONG(word.size())) {
				return std::nullopt;
			}
			result.push_back({ int(start), int(length) });
		}
		return result;
	}

	QStringList suggestions(const QString &part) override {
		auto list = ComPtr<IEnumString>();
		if (FAILED(_checker->Suggest(Wide(part), &list)) || !list) {
			return {};
		}
		auto result = QStringList();
		auto value = LPOLESTR();
		// One more than needed: the word itself may be among them.
		while (result.size() <= kSuggestionsLimit && list->Next(1, &value, nullptr) == S_OK) {
			result.push_back(TakeString(std::exchange(value, nullptr)));
		}
		return result;
	}

	void add(const QString &word) override {
		_checker->Add(Wide(word));
	}

private:
	const std::shared_ptr<ComApartment> _apartment; // outlives the checker
	const ComPtr<ISpellChecker> _checker;
	const QString _tag;
};

// Settings > Time & language > Language & region, in the user's order.
[[nodiscard]] QStringList PreferredLanguages() {
	using namespace ABI::Windows::System::UserProfile;
	using Microsoft::WRL::Wrappers::HString;
	using Microsoft::WRL::Wrappers::HStringReference;

	auto result = QStringList();
	auto statics = ComPtr<IGlobalizationPreferencesStatics>();
	auto list = ComPtr<ABI::Windows::Foundation::Collections::IVectorView<HSTRING>>();
	auto count = 0U;
	if (FAILED(RoGetActivationFactory(
			HStringReference(RuntimeClass_Windows_System_UserProfile_GlobalizationPreferences).Get(),
			IID_PPV_ARGS(&statics)))
		|| FAILED(statics->get_Languages(&list))
		|| FAILED(list->get_Size(&count))) {
		return result;
	}
	for (auto i = 0U; i != count; ++i) {
		auto value = HString();
		if (SUCCEEDED(list->GetAt(i, value.GetAddressOf()))) {
			auto length = UINT32();
			const auto data = value.GetRawBuffer(&length);
			result.push_back(QString::fromWCharArray(data, int(length)));
		}
	}
	return result;
}

[[nodiscard]] QStringList DisplayLanguages() {
	auto count = ULONG();
	auto size = ULONG();
	if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) || !size) {
		return {};
	}
	auto buffer = std::vector<wchar_t>(size);
	if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &size)) {
		return {};
	}
	return QString::fromWCharArray(buffer.data(), int(size)).split(QChar(0), Qt::SkipEmptyParts);
}

[[nodiscard]] QStringList KeyboardLanguages() {
	auto layouts = std::vector<HKL>(std::max(GetKeyboardLayoutList(0, nullptr), 0));
	layouts.resize(std::max(GetKeyboardLayoutList(int(layouts.size()), layouts.data()), 0));
	auto result = QStringList();
	for (const auto layout : layouts) {
		const auto language = LOWORD(reinterpret_cast<quintptr>(layout));
		wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
		if (LCIDToLocaleName(MAKELCID(language, SORT_DEFAULT), name, LOCALE_NAME_MAX_LENGTH, 0)) {
			result.push_back(QString::fromWCharArray(name));
		}
	}
	return result;
}

[[nodiscard]] SpellChecker::Languages OpenWindowsLanguages() {
	const auto apartment = std::make_shared<ComApartment>();
	auto factory = ComPtr<ISpellCheckerFactory>();
	if (FAILED(CoCreateInstance(
			__uuidof(SpellCheckerFactory),
			nullptr,
			CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(&factory)))) {
		return {};
	}
	auto result = SpellChecker::Languages();
	auto opened = QStringList();
	for (const auto &wanted : DisplayLanguages() + PreferredLanguages() + KeyboardLanguages()) {
		auto supported = BOOL(FALSE);
		auto checker = ComPtr<ISpellChecker>();
		auto value = LPWSTR();
		if (FAILED(factory->IsSupported(Wide(wanted), &supported))
			|| !supported
			|| FAILED(factory->CreateSpellChecker(Wide(wanted), &checker))
			|| FAILED(checker->get_LanguageTag(&value))) {
			continue;
		}
		// Windows gives the closest one it has: en-ZA and en-GB may both be
		// answered with the en-US checker.
		const auto tag = TakeString(value);
		if (!opened.contains(tag, Qt::CaseInsensitive)) {
			opened.push_back(tag);
			result.push_back(std::make_unique<WindowsLanguage>(apartment, std::move(checker), tag));
		}
	}
	return result;
}

// Windows' own language detection: on this computer, under a millisecond.
class WindowsDetector final {
public:
	WindowsDetector() {
		auto guid = ELS_GUID_LANGUAGE_DETECTION;
		auto options = MAPPING_ENUM_OPTIONS();
		options.Size = sizeof(options);
		options.pGuid = &guid;
		if (FAILED(MappingGetServices(&options, &_services, &_count))) {
			_services = nullptr;
			_count = 0;
		}
	}
	WindowsDetector(const WindowsDetector &) = delete;
	WindowsDetector &operator=(const WindowsDetector &) = delete;
	~WindowsDetector() {
		if (_services) {
			MappingFreeServices(_services);
		}
	}

	[[nodiscard]] QStringList detect(const QString &text) const {
		auto result = QStringList();
		auto bag = MAPPING_PROPERTY_BAG();
		bag.Size = sizeof(bag);
		if (!_count || text.isEmpty() || FAILED(MappingRecognizeText(
				_services,
				Wide(text),
				DWORD(text.size()),
				0,
				nullptr,
				&bag))) {
			return result;
		}
		if (bag.dwRangesCount > 0 && bag.prgResultRanges[0].pData) {
			// One after another, with an empty one at the end.
			auto from = static_cast<const wchar_t*>(bag.prgResultRanges[0].pData);
			while (*from) {
				result.push_back(QString::fromWCharArray(from));
				from += result.back().size() + 1;
			}
		}
		MappingFreePropertyBag(&bag);
		return result;
	}

private:
	PMAPPING_SERVICE_INFO _services = nullptr;
	DWORD _count = 0;
};

[[nodiscard]] SpellChecker::Detect DetectWithWindows() {
	// Made by the first text, on the thread that asks.
	return [detector = std::shared_ptr<WindowsDetector>()](const QString &text) mutable {
		if (!detector) {
			detector = std::make_shared<WindowsDetector>();
		}
		return detector->detect(text);
	};
}

#endif // Q_OS_WIN

void NameThisThread() {
#ifdef Q_OS_WIN
	SetThreadDescription(GetCurrentThread(), L"Spell checker");
#endif // Q_OS_WIN
}

} // namespace

std::vector<WordRange> SpellWords(const QString &text) {
	const auto view = QStringView(text);
	const auto size = int(view.size());
	const auto skips = SkipFinder(view).find();
	auto skip = skips.begin();
	auto result = std::vector<WordRange>();
	for (auto i = 0; i < size;) {
		while (skip != skips.end() && skip->offset + skip->length <= i) {
			++skip;
		}
		if (skip != skips.end() && skip->offset <= i) {
			i = skip->offset + skip->length;
			continue;
		}
		auto symbol = SymbolAt(view, i);
		if (!InWord(symbol.kind)) {
			i += symbol.length;
			continue;
		}
		const auto from = i;
		auto till = i;
		auto letters = 0;
		auto lower = false;
		auto upper = false;
		auto spoiled = false;
		while (i < size) {
			symbol = SymbolAt(view, i);
			if (symbol.kind == Kind::Letter) {
				++letters;
				lower = lower || QChar::isLower(symbol.code);
				upper = upper || QChar::isUpper(symbol.code);
				spoiled = spoiled || WrittenWithoutSpaces(symbol.code);
			} else if (symbol.kind == Kind::Digit) {
				spoiled = true;
			} else if (symbol.kind == Kind::Joiner) {
				if (!InWord(SymbolAt(view, i + 1).kind)) {
					break;
				}
			} else if (symbol.kind == Kind::Spoiler) {
				auto next = i + 1;
				while (SymbolAt(view, next).kind == Kind::Spoiler) {
					++next;
				}
				if (!InWord(SymbolAt(view, next).kind)) {
					i = next;
					break;
				}
				spoiled = true;
				i = next;
				continue;
			} else if (symbol.kind == Kind::Other) {
				break;
			}
			i += symbol.length;
			till = i;
		}
		// "l'example.com": the word goes into the address.
		const auto skipped = (skip != skips.end()) && (skip->offset < till);
		if (!skipped && !spoiled && letters > 1 && (lower || !upper)) {
			result.push_back({ from, till - from });
		}
	}
	return result;
}

// What both threads use. The background thread keeps it alive by itself, so
// it can be left behind if Windows doesn't answer.
struct SpellChecker::Shared {
	enum class Type {
		Check,
		Fit,
		Suggest,
		Add,
	};
	struct Job {
		Type type = Type::Check;
		QString word;
		int id = 0;
	};
	struct Results {
		std::optional<QStringList> languages;
		std::vector<std::pair<QString, bool>> words;
		std::vector<std::pair<QString, SpellChecker::Fit>> fits;
		std::vector<std::pair<int, QStringList>> suggestions;
		QStringList added;

		[[nodiscard]] bool empty() const {
			return !languages
				&& words.empty()
				&& fits.empty()
				&& suggestions.empty()
				&& added.isEmpty();
		}
	};

	std::mutex mutex;
	std::condition_variable wake;
	std::condition_variable ended;
	std::deque<Job> urgent; // somebody waits for these
	std::deque<Job> checks;
	Results results;
	SpellChecker *owner = nullptr; // these two: null once stopped
	QObject *receiver = nullptr;
	bool posted = false;
	bool stopping = false;
	bool finished = false;
	std::thread thread; // main thread only

	void queue(Job job) {
		{
			const auto lock = std::lock_guard(mutex);
			((job.type == Type::Check) ? checks : urgent).push_back(std::move(job));
		}
		wake.notify_one();
	}

	// Under the mutex, so the receiver can't be destroyed meanwhile.
	void post() {
		if (!receiver || posted || results.empty()) {
			return;
		}
		posted = true;
		QMetaObject::invokeMethod(receiver, [owner = owner] {
			owner->deliver();
		}, Qt::QueuedConnection);
	}

	void run(const std::function<Languages()> &open, Detect detect) {
		using Clock = std::chrono::steady_clock;

		NameThisThread();
		auto speller = std::make_unique<Speller>(open ? open() : Languages());

		auto lock = std::unique_lock(mutex);
		results.languages = speller->tags();
		auto deliverAt = Clock::now() + kDeliverEach;
		while (!stopping) {
			if (urgent.empty() && checks.empty()) {
				post();
				wake.wait(lock, [&] {
					return stopping || !urgent.empty() || !checks.empty();
				});
				deliverAt = Clock::now() + kDeliverEach;
				continue;
			}
			auto &jobs = urgent.empty() ? checks : urgent;
			const auto job = std::move(jobs.front());
			jobs.pop_front();

			lock.unlock();
			auto right = false;
			auto suggestions = QStringList();
			auto fit = SpellChecker::Fit::Unsure;
			const auto idle = speller->tags().isEmpty();
			if (job.type == Type::Suggest) {
				suggestions = speller->suggestions(job.word);
			} else if (idle) {
				// Nobody to ask: the words stay Unknown.
			} else if (job.type == Type::Fit) {
				fit = FitOf(detect ? detect(job.word) : QStringList(), speller->tags());
			} else if (job.type == Type::Add) {
				speller->add(job.word);
			} else {
				right = speller->right(job.word);
			}
			lock.lock();

			if (job.type == Type::Suggest) {
				results.suggestions.emplace_back(job.id, std::move(suggestions));
			} else if (idle) {
				continue;
			} else if (job.type == Type::Fit) {
				results.fits.emplace_back(job.word, fit);
			} else if (job.type == Type::Add) {
				results.added.push_back(job.word);
			} else {
				results.words.emplace_back(job.word, right);
			}
			if (job.type != Type::Check || Clock::now() >= deliverAt) {
				post();
				deliverAt = Clock::now() + kDeliverEach;
			}
		}
		lock.unlock();
		detect = nullptr; // Windows' objects go before the thread does
		speller = nullptr;
		lock.lock();
		finished = true;
		ended.notify_all();
	}
};

SpellChecker &SpellChecker::Instance() {
	// Never deleted, only stopped: what is destroyed after the QApplication
	// may still ask it something.
	static const auto result = [] {
		const auto created = new SpellChecker();
		qAddPostRoutine([] { Instance().stop(); });
		// For exit() with the QApplication still there. Windows kills the
		// thread then, and if it held a lock, skips the rest of the exit.
		std::atexit([] { Instance().stop(); });
		return created;
	}();
	return *result;
}

SpellChecker::SpellChecker(
	std::function<Languages()> open,
	int cacheLimit,
	Detect detect)
: _shared(std::make_shared<Shared>())
, _receiver(std::make_unique<QObject>())
, _halfLimit(std::max(cacheLimit / 2, 1)) {
#ifdef Q_OS_WIN
	if (!open && !detect) {
		detect = DetectWithWindows();
	}
	if (!open) {
		open = OpenWindowsLanguages;
	}
#endif // Q_OS_WIN
	_shared->owner = this;
	_shared->receiver = _receiver.get();
	_shared->thread = std::thread([
		shared = _shared,
		open = std::move(open),
		detect = std::move(detect)
	]() mutable {
		shared->run(open, std::move(detect));
	});
}

SpellChecker::~SpellChecker() {
	stop();
}

void SpellChecker::stop() {
	if (!_shared) {
		return;
	}
	const auto shared = std::exchange(_shared, nullptr);
	{
		auto lock = std::unique_lock(shared->mutex);
		shared->stopping = true;
		shared->owner = nullptr;
		shared->receiver = nullptr;
		shared->checks.clear();
		shared->urgent.clear();
		shared->wake.notify_all();
		if (shared->ended.wait_for(lock, kStopTimeout, [&] { return shared->finished; })) {
			lock.unlock();
			shared->thread.join();
		} else {
			// It touches nothing but `shared`, so it may end whenever it can.
			shared->thread.detach();
		}
	}
	_receiver = nullptr; // with the delivery that may be on its way
	_updated = nullptr;
	_waiting.clear();
	_asked.clear();
	_fits.clear();
	_recent.clear();
	_older.clear();
	_languages.clear();
}

SpellChecker::State SpellChecker::check(const QString &word) {
	Q_ASSERT(!_receiver || QThread::currentThread() == _receiver->thread());

	if (!_shared || word.isEmpty() || (_known && !available())) {
		return State::Unknown;
	}
	auto key = Plain(word);
	if (const auto i = _recent.constFind(key); i != _recent.cend()) {
		return *i ? State::Right : State::Wrong;
	} else if (const auto j = _older.constFind(key); j != _older.cend()) {
		const auto right = *j;
		remember(key, right);
		return right ? State::Right : State::Wrong;
	}
	if (!_asked.contains(key)) {
		key.detach(); // it may be a view of the text (fromRawData)
		_asked.insert(key);
		_shared->queue({ Shared::Type::Check, key });
	}
	return State::Unknown;
}

SpellChecker::Fit SpellChecker::fit(const QString &text) {
	Q_ASSERT(!_receiver || QThread::currentThread() == _receiver->thread());

	if (!_shared || (_known && !available())) {
		return Fit::Unknown;
	}
	auto key = text.left(kFitLength);
	if (const auto i = _fits.constFind(key); i != _fits.cend()) {
		return *i;
	} else if (_fits.size() >= kFitsLimit) {
		_fits.clear();
	}
	key.detach();
	_fits.insert(key, Fit::Unknown);
	_shared->queue({ Shared::Type::Fit, key });
	return Fit::Unknown;
}

void SpellChecker::setUpdated(std::function<void()> callback) {
	_updated = std::move(callback);
}

void SpellChecker::suggestions(const QString &word, std::function<void(QStringList)> done) {
	if (!_shared || !done) {
		return;
	}
	auto key = Plain(word);
	key.detach();
	// The callback stays on this thread, with whatever it holds.
	const auto id = ++_lastId;
	_waiting.insert(id, { std::move(done), Curly(word) });
	_shared->queue({ Shared::Type::Suggest, key, id });
}

void SpellChecker::addToDictionary(const QString &word) {
	if (!_shared || word.isEmpty()) {
		return;
	}
	auto key = Plain(word);
	key.detach();
	_shared->queue({ Shared::Type::Add, key });
}

void SpellChecker::deliver() {
	auto results = Shared::Results();
	{
		const auto lock = std::lock_guard(_shared->mutex);
		results = std::exchange(_shared->results, {});
		_shared->posted = false;
	}
	auto changed = !results.words.empty()
		|| !results.fits.empty()
		|| !results.added.isEmpty();
	if (results.languages) {
		_known = true;
		_languages = *results.languages;
		changed = changed || available();
		if (!available()) {
			_asked.clear();
			_fits.clear();
		}
	}
	for (const auto &[text, fit] : results.fits) {
		_fits.insert(text, fit);
	}
	for (const auto &[word, right] : results.words) {
		_asked.remove(word);
		remember(word, right);
	}
	for (const auto &word : std::as_const(results.added)) {
		forgetWrongWith(word);
		remember(word, true);
	}

	// Any of these may destroy this object.
	const auto guard = QPointer<QObject>(_receiver.get());
	if (changed) {
		if (const auto updated = _updated) {
			updated();
			if (!guard) {
				return;
			}
		}
	}
	for (auto &[id, list] : results.suggestions) {
		const auto waiting = _waiting.take(id);
		if (waiting.curly) {
			list.replaceInStrings(QStringLiteral("'"), QString(QChar(0x2019)));
		}
		if (waiting.done) {
			waiting.done(list);
			if (!guard) {
				return;
			}
		}
	}
}

void SpellChecker::remember(const QString &word, bool right) {
	if (_recent.size() >= _halfLimit && !_recent.contains(word)) {
		_older = std::exchange(_recent, {});
	}
	_recent.insert(word, right);
}

// "Whatagram" and "whatagram-like" were asked before "whatagram" was added.
void SpellChecker::forgetWrongWith(const QString &word) {
	for (const auto cache : { &_recent, &_older }) {
		cache->removeIf([&](const std::pair<const QString&, bool&> &entry) {
			return !entry.second && entry.first.contains(word, Qt::CaseInsensitive);
		});
	}
}

} // namespace Ui::Whatagram
