/*
purple-core - the Work Mode core shared by Purple Telegram apps.
Licensed under the GNU General Public License, version 2 or later.
*/
#include "purple/purple_settings.h"
#include "purple/purple_settings_edit.h"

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
void TestScalarEdits() {
	const auto original = QByteArray("\xef\xbb\xbf") + QByteArray(
		"# fixture\r\n"
		"version  =  +2 # retain\r\n"
		"lists.'m.😊' = { unknown = 'é', title = 'old', members = [] }\r\n"
		"[screen_time]\r\n"
		"retention_days = 90 # note\r\n"
		"[peek]\r\n"
		"auto_off = \"\"\"fake header\r\n"
		"[recording]\r\n"
		"\"\"\"\r\n"
		"tap = '2m'");
	const auto revise = [](const QByteArray &bytes, const SettingAddress &address,
			std::optional<SettingScalar> value) {
		return EditSettingScalar(bytes, MapSettingsSource(bytes).revision, address, value);
	};
	const auto title = SettingAddress{ u"lists"_q, u"m.😊"_q, u"title"_q };
	const auto map = MapSettingsSource(original);
	CHECK(map.ok());
	const auto at = std::find_if(map.nodes.begin(), map.nodes.end(),
		[&](const auto &node) { return node.address == title; });
	CHECK(at != map.nodes.end() && at->token
		&& original.mid(at->token->begin, at->token->end - at->token->begin) == "'old'");
	const auto updated = revise(original, title, SettingScalar(u"new é"_q));
	auto expected = original;
	expected.replace("title = 'old'", "title = 'new é'");
	CHECK(updated.status == SettingsEditStatus::Changed);
	CHECK(updated.bytes == expected);
	CHECK(revise(updated.bytes, title, SettingScalar(u"new é"_q)).bytes == updated.bytes);
	CHECK(EditSettingScalar(updated.bytes, map.revision, title, std::nullopt).status
		== SettingsEditStatus::StaleRevision);
	const auto removed = revise(original, title, std::nullopt);
	expected = original;
	expected.replace("title = 'old', ", "");
	CHECK(removed.ok() && removed.bytes == expected);
	CHECK(revise(original, { u"version"_q }, SettingScalar(int64(2))).bytes == original);
	const auto inserted = revise(original,
		{ u"peek"_q, u"ready_timeout_seconds"_q }, SettingScalar(int64(301)));
	CHECK(inserted.ok() && inserted.bytes.endsWith("tap = '2m'\r\nready_timeout_seconds = 301"));
	for (const auto broken : { QByteArray("x = ["), QByteArray("x = 1\nx = 2"),
			QByteArray("x.y = 1\nx = 2"), QByteArray("# \xff") }) {
		const auto edit = revise(broken, { u"version"_q }, SettingScalar(int64(2)));
		CHECK(edit.status == SettingsEditStatus::InvalidSource && edit.bytes == broken);
	}
	const auto dotted = QByteArray("peek . tap = '2m' # remove\nx = nan");
	const auto reset = revise(dotted, { u"peek"_q, u"tap"_q }, std::nullopt);
	CHECK(reset.ok() && reset.bytes == "x = nan");
	const auto aot = QByteArray("[[schedule.rulesets]]\nname = 'A'\n"
		"[[schedule.rulesets.rules]]\nfrom = '09:00'\nto = '10:00'\npreset = 'normal'");
	const auto field = SettingAddress{ u"schedule"_q, u"rulesets"_q, size_t(0),
		u"rules"_q, size_t(0), u"enabled_p"_q };
	const auto rule = revise(aot, field, SettingScalar(false));
	CHECK(rule.ok() && rule.bytes.endsWith("preset = 'normal'\nenabled_p = false"));
	CHECK(revise(rule.bytes, field, std::nullopt).bytes == aot);
	const auto inlineDotted = QByteArray("media_reply = { private.voice = 'own', other = true }");
	const auto voice = SettingAddress{ u"media_reply"_q, u"private"_q, u"voice"_q };
	CHECK(revise(inlineDotted, voice, std::nullopt).bytes == "media_reply = { other = true }");
	CHECK(revise(QByteArray("peek = {}"), { u"peek"_q, u"tap"_q },
		SettingScalar(u"2m"_q)).bytes == "peek = {tap = \"2m\"}");
	CHECK(revise(QByteArray(), { u"version"_q }, SettingScalar(int64(2))).bytes == "version = 2");
}
} // namespace

int main() {
	TestRegistry();
	TestLayerTrace();
	TestScalarEdits();
	std::cout << checks << " checks, " << failures << " failures\n";
	return failures ? 1 : 0;
}
