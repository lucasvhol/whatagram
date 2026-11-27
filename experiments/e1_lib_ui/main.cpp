// E1 feasibility spike: desktop-app lib_ui on stock Qt 6 (MSVC, shared Qt).
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shows: Ui::ElasticScroll over a virtualized list of Ui::Text::String rows
// (only visible rows are painted), a Ui::RoundButton with ripple, and a
// lib_qr QR code. Reports startup timing and paint cost to stderr.

#include "ui/ui_pch.h" // lib_ui headers assume its precompiled header
#include "base/integration.h"
#include "ui/integration.h"
#include "ui/main_queue_processor.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "ui/painter.h"
#include "ui/text/text.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/buttons.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"
#include "qr/qr_generate.h"
#include "styles/style_basic.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtWidgets/QApplication>
#include <QtCore/QEvent>
#include <QtGui/QPaintEvent>
#include <QtCore/QElapsedTimer>
#include <QtCore/QTimer>
#include <QtCore/QStandardPaths>
#include <QtCore/QDir>

#include <cstdio>

namespace {

QElapsedTimer gClock;

void Log(const char *what) {
	std::fprintf(stderr, "[%8.3f ms] %s\n", gClock.nsecsElapsed() / 1e6, what);
	std::fflush(stderr);
}

class BaseIntegration final : public base::Integration {
public:
	using base::Integration::Integration;
	void enterFromEventLoop(FnMut<void()> &&method) override { method(); }
	bool logSkipDebug() override { return true; }
	void logMessageDebug(const QString &) override {}
	void logMessage(const QString &message) override {
		std::fprintf(stderr, "lib: %s\n", message.toUtf8().constData());
	}
};

class UiIntegration final : public Ui::Integration {
public:
	void postponeCall(FnMut<void()> &&callable) override {
		crl::on_main(std::move(callable));
	}
	void registerLeaveSubscription(not_null<QWidget*>) override {}
	void unregisterLeaveSubscription(not_null<QWidget*>) override {}
	QString emojiCacheFolder() override { return cache("emoji"); }
	QString fontsCacheFolder() override { return cache("fonts"); }
	QString openglCheckFilePath() override { return cache() + "/opengl"; }
	QString angleBackendFilePath() override { return cache() + "/angle"; }
	void touchCounterIncrement() override { ++_touch; }
	int touchCounterNow() override { return _touch; }

private:
	static QString cache(const QString &sub = {}) {
		const auto base = QStandardPaths::writableLocation(
			QStandardPaths::GenericCacheLocation) + "/Telezap-dev/e1";
		const auto path = sub.isEmpty() ? base : (base + '/' + sub);
		QDir().mkpath(path);
		return path;
	}
	int _touch = 0;
};

// A virtualized list: heights are laid out once per width, only rows that
// intersect the paint clip are drawn. This is the pattern HistoryInner uses.
class RowsList final : public Ui::RpWidget {
public:
	explicit RowsList(QWidget *parent) : RpWidget(parent) {
		const auto lorem = QString(
			"Message number %1 — Telegram-style text layout via "
			"Ui::Text::String, with wrapping across several lines when the "
			"window is narrow. Ünïcödé, العربية, עברית, 中文 mixed scripts.");
		_rows.reserve(kCount);
		for (auto i = 0; i != kCount; ++i) {
			_rows.emplace_back(
				st::defaultTextStyle,
				(i % 3) ? lorem.arg(i + 1) : QString("Short #%1").arg(i + 1),
				kDefaultTextOptions,
				st::defaultTextStyle.font->height * 4); // like tdesktop's msgMinWidth
		}
	}

	int resizeGetHeight(int newWidth) override {
		QElapsedTimer t;
		t.start();
		_tops.resize(kCount + 1);
		auto top = 0;
		const auto inner = newWidth - 2 * kPad;
		for (auto i = 0; i != kCount; ++i) {
			_tops[i] = top;
			top += _rows[i].countHeight(inner) + 2 * kPad;
		}
		_tops[kCount] = top;
		std::fprintf(stderr, "layout %d rows @%dpx: %.2f ms\n",
			kCount, newWidth, t.nsecsElapsed() / 1e6);
		return top;
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		QElapsedTimer t;
		t.start();
		auto p = Painter(this);
		const auto clip = e->rect();
		p.fillRect(clip, st::windowBg);
		const auto from = std::upper_bound(
			_tops.begin(), _tops.end() - 1, clip.top()) - _tops.begin() - 1;
		auto painted = 0;
		for (auto i = std::max<qsizetype>(from, 0); i < kCount; ++i) {
			if (_tops[i] >= clip.bottom()) break;
			const auto r = QRect(0, _tops[i], width(), _tops[i + 1] - _tops[i]);
			if (i % 2) p.fillRect(r, st::windowBgOver);
			p.setPen(st::windowFg);
			_rows[i].draw(p, {
				.position = { kPad, _tops[i] + kPad },
				.outerWidth = width(),
				.availableWidth = width() - 2 * kPad,
			});
			++painted;
		}
		_paintTotalMs += t.nsecsElapsed() / 1e6;
		++_paints;
		if (_paints % 120 == 0) {
			std::fprintf(stderr, "paints=%d avg %.3f ms (last %d rows)\n",
				_paints, _paintTotalMs / _paints, painted);
		}
	}

private:
	static constexpr auto kCount = 5000;
	static constexpr auto kPad = 10;
	std::vector<Ui::Text::String> _rows;
	std::vector<int> _tops;
	double _paintTotalMs = 0.;
	int _paints = 0;
};

class Window final : public Ui::RpWidget {
public:
	Window() : RpWidget(nullptr) {
		setWindowTitle("Telezap E1 - lib_ui on stock Qt");
		const auto qr = Qr::Generate(
			Qr::Encode("2@telezap-e1-feasibility-spike,not-a-real-pairing-code"),
			6 * style::DevicePixelRatio(),
			st::windowFg->c);
		_qr = QPixmap::fromImage(qr);
		_qr.setDevicePixelRatio(style::DevicePixelRatio());

		_button.create(this, rpl::single(QString("Ripple button")), st::defaultActiveButton);
		_button->setClickedCallback([=] { _clicks++; update(); });

		_scroll.create(this);
		_list = _scroll->setOwnedWidget(object_ptr<RowsList>(_scroll.data()));
		resize(st::defaultTextStyle.font->height * 50, st::defaultTextStyle.font->height * 36);
	}

