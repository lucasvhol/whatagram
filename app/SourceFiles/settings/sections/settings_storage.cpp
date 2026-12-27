// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/widgets/settings_previews.h"
#include "settings/widgets/storage_chart.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "window/auto_download.h"
#include "window/feedback.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QThread>
#include <QtWidgets/QFileDialog>

#include <memory>
#include <tuple>

namespace Window {
namespace {

QString FormatStorageSize(int64_t bytes) {
	if (bytes > 0 && bytes < 100 * 1024) { // not "0.0 MB" for something
		return u"%1 KB"_q.arg(std::max(bytes / 1024, int64_t(1)));
	}
	return (bytes >= (int64_t(1) << 30))
		? u"%1 GB"_q.arg(bytes / double(int64_t(1) << 30), 0, 'f', 1)
		: u"%1 MB"_q.arg(bytes / double(1 << 20), 0, 'f', 1);
}

} // namespace

void SettingsBox::buildDataPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;
	using Download = AutoDownload::Type;

	raw->addHeader(u"Automatic download"_q);
	raw->addDescription(u"What downloads by itself when a message arrives. Videos and files up to 16 MB."_q);
	for (const auto group : { false, true }) {
		if (group) {
			raw->addDivider();
		}
		raw->addHeader(group ? u"In groups"_q : u"In private chats"_q);
		for (const auto &[type, label, icon] : {
				std::tuple{ Download::Photos, u"Photos"_q, &st::menuIconPhoto },
				std::tuple{ Download::Voice, u"Voice messages"_q, &st::settingsIconVoice },
				std::tuple{ Download::Videos, u"Videos"_q, &st::settingsIconVideos },
				std::tuple{ Download::Files, u"Files"_q, &st::settingsIconFiles } }) {
			raw->addToggle(icon, label, [=, type = type] {
				return AutoDownload::Enabled(type, group);
			}, [=, type = type](bool on) {
				AutoDownload::SetEnabled(type, group, on);
				NotifySettingsChanged();
			});
		}
	}
	raw->addDivider();
	raw->addHeader(u"Missing media"_q);
	raw->setLastEntryId(u"storage.missing_media"_q);
	raw->addStretched(new MissingMediaPreview(raw));
	raw->addToggle(&st::menuIconPhoto, u"Compact missing photos"_q, [] {
		return CompactMissingMedia();
	}, [](bool on) {
		SetBool(u"data/compact_missing_media"_q, on);
	});
	raw->addDescription(u"Photos and videos your phone no longer has show as one short line in chats (click it to ask the phone again) and are left out of a chat's Media tab."_q);
	raw->addToggle(&st::menuIconInfo, u"Notices for failed downloads"_q, [] {
		return DownloadNotices();
	}, [](bool on) {
		SetBool(u"data/download_notices"_q, on);
	});
	raw->addDescription(u"A small notice when a download fails, at most every two minutes. Not for files your phone no longer has."_q);
	raw->addDivider();
	raw->addHeader(u"Storage"_q);
	raw->addRow(&st::menuIconStorage, u"Storage usage"_q, [=] {
		return FormatStorageSize(_core->mediaUsage().second);
	}, [=] {
		showPage(Page::StorageUsage, true);
	});
	raw->addRow(&st::menuIconShowInFolder, u"Download folder"_q, [] {
		const auto dir = QDir::toNativeSeparators(DownloadPath());
		const auto name = QFileInfo(dir).fileName();
		return name.isEmpty() ? dir : name;
	}, [=] {
		const auto dir = QFileDialog::getExistingDirectory(this, u"Choose download folder"_q, DownloadPath());
		if (!dir.isEmpty()) {
			auto settings = Settings();
			settings.setValue(u"data/download_path"_q, dir);
			NotifySettingsChanged();
			rebuild();
		}
	});
	raw->setLastEntryId(u"storage.download_path"_q);
	raw->addToggle(&st::menuIconDownload, u"Ask where to save files"_q, [] { return AskDownloadPath(); }, [](bool on) {
		SetBool(u"data/ask_download_path"_q, on);
	});
	raw->addDivider();
	raw->addHeader(u"Synchronization"_q);
	raw->addRow(&st::menuIconSync, u"Sync with phone"_q, nullptr, [=] {
		_core->syncWithPhone();
	});
	raw->setLastEntryId(u"storage.sync"_q);

