// SPDX-License-Identifier: GPL-3.0-or-later
//
// Stateful composer link-preview lifecycle controller: tracks per-chat preview
// state (Idle, Pending, Ready, Failed, Suppressed), supports dismissal in all
// non-idle states, prevents stale callbacks, preserves suppression per draft,
// and resets cleanly on send or URL removal/replacement.
#pragma once

#include "bridge/bridge.h"
#include "window/link_preview.h"

#include <QtCore/QString>
#include <QtGui/QImage>

#include <map>
#include <optional>

namespace History {

class ComposerPreviewController final {
public:
	enum class State {
		Idle,
		Pending,
		Ready,
		Failed,
		Suppressed,
	};

	struct ChatState {
		QString rawUrl;
		QString normalizedUrl;
		QString suppressedUrl;
		State state = State::Idle;
		std::optional<Window::LinkPreviewData> data;
	};

	enum class UpdateAction {
		None,
		ClearBar,
		ShowCached,
		StartFetch,
		KeepSuppressed,
	};

	void setActiveChat(const QString &chat);
	[[nodiscard]] const QString &activeChat() const { return _activeChat; }

	// Evaluates composer text + enabled/editing flags and returns what action
	// the UI/fetcher should take.
	[[nodiscard]] UpdateAction evaluateText(
		const QString &text,
		bool editing,
		bool enabled);

	// Called when an async fetch resolves for (chat, rawUrl).
	// Returns true if the active chat's visible bar state updated.
	bool onFetchResult(
		const QString &chat,
		const QString &rawUrl,
		std::optional<Window::LinkPreviewData> data);

	// User clicked dismiss in Pending, Ready, or Failed state.
	void dismiss();

	// Restores persisted suppressed URL when loading a draft for `chat`.
	void restoreDraftSuppressed(const QString &chat, const QString &suppressedUrl);

	// Returns the suppressed URL to persist with the draft for `chat`.
	[[nodiscard]] QString draftSuppressedToSave(const QString &chat) const;

	// Called when sending or starting edit.
	void onStartEdit();
	[[nodiscard]] std::optional<Bridge::WebPage> takePayloadForSend(const QString &sentText);

	[[nodiscard]] State state() const;
	[[nodiscard]] bool barVisible() const;
	[[nodiscard]] bool cancelVisible() const;
	[[nodiscard]] const QString &rawUrl() const;
	[[nodiscard]] const QString &normalizedUrl() const;
	[[nodiscard]] QString displayTitle() const;
	[[nodiscard]] QString displayDescription() const;
	[[nodiscard]] QImage displayThumbnail() const;

private:
	[[nodiscard]] ChatState &ensureChat(const QString &chat);
	[[nodiscard]] const ChatState *currentChat() const;

	QString _activeChat;
	std::map<QString, ChatState> _chats;
};

} // namespace History
