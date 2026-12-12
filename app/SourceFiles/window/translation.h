// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QUrl>

class QObject;
class QWidget;

// Translating a message, only when asked and only with a provider the user
// picked (behaviour from zapfast-plus's inline translation, MIT). Off by
// default: a translation sends the message's text to that provider.
namespace Window::Translation {

enum class Provider {
	Off = 0,
	Google = 1, // translate.googleapis.com (Google's unofficial web endpoint)
	Libre = 2, // a LibreTranslate server the user names (self-hostable)
};

[[nodiscard]] Provider CurrentProvider();
void SetProvider(Provider provider);
[[nodiscard]] QString LibreServer();
void SetLibreServer(const QString &url);
// An ISO 639-1 code; empty means this computer's language.
[[nodiscard]] QString TargetLanguage();
void SetTargetLanguage(const QString &code);
[[nodiscard]] QString ProviderName(Provider provider);
[[nodiscard]] QString LanguageName(const QString &code);

// The most text one request carries.
inline constexpr auto kMaxChars = 5000;

struct Result {
	QString text;
	QString detected; // the source language, when the provider says
	QString error; // set when there is no translation
};

// Pure helpers (tested).
[[nodiscard]] QUrl GoogleUrl(const QString &text, const QString &target);
[[nodiscard]] Result ParseGoogle(const QByteArray &json);
[[nodiscard]] QUrl LibreUrl(const QString &server);
[[nodiscard]] QByteArray LibreBody(const QString &text, const QString &target);
[[nodiscard]] Result ParseLibre(const QByteArray &json);
[[nodiscard]] QString NormalizeServer(const QString &url);

// Asynchronous (Qt network, never blocks the UI thread). `done` runs on the
// UI thread unless `context` is gone first.
void Translate(QObject *context, const QString &text, Fn<void(Result)> done);

// The box a message's "Translate" opens.
void ShowTranslation(QWidget *parent, const QString &text);

// Asks before the first translation with `provider`: what is sent where.
void ConfirmProvider(QWidget *parent, Provider provider, Fn<void()> confirmed);

} // namespace Window::Translation
