// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/composer_preview.h"

#include <QtCore/QUrl>

namespace History {

void ComposerPreviewController::setActiveChat(const QString &chat) {
	_activeChat = chat;
}

ComposerPreviewController::ChatState &ComposerPreviewController::ensureChat(const QString &chat) {
	return _chats[chat];
}

const ComposerPreviewController::ChatState *ComposerPreviewController::currentChat() const {
	const auto it = _chats.find(_activeChat);
	return (it != _chats.end()) ? &it->second : nullptr;
}

ComposerPreviewController::UpdateAction ComposerPreviewController::evaluateText(
		const QString &text,
		bool editing,
		bool enabled) {
	if (_activeChat.isEmpty()) {
		return UpdateAction::None;
	}
	auto &chat = ensureChat(_activeChat);
	if (editing || !enabled) {
		const auto hadBar = barVisible();
		chat.rawUrl.clear();
		chat.normalizedUrl.clear();
		chat.data.reset();
		chat.state = State::Idle;
		return hadBar ? UpdateAction::ClearBar : UpdateAction::None;
	}
	const auto raw = Window::FirstLink(text);
	const auto norm = Window::NormalizePreviewUrl(raw);
	if (raw.isEmpty() || norm.isEmpty()) {
		const auto hadBar = barVisible();
		chat.rawUrl.clear();
		chat.normalizedUrl.clear();
		chat.suppressedUrl.clear(); // URL removed completely -> reset suppression
		chat.data.reset();
		chat.state = State::Idle;
		return hadBar ? UpdateAction::ClearBar : UpdateAction::None;
	}
	if (norm == chat.normalizedUrl && chat.state != State::Idle) {
		return UpdateAction::None;
	}
	chat.rawUrl = raw;
	chat.normalizedUrl = norm;
	chat.data.reset();
	if (!chat.suppressedUrl.isEmpty() && chat.suppressedUrl == norm) {
		chat.state = State::Suppressed;
		return UpdateAction::KeepSuppressed;
	}
	// A different URL replaced the previous one: clear old suppression.
	chat.suppressedUrl.clear();
	if (const auto cached = Window::CachedLinkPreview(norm)) {
		chat.data = *cached;
		chat.data->url = raw;
		chat.state = State::Ready;
		return UpdateAction::ShowCached;
	}
	if (Window::FailedLinkPreviewRecently(norm)) {
		chat.state = State::Failed;
		return UpdateAction::ShowCached; // displays dismissible unavailable bar cleanly
	}
	chat.state = State::Pending;
	return UpdateAction::StartFetch;
}

bool ComposerPreviewController::onFetchResult(
		const QString &chatId,
		const QString &rawUrl,
		std::optional<Window::LinkPreviewData> data) {
	const auto it = _chats.find(chatId);
	if (it == _chats.end()) {
		return false;
	}
	auto &chat = it->second;
	const auto norm = Window::NormalizePreviewUrl(rawUrl);
	if (chat.state == State::Suppressed
		|| chat.normalizedUrl != norm
		|| chat.suppressedUrl == norm) {
		return false;
	}
	if (data) {
		data->url = chat.rawUrl;
		chat.data = std::move(data);
		chat.state = State::Ready;
	} else {
		chat.data.reset();
		chat.state = State::Failed;
	}
	return (chatId == _activeChat);
}

void ComposerPreviewController::dismiss() {
	if (_activeChat.isEmpty()) {
		return;
	}
	auto &chat = ensureChat(_activeChat);
	if (!chat.normalizedUrl.isEmpty()) {
		chat.suppressedUrl = chat.normalizedUrl;
	}
	chat.data.reset();
	chat.state = State::Suppressed;
}

void ComposerPreviewController::restoreDraftSuppressed(const QString &chatId, const QString &suppressedUrl) {
	if (chatId.isEmpty()) {
		return;
	}
	auto &chat = ensureChat(chatId);
	chat.suppressedUrl = Window::NormalizePreviewUrl(suppressedUrl);
	chat.rawUrl.clear();
	chat.normalizedUrl.clear();
	chat.data.reset();
	chat.state = State::Idle;
}

QString ComposerPreviewController::draftSuppressedToSave(const QString &chatId) const {
	const auto it = _chats.find(chatId);
	if (it == _chats.end()) {
		return QString();
	}
	return it->second.suppressedUrl;
}

void ComposerPreviewController::onStartEdit() {
	if (_activeChat.isEmpty()) {
		return;
	}
	auto &chat = ensureChat(_activeChat);
	chat.rawUrl.clear();
	chat.normalizedUrl.clear();
	chat.data.reset();
	chat.state = State::Idle;
}

std::optional<Bridge::WebPage> ComposerPreviewController::takePayloadForSend(const QString &sentText) {
	auto page = std::optional<Bridge::WebPage>();
	if (_activeChat.isEmpty()) {
		return page;
	}
	auto &chat = ensureChat(_activeChat);
	const auto sentNorm = Window::NormalizePreviewUrl(Window::FirstLink(sentText));
	if (chat.state == State::Ready
		&& chat.data
		&& !sentNorm.isEmpty()
		&& sentNorm == chat.normalizedUrl) {
		page = Bridge::WebPage{
			.url = chat.rawUrl,
			.title = chat.data->title.isEmpty() ? chat.data->site : chat.data->title,
			.description = chat.data->description,
			.thumbnail = chat.data->thumbnail,
		};
	}
	// Reset after send so future messages in the same chat can preview the same URL again.
	chat.rawUrl.clear();
	chat.normalizedUrl.clear();
	chat.suppressedUrl.clear();
	chat.data.reset();
	chat.state = State::Idle;
	return page;
}

ComposerPreviewController::State ComposerPreviewController::state() const {
	const auto *chat = currentChat();
	return chat ? chat->state : State::Idle;
}

bool ComposerPreviewController::barVisible() const {
	const auto s = state();
	return s == State::Pending || s == State::Ready || s == State::Failed;
}

bool ComposerPreviewController::cancelVisible() const {
	return barVisible();
}

const QString &ComposerPreviewController::rawUrl() const {
	static const auto empty = QString();
	const auto *chat = currentChat();
	return chat ? chat->rawUrl : empty;
}

const QString &ComposerPreviewController::normalizedUrl() const {
	static const auto empty = QString();
	const auto *chat = currentChat();
	return chat ? chat->normalizedUrl : empty;
}

QString ComposerPreviewController::displayTitle() const {
	const auto *chat = currentChat();
	if (!chat) {
		return QString();
	}
	switch (chat->state) {
	case State::Ready:
		if (chat->data) {
			return chat->data->title.isEmpty() ? chat->data->site : chat->data->title;
		}
		return QString();
	case State::Pending:
		return u"Loading link preview…"_q;
	case State::Failed: {
		const auto host = QUrl(chat->normalizedUrl).host();
		return host.isEmpty() ? u"Link preview"_q : host;
	}
	case State::Idle:
	case State::Suppressed:
		return QString();
	}
	return QString();
}

QString ComposerPreviewController::displayDescription() const {
	const auto *chat = currentChat();
	if (!chat) {
		return QString();
	}
	switch (chat->state) {
	case State::Ready:
		if (chat->data) {
			return chat->data->description.isEmpty() ? chat->data->site : chat->data->description;
		}
		return QString();
	case State::Pending:
		return chat->rawUrl;
	case State::Failed:
		return u"No preview available"_q;
	case State::Idle:
	case State::Suppressed:
		return QString();
	}
	return QString();
}

QImage ComposerPreviewController::displayThumbnail() const {
	const auto *chat = currentChat();
	if (!chat || chat->state != State::Ready || !chat->data || chat->data->thumbnail.isEmpty()) {
		return QImage();
	}
	return QImage::fromData(chat->data->thumbnail);
}

} // namespace History
