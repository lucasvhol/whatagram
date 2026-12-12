// SPDX-License-Identifier: GPL-3.0-or-later
// The translation requests and answers, kept free of UI so they can be
// tested. Behaviour adapted from zapfast-plus 2bbf5bd src/gb.rs (MIT,
// (c) 2026 Carmine Paolino; changes by Lucas Apolinário).
#include "window/translation.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Window::Translation {

QUrl GoogleUrl(const QString &text, const QString &target) {
	// Built by hand: QUrlQuery leaves '+' and '&' in values unencoded.
	auto url = QUrl(u"https://translate.googleapis.com/translate_a/single"_q);
	const auto query = "client=gtx&sl=auto&tl=" + QUrl::toPercentEncoding(target)
		+ "&dt=t&q=" + QUrl::toPercentEncoding(text.left(kMaxChars));
	url.setQuery(QString::fromLatin1(query), QUrl::StrictMode);
	return url;
}

Result ParseGoogle(const QByteArray &json) {
	// [[["translated","original",...], ...], null, "detected", ...]
	const auto document = QJsonDocument::fromJson(json);
	if (!document.isArray()) {
		return { .error = u"The translation could not be read."_q };
	}
	const auto root = document.array();
	auto result = Result();
	for (const auto &part : root.at(0).toArray()) {
		result.text += part.toArray().at(0).toString();
	}
	result.detected = root.at(2).toString();
	if (result.text.isEmpty()) {
		result.error = u"The translation came back empty."_q;
	}
	return result;
}

QString NormalizeServer(const QString &url) {
	auto trimmed = url.trimmed();
	while (trimmed.endsWith(u'/')) {
		trimmed.chop(1);
	}
	if (trimmed.endsWith(u"/translate"_q)) {
		trimmed.chop(10);
	}
	const auto parsed = QUrl(trimmed, QUrl::StrictMode);
	const auto scheme = parsed.scheme().toLower();
	if (!parsed.isValid() || parsed.host().isEmpty() || (scheme != u"https"_q && scheme != u"http"_q)) {
		return QString();
	}
	return trimmed;
}

QUrl LibreUrl(const QString &server) {
	const auto base = NormalizeServer(server);
	return base.isEmpty() ? QUrl() : QUrl(base + u"/translate"_q);
}

QByteArray LibreBody(const QString &text, const QString &target) {
	return QJsonDocument(QJsonObject{
		{ u"q"_q, text.left(kMaxChars) },
		{ u"source"_q, u"auto"_q },
		{ u"target"_q, target },
		{ u"format"_q, u"text"_q },
	}).toJson(QJsonDocument::Compact);
}

Result ParseLibre(const QByteArray &json) {
	const auto object = QJsonDocument::fromJson(json).object();
	if (object.isEmpty()) {
		return { .error = u"The translation could not be read."_q };
	}
	if (const auto error = object.value(u"error"_q).toString(); !error.isEmpty()) {
		return { .error = u"The server refused: "_q + error.left(200) };
	}
	auto result = Result{
		.text = object.value(u"translatedText"_q).toString(),
		.detected = object.value(u"detectedLanguage"_q).toObject().value(u"language"_q).toString(),
	};
	if (result.text.isEmpty()) {
		result.error = u"The translation came back empty."_q;
	}
	return result;
}

} // namespace Window::Translation
