// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/chat_privacy_box.h"

#include "bridge/bridge.h"
#include "window/group_boxes.h"
#include "ui/fade.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "styles/palette.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"

namespace Window {
namespace {

constexpr auto kRowSkip = 8;

class ChatPrivacyBox final : public LayerPanel {
public:
	ChatPrivacyBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
	: LayerPanel(parent, u"Privacy in this chat"_q)
	, _core(core)
	, _chat(chat)
	, _flags(core->chatPrivacy(chat))
	, _receipts(this, u"Don't send read receipts"_q, (_flags & Bridge::ChatPrivacy::NoReceipts) != 0, st::defaultCheckbox)
	, _receiptsAbout(this, st::defaultSubTextLabel)
	, _typing(this, u"Don't show when I'm typing"_q, (_flags & Bridge::ChatPrivacy::NoTyping) != 0, st::defaultCheckbox)
	, _typingAbout(this, st::defaultSubTextLabel)
	, _save(this, rpl::single(u"Save"_q), st::defaultBoxButton)
	, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
		_receiptsAbout->setText(u"Messages you read here stay read on your phone, but this chat sees no blue ticks and no played voice messages."_q);
		_typingAbout->setText(u"This chat doesn't see you typing or recording a voice message."_q);
		_save->setClickedCallback([=] { save(); });
		_cancel->setClickedCallback([=] { close(); });
		relayout();
		show();
		raise();
		Ui::Whatagram::FadeInLayer(this);
		_receipts->setFocus();
	}

private:
	int layoutContent(int left, int top, int width) override {
		const auto start = top;
		const auto place = [&](Ui::Checkbox *box, Ui::FlatLabel *about) {
			const auto margins = box->getMargins();
			box->resizeToWidth(width);
			box->moveToLeft(left - margins.left(), top - margins.top());
			top += box->heightNoMargins() + 4;
			about->resizeToWidth(width);
			about->moveToLeft(left, top);
			top += about->height() + 2 * kRowSkip;
		};
		place(_receipts, _receiptsAbout);
		place(_typing, _typingAbout);
		_save->moveToLeft(left + width - _save->width(), top);
		_cancel->moveToLeft(left + width - _save->width() - kRowSkip - _cancel->width(), top);
		return top + _save->height() + kRowSkip - start;
	}

	void save() {
		auto flags = 0;
		if (_receipts->checked()) {
			flags |= Bridge::ChatPrivacy::NoReceipts;
		}
		if (_typing->checked()) {
			flags |= Bridge::ChatPrivacy::NoTyping;
		}
		if (flags != _flags) {
			_core->setChatPrivacy(_chat, flags);
		}
		close();
	}

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const int _flags = 0;
	object_ptr<Ui::Checkbox> _receipts;
	object_ptr<Ui::FlatLabel> _receiptsAbout;
	object_ptr<Ui::Checkbox> _typing;
	object_ptr<Ui::FlatLabel> _typingAbout;
	object_ptr<Ui::RoundButton> _save;
	object_ptr<Ui::RoundButton> _cancel;
};

} // namespace

void ShowChatPrivacy(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat) {
	for (const auto child : parent->children()) {
		if (const auto box = dynamic_cast<ChatPrivacyBox*>(child);
			box && box->isVisible() && !box->testAttribute(Qt::WA_TransparentForMouseEvents)) {
			return;
		}
	}
	Ui::CreateChild<ChatPrivacyBox>(parent, core, chat);
}

} // namespace Window
