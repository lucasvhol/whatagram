// SPDX-License-Identifier: GPL-3.0-or-later
// Behaviour adapted from zapfast-plus 2bbf5bd src/gb.rs (inline translation)
// (MIT, (c) 2026 Carmine Paolino; changes by Lucas Apolinário). Whatagram's
// version is off by default, asks before the first use, can use a
// self-hosted LibreTranslate server instead of Google, and logs no text.
#include "window/translation.h"

#include "settings/settings_preferences.h"
#include "window/confirm_box.h"
#include "window/feedback.h"
#include "window/group_boxes.h"
#include "ui/fade.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "styles/palette.h"
#include "styles/style_layers.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLocale>
#include <QtCore/QPointer>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Window::Translation {
namespace {

constexpr auto kTimeoutMs = 15000;
constexpr auto kRowSkip = 8;

QNetworkAccessManager *Network() {
	static const auto network = [] {
		const auto result = new QNetworkAccessManager(QCoreApplication::instance());
		result->setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
		return result;
	}();
	return network;
}

QString EffectiveTarget() {
	const auto chosen = TargetLanguage();
	return chosen.isEmpty() ? QLocale::system().name().section(u'_', 0, 0) : chosen;
}

} // namespace

Provider CurrentProvider() {
	const auto value = SettingsInternal::Settings().value(u"chats/translate_provider"_q, 0).toInt();
	switch (value) {
	case 1: return Provider::Google;
	case 2: return LibreServer().isEmpty() ? Provider::Off : Provider::Libre;
	}
	return Provider::Off;
}

void SetProvider(Provider provider) {
	SettingsInternal::Settings().setValue(u"chats/translate_provider"_q, int(provider));
	NotifySettingsChanged();
}

QString LibreServer() {
	return NormalizeServer(SettingsInternal::Settings().value(u"chats/translate_server"_q).toString());
}

void SetLibreServer(const QString &url) {
	SettingsInternal::Settings().setValue(u"chats/translate_server"_q, NormalizeServer(url));
}

QString TargetLanguage() {
	return SettingsInternal::Settings().value(u"chats/translate_target"_q).toString().trimmed().toLower();
}

void SetTargetLanguage(const QString &code) {
	SettingsInternal::Settings().setValue(u"chats/translate_target"_q, code.trimmed().toLower());
	NotifySettingsChanged();
}

QString ProviderName(Provider provider) {
	switch (provider) {
	case Provider::Google: return u"Google Translate"_q;
	case Provider::Libre: return u"LibreTranslate"_q;
	case Provider::Off: break;
	}
	return u"Off"_q;
}

QString LanguageName(const QString &code) {
	if (code.isEmpty()) {
		return QString();
	}
	const auto locale = QLocale(code);
	if (locale.language() == QLocale::C || locale.language() == QLocale::AnyLanguage) {
		return code;
	}
	const auto name = QLocale::languageToString(locale.language());
	return name.isEmpty() ? code : name;
}

void Translate(QObject *context, const QString &text, Fn<void(Result)> done) {
	const auto provider = CurrentProvider();
	const auto target = EffectiveTarget();
	auto request = QNetworkRequest();
	QNetworkReply *reply = nullptr;
	if (provider == Provider::Google) {
		request.setUrl(GoogleUrl(text, target));
		request.setTransferTimeout(kTimeoutMs);
		reply = Network()->get(request);
	} else if (provider == Provider::Libre) {
		request.setUrl(LibreUrl(LibreServer()));
		request.setTransferTimeout(kTimeoutMs);
		request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_q);
		reply = Network()->post(request, LibreBody(text, target));
	} else {
		done({ .error = u"Translation is off. Turn it on in Settings > Chat Settings."_q });
		return;
	}
	const auto guard = QPointer<QObject>(context);
	QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
		reply->deleteLater();
		if (!guard) {
			return;
		}
		const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto body = reply->readAll();
		if (reply->error() != QNetworkReply::NoError && body.isEmpty()) {
			// No text, URL or language in the log: only what failed.
			qWarning() << "translation failed: provider" << int(provider) << "status" << status << "error" << int(reply->error());
			done({ .error = (status == 429)
				? u"%1 is limiting requests. Try again in a while."_q.arg(ProviderName(provider))
				: u"Could not reach %1."_q.arg(ProviderName(provider)) });
			return;
		}
		auto result = (provider == Provider::Google) ? ParseGoogle(body) : ParseLibre(body);
		if (!result.error.isEmpty()) {
			qWarning() << "translation unreadable: provider" << int(provider) << "status" << status << "bytes" << body.size();
		}
		done(std::move(result));
	});
}