	[[nodiscard]] Ui::ElasticScroll *scroll() const {
		return _scroll.data();
	}

protected:
	void resizeEvent(QResizeEvent *) override {
		const auto side = kSide;
		_button->moveToLeft(16, 16 + _qr.height() / _qr.devicePixelRatio() + 16);
		_scroll->setGeometry(side, 0, width() - side, height());
		if (_list) {
			_list->resizeToWidth(_scroll->width());
		}
	}
	void paintEvent(QPaintEvent *) override {
		auto p = QPainter(this);
		p.fillRect(QRect(0, 0, kSide, height()), st::windowBgOver);
		p.drawPixmap(16, 16, _qr);
	}

private:
	static constexpr auto kSide = 300;
	QPixmap _qr;
	object_ptr<Ui::RoundButton> _button = { nullptr };
	object_ptr<Ui::ElasticScroll> _scroll = { nullptr };
	QPointer<RowsList> _list;
	int _clicks = 0;
};

} // namespace

// lib_ui drains crl's main queue and drives animations on widget update
// requests; the application object must publish them (tdesktop: Sandbox).
class Application final : public QApplication {
public:
	using QApplication::QApplication;

	bool notify(QObject *receiver, QEvent *e) override {
		if (e->type() == QEvent::UpdateRequest) {
			_updateRequests.fire({});
		}
		return QApplication::notify(receiver, e);
	}
	rpl::producer<> updateRequests() const {
		return _updateRequests.events();
	}

private:
	rpl::event_stream<> _updateRequests;
};

Application *gApp = nullptr;

namespace crl {
rpl::producer<> on_main_update_requests() {
	return gApp->updateRequests();
}
} // namespace crl

int main(int argc, char *argv[]) {
	gClock.start();
	BaseIntegration baseIntegration(argc, argv);
	base::Integration::Set(&baseIntegration);

	Application app(argc, argv);
	gApp = &app;
	Log("QApplication constructed");

	Ui::MainQueueProcessor processor;
	UiIntegration uiIntegration;
	Ui::Integration::Set(&uiIntegration);

	// --scale N (100, 150, 200...) and --auto DIR (screenshot + scroll sweep, then quit).
	auto scale = style::kScaleDefault;
	auto autoDir = QString();
	const auto args = app.arguments();
	for (auto i = 1; i + 1 < args.size(); ++i) {
		if (args[i] == "--scale") scale = args[i + 1].toInt();
		if (args[i] == "--auto") autoDir = args[i + 1];
	}
	style::internal::StartFonts();
	style::StartManager(scale);
	Ui::Animations::Manager animations; // tdesktop: owned by Core::Application
	Log("style manager + fonts started");

	Window window;
	window.show();
	Log("window shown");
	QMetaObject::invokeMethod(&app, [] { Log("first event-loop iteration"); }, Qt::QueuedConnection);
	if (!autoDir.isEmpty()) {
		QTimer::singleShot(800, &window, [&window, autoDir, scale] {
			window.grab().save(QString("%1/e1_scale%2_top.png").arg(autoDir).arg(scale));
			const auto scroll = window.scroll();
			QElapsedTimer t;
			auto worst = 0.;
			auto total = 0.;
			constexpr auto kSteps = 400;
			for (auto i = 1; i <= kSteps; ++i) {
				t.restart();
				scroll->scrollToY(scroll->scrollTopMax() * i / kSteps);
				window.repaint(); // synchronous paint: measures layout + paint cost
				const auto ms = t.nsecsElapsed() / 1e6;
				worst = std::max(worst, ms);
				total += ms;
			}
			std::fprintf(stderr, "scroll sweep scale=%d: %d steps over %d px, avg %.3f ms, worst %.3f ms per frame\n",
				scale, kSteps, scroll->scrollTopMax(), total / kSteps, worst);
			window.grab().save(QString("%1/e1_scale%2_bottom.png").arg(autoDir).arg(scale));
			QCoreApplication::quit();
		});
	}

	const auto result = app.exec();
	style::StopManager();
	return result;
}
