/*
purple-core - the Work Mode core shared by Purple Telegram apps.
Licensed under the GNU General Public License, version 2 or later.
*/
#include "purple/purple_settings.h"

#include <algorithm>
#include <iostream>

using namespace Purple;

namespace {
int checks = 0;
int failures = 0;
void Check(bool condition, const char *what, int line) {
	++checks;
	if (!condition) {
		++failures;
		std::cerr << line << ": " << what << '\n';
	}
}
#define CHECK(...) Check(bool((__VA_ARGS__)), #__VA_ARGS__, __LINE__)

void TestRegistry() {
	const auto text = QString::fromUtf8(R"TOML(
version = 2
list_order = []
notifications.preview_always = ["user:17", "MAGIC_BOTS"]
premium.enabled = true
premium.enabled_p = false
focus_sync.enabled_p = true
focus_sync.enter_preset = "work"
last_seen.trade_hold = "12s"
playlists.menu_item_p = false
recording.headset_p = false
screen_time.budgets = [123, {target = "all", per_day = "45m"}]
schedule.enabled_p = true
schedule.rules = [{from = "22:00", to = "06:00", preset = "work", days = ["mon"]}]
devices."x.y" = " fixture "
media_reply.private = {voice = "both", round = "own", round_follow_voice = true}
media_reply.groups.round = "received"
media_reply.channels.voice = false
media_reply.sets."fixture.group" = {peers = ["chat:17"], text = "unknown", list = "Group"}
lists."a.b" = {members = [11], title = "Fixture", kinds = ["groups"], locked = true}
list_sets.fixture.list_order = [{list = "a.b", notify_p = false, stories = "unseen"}]
list_sets.unused.list_order = [{list = "a.b", show_mode = "never"}]
folder_sets.fixture.folders = [{name = "Fixture", notify_p = false, show_p = true}]
presets.work.list_order = ["*fixture", {list = "other", show_mode = "always"}]
presets.work.folders = ["*fixture", {name = "Other", enabled_p = false}]
presets.work.views = [{name = "Other", list_order = [{list = "a.b", notify_p = false}]}]
peek.ready_timeout_seconds = 2
recent.stay_visible_after_close = "4m"
overrides.hide_scope = "keep_in_folder"
suggestions.hide_invisible_p = false
sync.send_after_save_p = true
playback.after_voice = "resume_music"
[[schedule.rulesets]]
name = "Weekends"
[[schedule.rulesets.rules]]
from = "09:00"
to = "11:00"
preset = "missing"
enabled_p = false
days = ["sat"]
)TOML");
	const auto traced = ParseSettingsWithTrace(text, u"global.toml"_q);
	const auto plain = ParseSettings(text, u"global.toml"_q);
	CHECK(traced.ok());
	CHECK(traced.settings == plain.settings);
	CHECK(traced.warnings == plain.warnings);
	CHECK(traced.readRoots == plain.readRoots);
	CHECK(plain.reads.empty());
	for (const auto &read : traced.reads) {
		const auto descriptor = FindSettingDescriptor(read.address);
		CHECK(descriptor && descriptor->id == read.id);
	}
	const auto observed = [&](SettingId id, SettingAddress address) {
		return std::any_of(traced.reads.begin(), traced.reads.end(),
			[&](const auto &read) {
				return read.id == id && read.address == address && read.present
					&& read.sourcePath == u"global.toml"_q && read.line > 0;
			});
	};
	const auto headset = SettingAddress{ u"recording"_q, u"headset_p"_q };
	const auto peers = SettingAddress{ u"media_reply"_q, u"sets"_q, u"fixture.group"_q, u"peers"_q };
	const auto folderNotify = SettingAddress{
		u"folder_sets"_q, u"fixture"_q, u"folders"_q, size_t(0), u"notify_p"_q };
	const auto nestedDays = SettingAddress{
		u"schedule"_q, u"rulesets"_q, size_t(0), u"rules"_q, size_t(0), u"days"_q };
	CHECK(observed(SettingId::Headset, headset));
	CHECK(observed(SettingId::MediaPeers, peers));
	CHECK(observed(SettingId::FolderNotify, folderNotify));
	CHECK(observed(SettingId::RuleDays, nestedDays));
	CHECK(EffectiveSettingValue(traced.settings, headset) == QVariant(false));
	CHECK(EffectiveSettingValue(traced.settings, nestedDays).toStringList().size() == 1);
	CHECK(EffectiveSettingValue(traced.settings,
		{ u"peek"_q, u"ready_timeout_seconds"_q }) == QVariant(10));
	CHECK(!EffectiveSettingValue(traced.settings,
		{ u"screen_time"_q, u"budgets"_q, size_t(0), u"target"_q }).isValid());
	CHECK(EffectiveSettingValue(traced.settings,
		{ u"screen_time"_q, u"budgets"_q, size_t(1), u"snooze"_q }) == QVariant(300));
	CHECK(SettingsScope(peers) == SettingScope::PerAccount);
	CHECK(SettingsScope({ u"lists"_q, u"a.b"_q, u"members"_q }) == SettingScope::PerAccount);
	CHECK(SettingsScope({ u"lists"_q, u"a.b"_q, u"title"_q }) == SettingScope::AppWide);
	CHECK(SettingsScope({ u"last_seen"_q, u"trade_cooldown"_q }) == SettingScope::AppWide);
	CHECK(SettingsScope(SettingAddress{ u"version"_q }) == SettingScope::FileLocal);
	CHECK(!FindSettingDescriptor({ u"media_reply"_q, u"sets"_q, u"fixture.group"_q, u"text"_q }));
	CHECK(!FindSettingDescriptor({ u"recording"_q, u"novel"_q }));
	CHECK(DescribeSetting(SettingId::Music).codec == SettingCodec::Future);
	CHECK(DescribeSetting(SettingId::RetiredRootOrder).codec == SettingCodec::Retired);
	CHECK(ParseSettingsWithTrace({}, {}).reads.size() == plain.readRoots.size());
	CHECK(!ParseSettingsWithTrace(u"[[schedule.rules]"_q, {}).ok());
}

void TestLayerTrace() {
	auto options = SettingsLayerOptions();
	options.traceReads = true;
	options.accountGood = SettingsLayerText{
		u"last_seen.trade_hold = '9s'\npeek.tap = '7s'\n"_q, u"good.toml"_q };
	const auto result = LayerSettings(
		u"last_seen.trade_hold = '8s'\npeek.tap = '6s'\n"_q,
		u"global.toml"_q, u"[broken"_q, u"account.toml"_q, options);
	CHECK(result.account.usedGood);
	CHECK(result.inactive.size() == 1);
	CHECK(result.effective.settings.lastSeen.tradeHoldSeconds == 9);
	CHECK(PeekTapSeconds(result.effective.settings) == 6);
	for (const auto &expected : {
			std::pair{ SettingId::TradeHold, u"good.toml"_q },
			std::pair{ SettingId::Tap, u"global.toml"_q } }) {
		CHECK(std::any_of(result.effective.reads.begin(), result.effective.reads.end(),
			[&](const auto &read) { return read.id == expected.first && read.sourcePath == expected.second; }));
	}
}
} // namespace

int main() {
	TestRegistry();
	TestLayerTrace();
	std::cout << checks << " checks, " << failures << " failures\n";
	return failures ? 1 : 0;
}