namespace {

class TranslationBox final : public LayerPanel {
public:
	TranslationBox(QWidget *parent, const QString &text)
	: LayerPanel(parent, u"Translation"_q)
	, _text(this, st::communityDescriptionLabel)
	, _about(this, st::defaultSubTextLabel)
	, _copy(this, rpl::single(u"Copy"_q), st::defaultBoxButton)
	, _close(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
		_text->setSelectable(true);
		_text->setText(u"Translating…"_q);
		_about->setText(u"Sent to %1.%2"_q.arg(
			ProviderName(CurrentProvider()),
			(text.size() > kMaxChars) ? u" Only the first 5000 characters."_q : QString()));
		_copy->hide();
		_copy->setClickedCallback([=] {
			QGuiApplication::clipboard()->setText(_result);
			ShowFeedbackToast(window(), u"Translation copied."_q, FeedbackCategory::Clipboard);
		});
		_close->setClickedCallback([=] { close(); });
		relayout();
		show();
		raise();
		Ui::Whatagram::FadeInLayer(this);
		Translate(this, text, [=](Result result) { finish(std::move(result)); });
	}

private:
	int layoutContent(int left, int top, int width) override {
		const auto start = top;
		_text->resizeToWidth(width);
		_text->moveToLeft(left, top);
		top += _text->height() + kRowSkip;
		_about->resizeToWidth(width);
		_about->moveToLeft(left, top);
		top += _about->height() + 2 * kRowSkip;
		_close->moveToLeft(left + width - _close->width(), top);
		_copy->moveToLeft(left + width - _close->width() - kRowSkip - _copy->width(), top);
		return top + _close->height() + kRowSkip - start;
	}

	void finish(Result result) {
		if (!result.error.isEmpty()) {
			_text->setText(result.error);
		} else {
			_result = result.text;
			_text->setText(result.text);
			const auto from = LanguageName(result.detected);
			_about->setText(from.isEmpty()
				? u"Translated by %1"_q.arg(ProviderName(CurrentProvider()))
				: u"Translated from %1 by %2"_q.arg(from, ProviderName(CurrentProvider())));
			_copy->show();
		}
		relayout();
	}

	object_ptr<Ui::FlatLabel> _text;
	object_ptr<Ui::FlatLabel> _about;
	object_ptr<Ui::RoundButton> _copy;
	object_ptr<Ui::RoundButton> _close;
	QString _result;
};

} // namespace

void ShowTranslation(QWidget *parent, const QString &text) {
	Ui::CreateChild<TranslationBox>(parent, text);
}

void ConfirmProvider(QWidget *parent, Provider provider, Fn<void()> confirmed) {
	const auto text = (provider == Provider::Google)
		? u"Each message you choose to translate is sent to Google through translate.googleapis.com, "
			"an unofficial endpoint that may stop working or limit requests. Google can read and keep "
			"that text. Nothing is sent until you pick Translate on a message."_q
		: u"Each message you choose to translate is sent to the LibreTranslate server you named. "
			"Whoever runs that server can read the text. Nothing is sent until you pick Translate "
			"on a message."_q;
	Ui::CreateChild<ConfirmBox>(
		parent,
		u"Turn on translation?"_q,
		text,
		u"Turn on"_q,
		confirmed,
		false);
}

} // namespace Window::Translation