	// Every chat's older messages, page by page. It goes on by itself after
	// a restart or a lost connection until it is done or stopped here.
	struct DeepHistory {
		QString text = u"Not started"_q;
		bool running = false;
	};
	const auto deepHistory = std::make_shared<DeepHistory>();
	_core->syncStatus() | rpl::on_next([=](const Bridge::SyncStatus &status) {
		if (status.kind != u"deep_history"_q) {
			return;
		}
		deepHistory->text = status.text;
		deepHistory->running = status.active;
		raw->update();
	}, raw->lifetime());
	raw->addRow(&st::menuIconHistory, u"Download older messages"_q, [=] {
		return deepHistory->text;
	}, [=] {
		_core->setDeepHistory(!deepHistory->running);
	});
	raw->setLastEntryId(u"storage.sync_full_history"_q);
	raw->addDescription(u"Gets the messages from before this computer was linked, chat by chat, from your phone. Keep the phone online; with many chats it can take hours. Click again to stop: what has arrived stays."_q);
	_core->refreshDeepHistoryStatus();
}

void SettingsBox::buildStorageUsagePage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	struct State {
		std::vector<Bridge::Core::StorageCategoryUsage> rows;
		uint32_t selectedMask = 0x7Fu;
		bool loading = true;
	};
	const auto state = std::make_shared<State>();
	auto *chart = new StorageChartWidget(raw.get());

	const auto syncChart = [=] {
		auto slices = std::vector<StorageChartWidget::Slice>();
		for (const auto &row : state->rows) {
			if (row.bytes <= 0) {
				continue;
			}
			slices.push_back({
				.category = row.category,
				.label = StorageChartWidget::CategoryLabel(row.category),
				.bytes = row.bytes,
				.files = row.files,
				.color = StorageChartWidget::CategoryColor(row.category),
				.selected = (state->selectedMask & (1u << uint32_t(row.category))) != 0,
			});
		}
		chart->setSlices(std::move(slices), state->loading);
	};

	raw->addHeader(u"Storage overview"_q);
	raw->addWidgets({ chart }, 0, 0);
	raw->addDivider();
	raw->addHeader(u"Categories"_q);

	const auto categoryIcon = [](int cat) -> const style::icon* {
		switch (cat) {
		case 0: return &st::menuIconPhoto;
		case 1: return &st::settingsIconVideos;
		case 2: return &st::settingsIconVoice;
		case 3: return &st::settingsIconAudio;
		case 4: return &st::settingsIconFiles;
		case 5: return &st::menuIconFave;
		default: return &st::menuIconStorage;
		}
	};

	const auto usage = [state](int cat) {
		if (state->loading) {
			return QString();
		}
		for (const auto &row : state->rows) {
			if (row.category == cat && row.bytes > 0) {
				return FormatStorageSize(row.bytes);
			}
		}
		return u"Empty"_q;
	};
	for (int cat = 0; cat < 7; ++cat) {
		raw->addToggle(categoryIcon(cat), StorageChartWidget::CategoryLabel(cat), [state, cat] {
			return (state->selectedMask & (1u << uint32_t(cat))) != 0;
		}, [state, cat, syncChart](bool on) {
			if (on) {
				state->selectedMask |= (1u << uint32_t(cat));
			} else {
				state->selectedMask &= ~(1u << uint32_t(cat));
			}
			syncChart();
		});
		raw->setLastEntryValue([usage, cat] { return usage(cat); });
	}

	raw->addDivider();
	raw->addHeader(u"Retention"_q);
	raw->addToggle(nullptr, u"Remove media older than 3 months"_q, [] { return CleanOldMedia(); }, [](bool on) {
		SetBool(u"data/clean_old"_q, on);
	});
	raw->addButton(&st::menuIconDeleteAttention, u"Clear selected cache"_q, [=] {
		if (state->selectedMask == 0) {
			ShowFeedbackToast(
				this,
				u"Select at least one media category to clear."_q,
				FeedbackCategory::Storage,
				FeedbackSeverity::Warning);
			return;
		}
		const auto [files, bytes] = _core->cleanMediaCategories(0, state->selectedMask);
		ShowFeedbackToast(
			this,
			u"Removed %1 files (%2). They download again when opened."_q.arg(files).arg(FormatStorageSize(bytes)),
			FeedbackCategory::Storage,
			FeedbackSeverity::RoutineInfo);
		rebuild();
	}, true);
	raw->addDescription(u"Media of messages kept after their deletion, favorite stickers, and user-saved files always stay."_q);

	// Non-blocking storage scan on a background thread.
	const auto core = _core;
	const auto guard = QPointer<SettingsPage>(raw.get());
	const auto found = std::make_shared<std::vector<Bridge::Core::StorageCategoryUsage>>();
	auto *thread = QThread::create([core, found] {
		*found = core->mediaBreakdown();
	});
	connect(thread, &QThread::finished, raw.get(), [guard, state, found, syncChart, thread] {
		// The page reads these while it paints: only changed on its thread.
		state->rows = std::move(*found);
		state->loading = false;
		if (guard) {
			syncChart();
			guard->update();
		}
		thread->deleteLater();
	});
	thread->start();
}

} // namespace Window
