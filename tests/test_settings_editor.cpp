/*
purple-core - the Work Mode core shared by Purple Telegram apps.
Licensed under the GNU General Public License, version 2 or later.
*/
#include "purple/purple_settings.h"
#include "purple/purple_settings_edit.h"

#include <algorithm>
#include <iostream>
#include <string_view>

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
privacy_screen.world_clocks = [{zone = "Asia/Tehran", label = "Tehran"}]
privacy_screen.weather_town = "Oslo"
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
playback.floating_round_size = "320px"
playback.floating_round_size_mobile = "30%"
copy.markdown_structure_p = false
time_pulse.enabled_p = true
time_pulse.label_p = false
time_pulse.interval = "1m"
time_pulse.duration = "15s"
time_pulse.idle_after = "45s"
time_pulse.reset_after = "7m"
time_pulse.cycle = ["gentle", "very_strong"]
time_pulse.levels.gentle = { color = "#ABCDE0", strength = 0.25, breaths = 1 }
time_pulse.levels.stronger.breaths = 3
time_pulse.levels.very_strong.color = "#EF1234"
hints.badge_opacity_percent = 60
hints.symbols_p = false
archive.days = 90
archive.timed_download = "on_open"
archive.days_by_class.direct = 30
call_snapshot = { self_p = true, screens_p = false, quality = "best", labels_p = false, format = "jpeg", folder = "", copy_p = false }
archive.timed_download_by_class.bot = "off"
archive.chats."user:17" = {ordinary_on_arrival = true, timed_download = "off"}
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
	CHECK(traced.ok() && !traced.traceIncomplete);
	CHECK(traced.settings == plain.settings);
	CHECK(traced.warnings == plain.warnings);
	CHECK(traced.readRoots == plain.readRoots);
	CHECK(plain.reads.empty() && !plain.traceIncomplete);
	for (const auto &read : traced.reads) {
		const auto descriptor = FindSettingDescriptor(read.address);
		CHECK(descriptor && descriptor->id == read.id);
	}
	// Match every registered path variant against actual reader traffic.
	// A shared key name in another reader must never satisfy this check.
	for (size_t i = 0; i < size_t(SettingId::Count); ++i) {
		const auto &descriptor = DescribeSetting(SettingId(i));
		if (descriptor.codec == SettingCodec::Future) continue;
		const auto patterns = QString::fromLatin1(descriptor.patterns.data(),
			qsizetype(descriptor.patterns.size())).split('|');
		for (const auto &pattern : patterns) {
			const auto parts = pattern.split('.');
			const auto covers = [&](const SettingRead &read) {
				if (read.id != descriptor.id || qsizetype(read.address.size()) != parts.size()) {
					return false;
				}
				for (qsizetype j = 0; j != parts.size(); ++j) {
					const auto key = std::get_if<QString>(&read.address[size_t(j)]);
					if (key ? (parts[j] != "*" && parts[j] != *key) : parts[j] != "[]") {
						return false;
					}
				}
				return true;
			};
			const auto covered = std::any_of(traced.reads.begin(), traced.reads.end(), covers);
			if (!covered) std::cerr << "Uncovered settings reader path " << pattern.toStdString() << '\n';
			CHECK(covered);
		}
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
	CHECK(std::any_of(traced.reads.begin(), traced.reads.end(), [&](const SettingRead &read) {
		return read.id == SettingId::FolderNotify && read.address == folderNotify
			&& read.effective == QVariant(false) && !read.consumer.isEmpty();
	}));
	CHECK(observed(SettingId::RuleDays, nestedDays));
	const auto worldClock = SettingAddress{
		u"privacy_screen"_q, u"world_clocks"_q, size_t(0), u"zone"_q };
	CHECK(observed(SettingId::WorldClockZone, worldClock));
	CHECK(SettingsScope(worldClock) == SettingScope::AppWide);
	const auto weatherTown = SettingAddress{ u"privacy_screen"_q, u"weather_town"_q };
	CHECK(SettingsScope(weatherTown) == SettingScope::AppWide);
	CHECK(EffectiveSettingValue(traced.settings, weatherTown) == QVariant(u"Oslo"_q));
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
	CHECK(!result.effective.traceIncomplete);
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
// Run against a scratch build with either the nested days pattern removed
// or the nested rule table omitted from the trace index.
void TestIncompleteTrace() {
	const auto text = uR"toml([schedule]
rules = [{from = "09:00", to = "10:00", preset = "normal", days = ["mon"]}]
[[schedule.rulesets]]
name = "Fixture"
[[schedule.rulesets.rules]]
from = "10:00"
to = "11:00"
preset = "normal"
days = ["tue"]
)toml"_q;
	const auto path = u"fixture.toml"_q;
	const auto plain = ParseSettings(text, path);
	CHECK(plain.ok() && !plain.traceIncomplete && plain.reads.empty());
	CHECK(plain.settings.schedule.rules.size() == 1);
	CHECK(!plain.settings.schedule.rulesets.empty()
		&& plain.settings.schedule.rulesets.back().rules.size() == 1);
	const auto traced = ParseSettingsWithTrace(text, path);
	CHECK(traced.ok() && traced.traceIncomplete);
	CHECK(traced.settings == plain.settings);
	CHECK(traced.warnings == plain.warnings);
	CHECK(std::any_of(traced.reads.begin(), traced.reads.end(), [](const auto &read) {
		return read.id == SettingId::RuleDays && read.address.size() == 4 && read.present;
	}));
	CHECK(std::none_of(traced.reads.begin(), traced.reads.end(), [](const auto &read) {
		return read.id == SettingId::RuleDays && read.address.size() == 6;
	}));
	auto options = SettingsLayerOptions();
	options.traceReads = true;
	const auto layered = LayerSettings(text, path, {}, u"own.toml"_q, options);
	CHECK(layered.effective.ok() && layered.effective.traceIncomplete);
	CHECK(layered.effective.settings.schedule == plain.settings.schedule);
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
void TestTimePulseEdits() {
	using Op = SettingsCollectionOp;
	const auto source = QByteArray("[time_pulse]\n"
		"cycle = ['gentle'] # cycle\n"
		"interval = '5m' # minutes\n"
		"[time_pulse.levels.gentle]\n"
		"strength = 0.5 # strength\n");
	const auto revision = MapSettingsSource(source).revision;
	const auto level = [&](const QString &key, SettingScalar value) {
		return EditSettingScalar(source, revision,
			{ u"time_pulse"_q, u"levels"_q, u"gentle"_q, key }, value);
	};
	const auto strength = level(u"strength"_q, 0.25);
	CHECK(strength.ok() && strength.bytes.contains("strength = 0.25 # strength"));
	CHECK(ParseSettings(QString::fromUtf8(strength.bytes), {}).settings.timePulse.look(
		TimePulseLevel::Gentle).strength == 0.25);
	CHECK(EffectiveSettingValue(ParseSettings({}, {}).settings,
		{u"time_pulse"_q, u"levels"_q, u"very_strong"_q, u"breaths"_q}).toInt() == 3);
	CHECK(!level(u"strength"_q, -0.1).ok());
	CHECK(!level(u"strength"_q, 1.01).ok());
	CHECK(level(u"breaths"_q, int64(5)).ok());
	CHECK(!level(u"breaths"_q, int64(0)).ok());
	CHECK(!level(u"breaths"_q, int64(6)).ok());
	CHECK(level(u"color"_q, u"#265E9A"_q).ok());
	CHECK(!level(u"color"_q, u"green"_q).ok());
	const auto boldness = SettingAddress{u"time_pulse"_q, u"boldness"_q};
	CHECK(EffectiveSettingValue(ParseSettings({}, {}).settings, boldness).toString() == u"bold"_q);
	const auto intense = EditSettingScalar(source, revision, boldness, SettingScalar(u"intense"_q));
	CHECK(intense.ok());
	CHECK(ParseSettings(QString::fromUtf8(intense.bytes), {}).settings.timePulse.boldness
		== TimePulseBoldness::Intense);
	CHECK(!EditSettingScalar(source, revision, boldness, SettingScalar(u"loud"_q)).ok());
	const auto interval = SettingAddress{u"time_pulse"_q, u"interval"_q};
	CHECK(EditSettingScalar(source, revision, interval, SettingScalar(u"1m"_q)).ok());
	CHECK(!EditSettingScalar(source, revision, interval, SettingScalar(u"off"_q)).ok());
	const auto cycle = SettingAddress{u"time_pulse"_q, u"cycle"_q};
	CHECK(EditSettingArray(source, revision, cycle, {Op::Insert, 1, 0, u"very_strong"_q}).ok());
	CHECK(!EditSettingArray(source, revision, cycle, {Op::Insert, 1, 0, u"invalid"_q}).ok());
	CHECK(!EditSettingArray(source, revision, cycle, {Op::Erase, 0}).ok());
}

void TestFloatingRoundSizeEdits() {
	const auto source = QByteArray("[playback]\n"
		"floating_round_size = '320px' # desktop\n"
		"floating_round_size_mobile = '30%' # mobile\n");
	const auto edit = [&](const QString &key, const QString &value) {
		return EditSettingScalar(source, MapSettingsSource(source).revision,
			{ u"playback"_q, key }, SettingScalar(value));
	};
	const auto desktop = u"floating_round_size"_q;
	const auto mobile = u"floating_round_size_mobile"_q;
	const auto changed = edit(mobile, u"90%"_q);
	CHECK(changed.ok() && changed.bytes == QByteArray("[playback]\n"
		"floating_round_size = '320px' # desktop\n"
		"floating_round_size_mobile = '90%' # mobile\n"));
	CHECK(edit(desktop, u"chat"_q).ok());
	CHECK(edit(desktop, u"480px"_q).ok());
	CHECK(edit(mobile, u"20%"_q).ok());
	CHECK(!edit(desktop, u"30%"_q).ok());
	CHECK(!edit(mobile, u"320px"_q).ok());
	CHECK(!edit(desktop, u"481px"_q).ok());
	CHECK(!edit(mobile, u"19%"_q).ok());
}

void TestOrderedEdits() {
	using Op = SettingsCollectionOp;
	const auto members = SettingAddress{ u"lists"_q, u"a.b"_q, u"members"_q };
	const auto editArray = [](const QByteArray &bytes, const SettingAddress &address,
			const SettingsArrayEdit &edit) {
		return EditSettingArray(bytes, MapSettingsSource(bytes).revision, address, edit);
	};
	const auto empty = QByteArray("[lists.'a.b']\n# keep\n");
	const auto forked = editArray(empty, members, { Op::Insert, 0, 0, int64(19) });
	CHECK(forked.ok() && forked.bytes.startsWith("[lists.'a.b']\nmembers = [19]\n"));
	CHECK(EditSettingScalar(forked.bytes, MapSettingsSource(forked.bytes).revision,
		members, std::nullopt).bytes == empty);
	const auto array = QByteArray(
		"lists.'a.b'.members = [\r\n"
		"  17,  # first\r\n"
		"  # anchored\r\n"
		"  0x22, # second\r\n"
		"  5 # third\r\n"
		"] # array");
	const auto moved = editArray(array, members, { Op::Move, 0, 2 });
	CHECK(moved.ok() && moved.bytes.contains("0x22, # second\r\n  # anchored\r\n  5, # third\r\n  17  # first"));
	CHECK(editArray(moved.bytes, members, { Op::Move, 2, 0 }).bytes == array);
	const auto removed = editArray(array, members, { Op::Erase, 1 });
	CHECK(removed.ok() && removed.bytes.contains("# anchored\r\n  5 # third"));
	CHECK(!removed.bytes.contains("# second"));
	const auto copied = editArray(array, members, { Op::Duplicate, 1, 0 });
	CHECK(copied.ok() && copied.bytes.count("0x22, # second") == 2);
	const auto appended = editArray(array, members, { Op::Insert, 3, 0, int64(7) });
	CHECK(appended.ok() && appended.bytes.contains("5, # third\r\n  7\r\n] # array"));
	const auto mixed = QByteArray("presets.x.list_order = ['*a', {list = 'a', extra = {a=1}}]");
	const auto order = SettingAddress{ u"presets"_q, u"x"_q, u"list_order"_q };
	const auto duplicated = editArray(mixed, order, { Op::Duplicate, 1, 1 });
	CHECK(duplicated.ok() && duplicated.bytes.count("extra = {a=1}") == 2);
	CHECK(editArray(mixed, order, { Op::Replace, 0, 0, QString(u"*b"_q) })
		.bytes.contains("['*b', {list = 'a', extra = {a=1}}]"));
	const auto rejected = editArray(mixed, order, { Op::Insert, 0, 0,
		QByteArray("'\x2a" "a'\nunknown = true") });
	CHECK(!rejected.ok() && rejected.bytes == mixed);
}

void TestBulkAndReferences() {
	using Op = SettingsCollectionOp;
	const auto global = QByteArray(
		"[lists.friends]\n"
		"title = 'Friends'\n"
		"members = [\n"
		"  17, # original A\n"
		"  22, # original B\n"
		"]\n"
		"[[presets.work.list_order]]\n"
		"list = 'friends'\n"
		"unknown = 'keep'\n"
		"[list_sets.a]\n"
		"list_order = ['*b', {list = 'friends'}]\n");
	const auto own = QByteArray("# own fixture\n");
	const auto at = SettingAddress{ u"lists"_q, u"friends"_q, u"members"_q };
	const auto name = SettingAddress{ u"lists"_q, u"friends"_q };
	const auto entry = SettingAddress{
		u"presets"_q, u"work"_q, u"list_order"_q, size_t(0), u"list"_q };
	const auto moved = EditSettingListMembers(own, MapSettingsSource(own).revision,
		u"friends"_q, { 22, 17, 3 }, global);
	CHECK(moved.ok());
	CHECK(moved.bytes.contains("22, # original B\n  17, # original A\n  3,"));
	CHECK(moved.bytes.contains("# own fixture"));
	CHECK(!moved.bytes.contains("title"));
	const auto reset = EditSettingScalar(moved.bytes, MapSettingsSource(moved.bytes).revision,
		at, std::nullopt);
	CHECK(reset.ok() && reset.bytes == own);
	const auto empty = EditSettingListMembers(own, MapSettingsSource(own).revision,
		u"friends"_q, {}, global);
	CHECK(empty.ok() && empty.bytes.contains("members = [\n]"));
	const auto grouped = ApplySettingsEdits(global, MapSettingsSource(global).revision, {
		{ name, SettingsObjectEdit{ Op::Rename, u"team"_q } },
		{ entry, std::optional<SettingScalar>(SettingScalar(u"team"_q)) },
		{ { u"list_sets"_q, u"a"_q, u"list_order"_q, size_t(1), u"list"_q },
			std::optional<SettingScalar>(SettingScalar(u"team"_q)) },
	});
	CHECK(grouped.ok() && grouped.bytes.contains("[lists.team]"));
	CHECK(grouped.bytes.contains("list = 'team'\nunknown = 'keep'"));
	CHECK(grouped.bytes.contains("['*b', {list = 'team'}]"));
	CHECK(!ApplySettingsEdits("x = [", MapSettingsSource("x = [").revision, {}).ok());
}

void TestBulkMemberSlots() {
	const auto bulk = [](const QByteArray &bytes, std::vector<PeerIdValue> ids) {
		return EditSettingListMembers(bytes, MapSettingsSource(bytes).revision,
			u"fixture"_q, ids);
	};
	const auto multiline = QByteArray(
		"lists.fixture.members = [\r\n"
		"  0x0F, # first\r\n"
		"  # anchored\r\n"
		"  6, # discarded\r\n"
		"  15, # duplicate\r\n"
		"  -3 # last\r\n"
		"] # keep\r\nother = 'unchanged'");
	CHECK(bulk(multiline, { 15, 6, -3 }).bytes == multiline);
	const auto trimmed = bulk(multiline, { -3, 15 });
	CHECK(trimmed.status == SettingsEditStatus::Changed);
	CHECK(trimmed.bytes == "lists.fixture.members = [\r\n"
		"  -3, # last\r\n"
		"  # anchored\r\n"
		"  0x0F # first\r\n"
		"] # keep\r\nother = 'unchanged'");
	const auto compact = QByteArray("lists.fixture.members = [1, 2]");
	CHECK(bulk(compact, { 2, 3, 4, 1 }).bytes == "lists.fixture.members = [2, 3, 4, 1]");
	const auto grown = bulk("lists.fixture.members = [\n  1 # one\n]", { 2, 3, 1 });
	CHECK(grown.bytes == "lists.fixture.members = [\n  2,\n  3,\n  1 # one\n]");
	const auto dropped = bulk("lists.fixture.members = [1, 2, 3]", {});
	CHECK(dropped.ok() && ParseSettings(QString::fromUtf8(dropped.bytes), {})
		.settings.lists.front().members.empty());
	const auto empty = bulk("lists.fixture.members = []", { 9, 4 });
	CHECK(empty.bytes == "lists.fixture.members = [9, 4]");
	const auto invalid = QByteArray("lists.fixture.members = [1, 'unresolved']");
	CHECK(bulk(invalid, { 1 }).bytes == invalid && !bulk(invalid, { 1 }).ok());
	const auto compactComment = QByteArray("lists.fixture.members = [1, 2, # two\n  3]");
	const auto rejected = bulk(compactComment, { 2, 1, 3 });
	CHECK(rejected.status == SettingsEditStatus::Unsupported && rejected.bytes == compactComment);
}

void TestRawValueBoundaries() {
	using Op = SettingsCollectionOp;
	const auto array = SettingAddress{ u"schedule"_q, u"rulesets"_q };
	const auto object = SettingAddress{ u"lists"_q, u"fixture"_q };
	const auto record = QByteArray("{name = 'New'}");
	for (const auto &suffix : {
			QByteArray(" # unowned comment"),
			QByteArray("\n# unowned comment"),
			QByteArray("\nextra = 1"),
			QByteArray("]\nextra = [2"),
			QByteArray("\n[elsewhere]\nextra = 1") }) {
		const auto payload = record + suffix;
		for (const auto &source : {
				QByteArray("unknown = [8] # untouched\n"),
				QByteArray("schedule.rulesets = [{name = 'Old'}]\nunknown = true\n"),
				QByteArray("[[schedule.rulesets]]\nname = 'Old'\n[unknown]\nkeep = true\n") }) {
			const auto revision = MapSettingsSource(source).revision;
			const auto inserted = EditSettingArray(source, revision, array, { Op::Insert, 0, 0, payload });
			CHECK(inserted.status == SettingsEditStatus::InvalidValue && inserted.bytes == source);
			if (source.contains("rulesets")) {
				const auto replaced = EditSettingArray(source, revision, array, { Op::Replace, 0, 0, payload });
				CHECK(replaced.status == SettingsEditStatus::InvalidValue && replaced.bytes == source);
			}
		}
		for (const auto &source : {
				QByteArray("# top\nunknown = 7"),
				QByteArray("lists = { old = {title = 'Hold'} }\nunknown = 7") }) {
			const auto revision = MapSettingsSource(source).revision;
			const auto result = EditSettingObject(source, revision, object, { Op::Insert, {}, 0, payload });
			CHECK(result.status == SettingsEditStatus::InvalidValue && result.bytes == source);
			const auto replace = EditSettingObject(source, revision,
				{ u"lists"_q, u"old"_q }, { Op::Replace, {}, 0, payload });
			CHECK(replace.status == SettingsEditStatus::Unsupported && replace.bytes == source);
		}
	}
	// This newline, comment and bracket are inside one valid nested value.
	const auto confined = QByteArray("{name = 'New ] # literal', extra = [\n"
		"  1, # owned comment\n  2\n]}");
	const auto inlineSource = QByteArray("schedule.rulesets = [{name = 'Old'}]\nunknown = 7");
	const auto inserted = EditSettingArray(inlineSource, MapSettingsSource(inlineSource).revision,
		array, { Op::Insert, 0, 0, confined });
	CHECK(inserted.ok() && inserted.bytes == "schedule.rulesets = [" + confined
		+ ", {name = 'Old'}]\nunknown = 7");
	const auto objectSource = QByteArray("unknown = 7 # keep");
	const auto insertedObject = EditSettingObject(objectSource, MapSettingsSource(objectSource).revision,
		object, { Op::Insert, {}, 0, confined });
	CHECK(insertedObject.ok() && insertedObject.bytes == "unknown = 7 # keep\n[lists.fixture]\n"
		"name = 'New ] # literal'\nextra = [\n  1, # owned comment\n  2\n]");
}

void TestObjectEdits() {
	using Op = SettingsCollectionOp;
	const auto input = QByteArray(
		"[lists.'a.b'] # first\n"
		"title = 'A'\n"
		"# independent\n"
		"[unknown]\n"
		"name = 1\n"
		"[lists.'a.b'.extra]\n"
		"keep = [1, { x = true }]\n"
		"[lists.c] # second\n"
		"title = 'C'\n");
	const auto a = SettingAddress{ u"lists"_q, u"a.b"_q };
	const auto editObject = [](const QByteArray &bytes, const SettingAddress &address,
			const SettingsObjectEdit &edit) {
		return EditSettingObject(bytes, MapSettingsSource(bytes).revision, address, edit);
	};
	const auto renamed = editObject(input, a, { Op::Rename, u"new.name"_q });
	CHECK(renamed.ok() && renamed.bytes.contains("[lists.'new.name'.extra]"));
	CHECK(renamed.bytes.contains("# independent\n[unknown]\nname = 1"));
	const auto copied = editObject(input, a, { Op::Duplicate, u"copy.name"_q });
	CHECK(copied.ok() && copied.bytes.contains("[lists.'copy.name'] # first"));
	CHECK(copied.bytes.contains("[lists.'copy.name'.extra]\nkeep = [1, { x = true }]"));
	CHECK(copied.bytes.count("# independent") == 1);
	const auto moved = editObject(input, a, { Op::Move, {}, 1 });
	CHECK(moved.ok() && moved.bytes.indexOf("[lists.c]") < moved.bytes.indexOf("[lists.'a.b']"));
	CHECK(moved.bytes.contains("# independent\n[unknown]\nname = 1"));
	const auto deleted = editObject(input, a, { Op::Erase });
	CHECK(deleted.ok() && deleted.bytes == "# independent\n[unknown]\nname = 1\n[lists.c] # second\ntitle = 'C'\n");
	const auto inlineInput = QByteArray("lists = { 'a.b' = {title = 'A', extra = 1}, c = {} }");
	CHECK(editObject(inlineInput, a, { Op::Rename, u"new.name"_q }).bytes
		== "lists = { 'new.name' = {title = 'A', extra = 1}, c = {} }");
	const auto duplicateInline = editObject(inlineInput, a, { Op::Duplicate, u"clone"_q });
	CHECK(duplicateInline.ok() && duplicateInline.bytes ==
		"lists = { 'a.b' = {title = 'A', extra = 1}, c = {}, 'clone' = {title = 'A', extra = 1} }");
	const auto splitInline = QByteArray("lists = { 'a.b'.title = 'A', 'a.b'.extra = true, c = {} }");
	const auto unsupported = editObject(splitInline, a, { Op::Duplicate, u"clone"_q });
	CHECK(unsupported.status == SettingsEditStatus::Unsupported && unsupported.bytes == splitInline);
	const auto dotted = QByteArray("lists.'a.b'.title = 'A'\nlists.'a.b'.extra = true");
	CHECK(editObject(dotted, a, { Op::Erase }).bytes.isEmpty());
	const auto exists = editObject(input, a, { Op::Duplicate, u"c"_q });
	CHECK(!exists.ok() && exists.bytes == input);
}

void TestArrayTables() {
	using Op = SettingsCollectionOp;
	const auto input = QByteArray(
		"[[schedule.rulesets]] # first\n"
		"name = 'First'\n"
		"[unknown]\n"
		"x = 1\n"
		"[[schedule.rulesets.rules]] # child\n"
		"from = '09:00'\n"
		"to = '10:00'\n"
		"preset = 'normal'\n"
		"[[schedule.rulesets]] # second\n"
		"name = 'Second'\n"
		"unknown = {keep = true}");
	const auto rulesets = SettingAddress{ u"schedule"_q, u"rulesets"_q };
	const auto edit = [&](const QByteArray &bytes, const SettingsArrayEdit &op) {
		return EditSettingArray(bytes, MapSettingsSource(bytes).revision, rulesets, op);
	};
	const auto moved = edit(input, { Op::Move, 0, 1 });
	CHECK(moved.ok() && moved.bytes.indexOf("name = 'Second'") < moved.bytes.indexOf("name = 'First'"));
	CHECK(moved.bytes.endsWith("preset = 'normal'"));
	CHECK(moved.bytes.contains("[unknown]\nx = 1"));
	const auto copied = edit(input, { Op::Duplicate, 0, 1, false, u"Copy"_q });
	CHECK(copied.ok() && copied.bytes.contains("name = 'Copy'"));
	CHECK(copied.bytes.count("[[schedule.rulesets.rules]] # child") == 2);
	const auto inserted = edit(input, { Op::Insert, 1, 0, QByteArray("{name = 'Third', extra = [8]}") });
	CHECK(inserted.ok() && inserted.bytes.contains("name = 'Third'\nextra = [8]"));
	const auto only = QByteArray("[[schedule.rulesets]]\nname = 'Only'");
	const auto removed = edit(only, { Op::Erase, 0 });
	CHECK(removed.ok() && removed.bytes == "schedule.rulesets = []");
	CHECK(EditSettingScalar(only, MapSettingsSource(only).revision,
		rulesets, std::nullopt).bytes.isEmpty());
	const auto group = ApplySettingsEdits(input, MapSettingsSource(input).revision, {
		{ rulesets, SettingsArrayEdit{ Op::Move, 0, 1 } },
		{ { u"not_registered"_q }, std::optional<SettingScalar>(SettingScalar(false)) },
	});
	CHECK(!group.ok() && group.bytes == input);
}
} // namespace

int main(int argc, char **argv) {
	if (argc == 2 && std::string_view(argv[1]) == "--check-incomplete-trace") {
		TestIncompleteTrace();
		std::cout << checks << " checks, " << failures << " failures\n";
		return failures ? 1 : 0;
	}
	TestRegistry();
	TestLayerTrace();
	TestScalarEdits();
	TestFloatingRoundSizeEdits();
	TestTimePulseEdits();
	TestOrderedEdits();
	TestObjectEdits();
	TestBulkAndReferences();
	TestBulkMemberSlots();
	TestRawValueBoundaries();
	TestArrayTables();
	std::cout << checks << " checks, " << failures << " failures\n";
	return failures ? 1 : 0;
}
