// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/ui/settings/settings_plusmod.h"

#include "ayu/ui/settings/ayu_builder.h"
#include "ayu/ui/settings/settings_ayu_utils.h"
#include "ayu/ui/settings/settings_main.h"
#include "ayu/ayu_settings.h"
#include "ayu/features/app_lock/ayu_app_lock.h"
#include "lang_auto.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

namespace Settings {

using namespace Builder;
using namespace AyuBuilder;

namespace {

void BuildPlusMod(SectionBuilder &builder, AyuSectionBuilder &ayu) {
	builder.addSubsectionTitle(rpl::single(u"Media"_q));
	ayu.addSettingToggle({
		.id = u"plusmod/disableMediaPreload"_q,
		.title = rpl::single(u"Don't preload other album items in media viewer"_q),
		.getter = &AyuSettings::disableMediaPreload,
		.setter = &AyuSettings::setDisableMediaPreload,
	});

	builder.addSubsectionTitle(rpl::single(u"App lock"_q));
	ayu.addToggle({
		.id = u"plusmod/appLockEnabled"_q,
		.title = rpl::single(u"Ask for password on startup"_q),
		.getter = [] {
			return AyuSettings::getInstance().plusModAppLockEnabled();
		},
		.setter = [=](bool value) {
			auto &settings = AyuSettings::getInstance();
			if (value && settings.plusModAppLockHash().isEmpty()) {
				AyuAppLock::ShowSetPasswordDialog();
				return;
			}
			if (!value && !settings.plusModAppLockHash().isEmpty()) {
				AyuAppLock::ShowDisablePasswordDialog();
				return;
			}
			settings.setPlusModAppLockEnabled(value);
		},
	});
	builder.addButton({
		.id = u"plusmod/setLockPassword"_q,
		.title = rpl::single(u"Set or change lock password"_q),
		.icon = { &st::menuIconLock },
		.onClick = [=] {
			AyuAppLock::ShowSetPasswordDialog();
		},
	});

	builder.addSkip();
	builder.addDivider();
	builder.addSkip();
}

const auto kMeta = BuildHelper({
	.id = AyuPlusMod::Id(),
	.parentId = AyuMain::Id(),
	.title = u"Plus Mod"_q,
	.icon = &st::menuIconLock,
}, [](SectionBuilder &builder) {
	auto ayu = AyuSectionBuilder(builder);

	builder.addSkip();
	BuildPlusMod(builder, ayu);
	builder.addSkip();
});

} // namespace

rpl::producer<QString> AyuPlusMod::title() {
	return rpl::single(u"Plus Mod"_q);
}

AyuPlusMod::AyuPlusMod(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void AyuPlusMod::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

} // namespace Settings
