/*
purple-core - the Work Mode core shared by Purple Telegram apps.
https://github.com/NightMachinery/purple-core

Licensed under the GNU General Public License, version 2 or (at your
option) any later version.
*/

// Standalone tests for the Purple config core. tdesktop has no unit test
// framework in the app target - cmake/tests.cmake builds visual GUI test apps
// behind DESKTOP_APP_TEST_APPS - and the parser and splicer are deliberately
// free of tdesktop dependencies, so they compile straight into this harness.
// Run with purple/test_config.sh.

#include "purple/purple_archive_v2_media.h"
#include "purple/purple_engine.h"
#include "purple/purple_account_files.h"
#include "purple/purple_config_sync.h"
#include "purple/purple_config_diff.h"
#include "purple/purple_config_payload.h"
#include "purple/purple_local_choice.h"
#include "purple/purple_passcode.h"
#include "purple/purple_screentime.h"
#include "purple/purple_settings.h"
#include "purple/purple_splice.h"
#include "purple/purple_state.h"
#include "purple/purple_sync_json.h"
#include "purple/purple_sync_envelope.h"
#include "purple/purple_sync_directory.h"
#include "purple/purple_sync_inventory.h"
#include "purple/purple_sync_local_state.h"
#include "purple/purple_sync_status.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QStringList>
#include <QtCore/QTimeZone>

#include <cstdio>
#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <random>
#include <tuple>
#include <type_traits>
#include <utility>

namespace {

auto Checks = 0;
auto Failures = 0;
const char *Section = "";

void Report(bool ok, const QString &what, int line) {
	++Checks;
	if (!ok) {
		++Failures;
		std::printf("  FAIL  %s:%d  %s\n", Section, line, qPrintable(what));
	}
}

#define CHECK(cond) Report((cond), u"" #cond ""_q, __LINE__)
#define CHECK_EQ(a, b) Report( \
	(a) == (b), \
	u"%1 == %2, got '%3' vs '%4'"_q.arg(u"" #a ""_q, u"" #b ""_q) \
		.arg(Describe(a), Describe(b)), \
	__LINE__)

[[nodiscard]] QString Describe(const QString &value) {
	return value;
}

template <typename T>
	requires std::is_integral_v<T>
[[nodiscard]] QString Describe(T value) {
	if constexpr (std::is_same_v<T, bool>) {
		return value ? u"true"_q : u"false"_q;
	} else {
		return QString::number(qlonglong(value));
	}
}

[[nodiscard]] QString Describe(const std::vector<QString> &value) {
	return u"["_q + QStringList(value.begin(), value.end()).join(u", "_q)
		+ u"]"_q;
}

[[nodiscard]] QString Describe(const std::vector<Purple::PeerIdValue> &value) {
	auto parts = QStringList();
	for (const auto id : value) {
		parts.push_back(QString::number(id));
	}
	return u"["_q + parts.join(u", "_q) + u"]"_q;
}

void Begin(const char *name) {
	Section = name;
	if (qEnvironmentVariableIsSet("PURPLE_TEST_TRACE")) {
		std::printf("== %s\n", name);
		std::fflush(stdout);
	}
}

[[nodiscard]] QString Path() {
	return u"settings.toml"_q;
}

[[nodiscard]] Purple::ParseResult Parse(const QString &text) {
	return Purple::ParseSettings(text, Path());
}

[[nodiscard]] bool WarnsAbout(
		const Purple::ParseResult &result,
		const QString &fragment) {
	for (const auto &warning : result.warnings) {
		if (warning.contains(fragment)) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] QStringList ListNames(const Purple::Settings &settings) {
	auto result = QStringList();
	for (const auto &list : settings.lists) {
		result.push_back(list.name);
	}
	return result;
}

// -1 for "said nothing", which is a distinct and load-bearing answer: it is
// what makes an entry take the default for whatever kind the chat turns out
// to be.
[[nodiscard]] int Mode(const std::optional<Purple::ShowMode> &value) {
	return value ? int(*value) : -1;
}

[[nodiscard]] int Mode(Purple::ShowMode value) {
	return int(value);
}

[[nodiscard]] int Mode(Purple::ShowMode value, bool) = delete;

[[nodiscard]] Purple::MemberTitle Titles() {
	return [](Purple::PeerIdValue id) {
		return (id == 111222333)
			? u"Maman"_q
			: (id == 123456789)
			? u"Ali Rezaei"_q
			: (id == 987654321)
			? u"Backend Team"_q
			: QString();
	};
}

// The file the docs describe, used as the baseline for most checks.
[[nodiscard]] QString Example() {
	return uR"(# my settings

[lists.os]
title  = "OS"
members = [
  1234567890,   # My Todo Channel
]

[lists.emergency]
title  = "Emergency"
members = [
  111222333,    # Maman
]

[lists.colleagues]
title = "Colleagues"
# who I actually work with
members = [
  123456789,    # Ali Rezaei
  987654321,    # Backend Team
]

[lists.people]
title = "Everyone else"
kinds = ["private"]

[lists.noise]
kinds = ["channels", "bots"]

[list_sets.core]
list_order = [
  { list = "os",        show_mode = "always", notify_p = true },
  { list = "emergency", show_mode = "always", notify_p = true },
]

[folder_sets.work_folders]
folders = [
  { name = "Music", notify_p = false },
]

[presets.work]
list_order = [
  "*core",
  { list = "colleagues", show_mode = "mention",  notify_p = true },
  { list = "people",     show_mode = "always",  notify_p = false },
  { list = "noise",      show_mode = "never", notify_p = false },
]
folders = [ "*work_folders" ]

[presets.strict]
list_order = [ "*core" ]
folders = []
)"_q;
}

void TestLists() {
	Begin("lists");
	const auto result = Parse(Example());
	CHECK(result.ok());
	CHECK(result.warnings.empty());

	// Definitions only, in file order. There is no priority here any more -
	// that belongs to whichever preset names them.
	CHECK_EQ(ListNames(result.settings).join(u","_q),
		u"os,emergency,colleagues,people,noise"_q);

	const auto noise = result.settings.list(u"noise"_q);
	CHECK(noise != nullptr);
	CHECK_EQ(noise->title, u"noise"_q);
	CHECK(noise->members.empty());
	CHECK_EQ(int(noise->kinds.size()), 2);
	CHECK(noise->kinds[0] == Purple::ChatKind::Channel);
	CHECK(noise->kinds[1] == Purple::ChatKind::Bot);

	// A list carrying what a preset used to override is a file written against
	// the old model; saying so beats behaving differently in silence.
	const auto stale = Parse(uR"(
[lists.a]
show   = true
notify = false
locked = true
)"_q);
	CHECK(stale.ok());
	CHECK(WarnsAbout(stale, u"'show' is no longer a setting"_q));
	CHECK(WarnsAbout(stale, u"'notify' is no longer a setting"_q));
	CHECK(WarnsAbout(stale, u"'locked' is no longer a setting"_q));
	CHECK(WarnsAbout(stale, u"only reach a list it names"_q));
}

void TestKinds() {
	Begin("kinds");

	const auto result = Parse(uR"(
[lists.a]
kinds = ["private", "bots", "bots", "wombats"]

[lists.b]
kinds = "bots"
)"_q);
	CHECK(result.ok());
	CHECK(WarnsAbout(result, u"'wombats' is not one of"_q));
	CHECK(WarnsAbout(result, u"'kinds' should be an array"_q));

	// Deduplicated, order kept, the bad one dropped rather than the whole key.
	const auto a = result.settings.list(u"a"_q);
	CHECK_EQ(int(a->kinds.size()), 2);
	CHECK(a->kinds[0] == Purple::ChatKind::Private);
	CHECK(a->kinds[1] == Purple::ChatKind::Bot);
	CHECK(result.settings.list(u"b"_q)->kinds.empty());

	CHECK(Purple::ParseChatKind(u"Channels"_q) == Purple::ChatKind::Channel);
	CHECK(!Purple::ParseChatKind(u"channel"_q).has_value());
	CHECK_EQ(Purple::ChatKindName(Purple::ChatKind::Group), u"groups"_q);
}

void TestPresets() {
	Begin("presets");
	const auto result = Parse(Example());
	CHECK(result.ok());
	CHECK_EQ(result.settings.presets.size(), size_t(2));

	// File order, not alphabetical: the popover lists presets as written.
	CHECK_EQ(result.settings.presets[0].name, u"work"_q);
	CHECK_EQ(result.settings.presets[1].name, u"strict"_q);

	// "*core" spliced in at the front, then the three written inline.
	const auto work = result.settings.preset(u"work"_q);
	CHECK(work != nullptr);
	CHECK_EQ(int(work->listOrder.size()), 5);
	CHECK_EQ(work->listOrder[0].list, u"os"_q);
	CHECK_EQ(work->listOrder[1].list, u"emergency"_q);
	CHECK_EQ(work->listOrder[2].list, u"colleagues"_q);
	CHECK_EQ(Mode(work->listOrder[2].show), Mode(Purple::ShowMode::Mention));
	CHECK_EQ(work->listOrder[3].list, u"people"_q);
	CHECK(!work->listOrder[3].notify.value_or(true));
	CHECK_EQ(work->listOrder[4].list, u"noise"_q);
	CHECK_EQ(Mode(work->listOrder[4].show), Mode(Purple::ShowMode::Never));

	// Absent flags stay absent, so a warning can tell "false" from "unsaid".
	CHECK_EQ(Mode(work->listOrder[0].show), Mode(Purple::ShowMode::Always));

	CHECK_EQ(int(work->folders.size()), 1);
	CHECK_EQ(work->folders.front().name, u"Music"_q);
	CHECK(!work->folders.front().notify.value_or(true));
	CHECK(!work->folders.front().show.has_value());

	// strict shares the same set and asks for no folder tabs at all.
	const auto strict = result.settings.preset(u"strict"_q);
	CHECK(strict != nullptr);
	CHECK_EQ(int(strict->listOrder.size()), 2);
	CHECK_EQ(strict->listOrder[0].list, u"os"_q);
	CHECK(strict->folders.empty());
	CHECK(strict->views.empty());
}

void TestListReferenceCase() {
	Begin("case-sensitive list references");
	const auto text = uR"(
[lists.Friends]
members = [1]
[lists.Team]
[lists.TEAM]
[list_sets.shared]
list_order = [{ list = 'FRIENDS' }]
[presets.work]
list_order = [{ list = 'Friends' }, { list = 'team' }, "*shared"]
[[presets.work.views]]
name = "Lunch"
list_order = [{ list = 'friends' }]
)"_q;
	const auto parsed = Purple::ParseSettingsWithTrace(text, u"fixture.toml"_q);
	CHECK(parsed.ok());
	CHECK(parsed.settings.list(u"Friends"_q));
	CHECK(!parsed.settings.list(u"friends"_q));
	const auto work = parsed.settings.preset(u"work"_q);
	CHECK(work && !work->listOrder.empty() && work->listOrder.front().list == u"Friends"_q);
	CHECK_EQ(parsed.listReferenceCaseFixes.size(), size_t(2));
	for (const auto &fix : parsed.listReferenceCaseFixes) {
		CHECK_EQ(fix.replacement, u"Friends"_q);
		CHECK(fix.warning < parsed.warnings.size() && parsed.warnings[fix.warning].contains(u"Use 'Friends'"_q));
		const auto descriptor = Purple::FindSettingDescriptor(fix.address);
		CHECK(descriptor && descriptor->id == Purple::SettingId::EntryList);
	}
	CHECK(std::any_of(parsed.warnings.begin(), parsed.warnings.end(), [](const QString &warning) {
		return warning.contains(u"names list 'team'"_q) && warning.contains(u"'Team'"_q)
			&& warning.contains(u"'TEAM'"_q);
	}));
	CHECK(Purple::ParseSettings(text, {}).listReferenceCaseFixes.empty());
}

void TestPresetPolicies() {
	Begin("preset policies");

	const auto reserved = Parse(uR"(
[presets.Normal]
list_order = [ { list = "a" } ]

[presets.keep]
list_order = [ { list = "a" } ]

[lists.a]
kinds = ["bots"]
)"_q);
	CHECK(reserved.ok());
	CHECK(WarnsAbout(reserved, u"reserved"_q));
	CHECK_EQ(reserved.settings.presets.size(), size_t(1));
	CHECK_EQ(reserved.settings.presets[0].name, u"keep"_q);

	// "default" was the implicit root of the old inheritance chain. There is no
	// chain now, so it is an ordinary name.
	const auto plain = Parse(uR"(
[presets.default]
list_order = [ { list = "a" } ]

[lists.a]
kinds = ["bots"]
)"_q);
	CHECK(plain.ok());
	CHECK_EQ(plain.settings.presets.size(), size_t(1));

	// Naming a list that is not defined claims nothing, which is worth saying
	// out loud - it looks exactly like a preset that is working.
	const auto ghost = Parse(uR"(
[presets.work]
list_order = [ { list = "ghosts" } ]
)"_q);
	CHECK(ghost.ok());
	CHECK(WarnsAbout(ghost, u"has no [lists.ghosts] table"_q));

	// An empty preset is legal and hides everything; silence about that would
	// be the single most confusing thing this parser could do.
	const auto empty = Parse(u"[presets.work]\n"_q);
	CHECK(empty.ok());
	CHECK(WarnsAbout(empty, u"hides and silences everything"_q));

	// Everything the old model spelled differently.
	const auto stale = Parse(uR"(
[presets.work]
inherit = "default"
groups_require_mention = true
hide_everywhere = true

[presets.work.overrides.a]
show = false
)"_q);
	CHECK(stale.ok());
	CHECK(WarnsAbout(stale, u"'inherit' is no longer a setting"_q));
	CHECK(WarnsAbout(stale, u"'overrides' is no longer a setting"_q));
	CHECK(WarnsAbout(stale, u"'groups_require_mention' is no longer"_q));
	CHECK(WarnsAbout(stale, u"spelled 'hide_everywhere_p' now"_q));
	CHECK(!stale.settings.preset(u"work"_q)->hideEverywhere.has_value());
}

void TestSpread() {
	Begin("spread");

	// Nested sets, a duplicate the second mention of which never decides
	// anything, and a name that is not a set at all.
	const auto result = Parse(uR"(
[lists.a]
kinds = ["bots"]
[lists.b]
kinds = ["channels"]
[lists.c]
kinds = ["groups"]

[list_sets.inner]
list_order = [ { list = "a", show_mode = "never" } ]

[list_sets.outer]
list_order = [ "*inner", { list = "b" } ]

[presets.work]
list_order = [ "*outer", { list = "a", show_mode = "always" }, "*ghosts", { list = "c" } ]
)"_q);
	CHECK(result.ok());
	CHECK(WarnsAbout(result, u"there is no list_set called 'ghosts'"_q));
	CHECK(WarnsAbout(result, u"already claimed further up"_q));

	const auto work = result.settings.preset(u"work"_q);
	CHECK_EQ(int(work->listOrder.size()), 3);
	CHECK_EQ(work->listOrder[0].list, u"a"_q);
	CHECK_EQ(work->listOrder[1].list, u"b"_q);
	CHECK_EQ(work->listOrder[2].list, u"c"_q);

	// First mention wins, so the "a" inside the set keeps its show_mode = "never"
	// and the later one is ignored rather than overriding it.
	CHECK_EQ(Mode(work->listOrder[0].show), Mode(Purple::ShowMode::Never));

	// The other way round is the idiom the spread exists for - override one
	// entry, then splice in the defaults - so it is silent.
	const auto overriding = Parse(uR"(
[lists.a]
kinds = ["bots"]
[lists.b]
kinds = ["channels"]

[list_sets.defaults]
list_order = [ { list = "a", show_mode = "always" }, { list = "b", show_mode = "always" } ]

[presets.work]
list_order = [ { list = "a", show_mode = "never" }, "*defaults" ]
)"_q);
	CHECK(overriding.ok());
	CHECK(!WarnsAbout(overriding, u"already claimed"_q));
	const auto tuned = overriding.settings.preset(u"work"_q);
	CHECK_EQ(int(tuned->listOrder.size()), 2);
	CHECK_EQ(tuned->listOrder[0].list, u"a"_q);
	CHECK_EQ(Mode(tuned->listOrder[0].show), Mode(Purple::ShowMode::Never));
	CHECK_EQ(tuned->listOrder[1].list, u"b"_q);

	// A set referring to itself is a typo, not a feature.
	const auto loop = Parse(uR"(
[lists.a]
kinds = ["bots"]

[list_sets.one]
list_order = [ "*two" ]

[list_sets.two]
list_order = [ "*one", { list = "a" } ]

[presets.work]
list_order = [ "*one" ]
)"_q);
	CHECK(loop.ok());
	CHECK(WarnsAbout(loop, u"refers back into itself"_q));
	CHECK_EQ(int(loop.settings.preset(u"work"_q)->listOrder.size()), 1);

	// A bare string that is not a reference is a mistake worth naming.
	const auto bare = Parse(uR"(
[presets.work]
list_order = [ "colleagues" ]
)"_q);
	CHECK(bare.ok());
	CHECK(WarnsAbout(bare, u"neither a table nor a \"*set\" reference"_q));
}

void TestFolderSelection() {
	Begin("folders");

	const auto result = Parse(uR"(
[folder_sets.mine]
folders = [ { name = "B", include_in_main_view = "all" } ]

[presets.work]
folders = [ "*mine", "*ALL", { name = "B", show_mode = "never" } ]

[presets.none]
list_order = []

[presets.every]
folders = [ "*ALL" ]
)"_q);
	CHECK(result.ok());
	CHECK(WarnsAbout(result, u"named more than once"_q));

	// The set first, then the marker; the third entry is B again and is
	// dropped, so B keeps the flags its first mention gave it.
	const auto work = result.settings.preset(u"work"_q);
	CHECK_EQ(int(work->folders.size()), 2);
	CHECK_EQ(work->folders[0].name, u"B"_q);
	CHECK_EQ(int(work->folders[0].include.value_or(
		Purple::FolderInclude::None)), int(Purple::FolderInclude::All));
	CHECK(Purple::IsAllFolders(work->folders[1]));

	// Saying nothing about folders is saying none, the same rule the lists
	// follow. "*ALL" is how you ask for the strip back.
	CHECK(result.settings.preset(u"none"_q)->folders.empty());
	const auto every = result.settings.preset(u"every"_q);
	CHECK_EQ(int(every->folders.size()), 1);
	CHECK(Purple::IsAllFolders(every->folders[0]));

	// The old spelling, and an attempt to redefine the built-in set.
	const auto stale = Parse(uR"(
[folder_sets.ALL]
folders = [ { name = "B" } ]

[presets.work]
folders = [ { name = "B", filtered = false } ]
)"_q);
	CHECK(stale.ok());
	CHECK(WarnsAbout(stale, u"cannot be redefined"_q));
	CHECK(WarnsAbout(stale, u"include_in_main_view = \"all\""_q));

	// The enum, and the two spellings it replaced. Both of those are retired
	// rather than quietly accepted: a folder still saying include_in_main_view_p
	// would otherwise include nothing and look exactly like one that meant to.
	const auto modes = Parse(uR"(
[presets.work]
folders = [
  { name = "Music", include_in_main_view = "pinned" },
  { name = "B",     include_in_main_view = "all" },
  { name = "Quiet", include_in_main_view = "none" },
  { name = "Plain" },
  { name = "Old",   include_in_main_view_p = true },
  { name = "Older", pinned_only_p = true },
  { name = "Typo",  include_in_main_view = "some" },
]
)"_q);
	CHECK(modes.ok());
	const auto shaped = modes.settings.preset(u"work"_q);
	const auto mode = [&](int index) {
		return int(shaped->folders[index].include.value_or(
			Purple::FolderInclude::None));
	};
	CHECK_EQ(mode(0), int(Purple::FolderInclude::Pinned));
	CHECK_EQ(mode(1), int(Purple::FolderInclude::All));
	CHECK_EQ(mode(2), int(Purple::FolderInclude::None));
	CHECK(!shaped->folders[3].include.has_value());
	CHECK(WarnsAbout(modes, u"no longer a yes-or-no"_q));
	CHECK(WarnsAbout(modes, u"write include_in_main_view = \"pinned\""_q));
	CHECK(WarnsAbout(modes, u"one of none, pinned, all"_q));

	// A misspelt value is ignored rather than guessed at, so the folder falls
	// back to contributing nothing.
	CHECK(!shaped->folders[6].include.has_value());

	CHECK_EQ(
		Purple::FolderIncludeName(Purple::FolderInclude::Pinned),
		u"pinned"_q);
	CHECK(!Purple::ParseFolderInclude(u"some"_q).has_value());
	CHECK_EQ(
		int(*Purple::ParseFolderInclude(u"  ALL "_q)),
		int(Purple::FolderInclude::All));
}

void TestShowModes() {
	Begin("show modes");

	const auto parsed = Parse(uR"(
[lists.everything]
kinds = ["private", "groups", "channels", "bots"]

[lists.loud]
kinds = ["channels"]

[presets.plain]
list_order = [ { list = "everything" } ]

[presets.spelled]
list_order = [
  { list = "loud",       show_mode = "never" },
  { list = "everything", show_mode = "message_or_reaction" },
]

[presets.stale]
list_order = [
  { list = "everything", show_p = true, groups_require_mention_p = true },
]

[presets.typo]
list_order = [ { list = "everything", show_mode = "sometimes" } ]
)"_q);
	CHECK(parsed.ok());

	// Saying nothing is the interesting case: the entry keeps no mode at all,
	// and the chat kind supplies one when the chat is finally in hand.
	const auto plain = parsed.settings.preset(u"plain"_q);
	CHECK(!plain->listOrder[0].show.has_value());

	const auto resolved = Purple::Resolve(parsed.settings, u"plain"_q);
	const auto modeOf = [&](Purple::ChatKind kind) {
		return Mode(Purple::Visible(parsed.settings, *resolved, 1, kind).show);
	};
	CHECK_EQ(modeOf(Purple::ChatKind::Channel),
		Mode(Purple::ShowMode::Always));
	CHECK_EQ(modeOf(Purple::ChatKind::Group),
		Mode(Purple::ShowMode::Mention));
	CHECK_EQ(modeOf(Purple::ChatKind::Private),
		Mode(Purple::ShowMode::Message));
	CHECK_EQ(modeOf(Purple::ChatKind::Bot),
		Mode(Purple::ShowMode::Always));

	// The same four, straight off DefaultShowMode, so the table above is not
	// only being read through one path.
	CHECK_EQ(Mode(Purple::DefaultShowMode(Purple::ChatKind::Channel)),
		Mode(Purple::ShowMode::Always));
	CHECK_EQ(Mode(Purple::DefaultShowMode(Purple::ChatKind::Group)),
		Mode(Purple::ShowMode::Mention));
	CHECK_EQ(Mode(Purple::DefaultShowMode(Purple::ChatKind::Bot)),
		Mode(Purple::ShowMode::Always));
	CHECK_EQ(Mode(Purple::DefaultShowMode(Purple::ChatKind::Private)),
		Mode(Purple::ShowMode::Message));

	// An explicit mode wins over the kind default, in both directions.
	const auto spelled = Purple::Resolve(parsed.settings, u"spelled"_q);
	CHECK_EQ(
		Mode(Purple::Visible(
			parsed.settings,
			*spelled,
			1,
			Purple::ChatKind::Channel).show),
		Mode(Purple::ShowMode::Never));
	CHECK_EQ(
		Mode(Purple::Visible(
			parsed.settings,
			*spelled,
			1,
			Purple::ChatKind::Group).show),
		Mode(Purple::ShowMode::MessageOrReaction));

	// Both retired spellings are reported rather than silently ignored, and
	// the entry falls back to the defaults.
	CHECK(WarnsAbout(parsed, u"no longer a yes-or-no"_q));
	CHECK(WarnsAbout(parsed, u"show_mode = \"mention\""_q));
	CHECK(!parsed.settings.preset(u"stale"_q)->listOrder[0].show.has_value());

	// A value nobody can spell is ignored, which leaves the default rather
	// than guessing at what was meant.
	CHECK(WarnsAbout(parsed, u"one of always, message, message_or_reaction"_q));
	CHECK(!parsed.settings.preset(u"typo"_q)->listOrder[0].show.has_value());

	// Fall-through is Never, which is the whole model in one line: a preset
	// names what gets through.
	const auto nothing = Purple::Resolve(parsed.settings, u"spelled"_q);
	CHECK_EQ(
		Mode(Purple::Visible(
			parsed.settings,
			*nothing,
			1,
			Purple::ChatKind::Bot).show),
		Mode(Purple::ShowMode::MessageOrReaction));

	// Rank is what makes "the most permissive of these two folders wins" a
	// comparison. It deliberately does not follow declaration order.
	CHECK(Purple::ShowModeRank(Purple::ShowMode::Always)
		> Purple::ShowModeRank(Purple::ShowMode::MessageOrReaction));
	CHECK(Purple::ShowModeRank(Purple::ShowMode::MessageOrReaction)
		> Purple::ShowModeRank(Purple::ShowMode::Message));
	CHECK(Purple::ShowModeRank(Purple::ShowMode::Message)
		> Purple::ShowModeRank(Purple::ShowMode::Mention));
	CHECK(Purple::ShowModeRank(Purple::ShowMode::Mention)
		> Purple::ShowModeRank(Purple::ShowMode::Never));

	// Only these two answer without the chat's unread state, which is what
	// keeps every other preset off the re-check path.
	CHECK(!Purple::ShowModeWatchesUnread(Purple::ShowMode::Always));
	CHECK(!Purple::ShowModeWatchesUnread(Purple::ShowMode::Never));
	CHECK(Purple::ShowModeWatchesUnread(Purple::ShowMode::Message));
	CHECK(Purple::ShowModeWatchesUnread(Purple::ShowMode::Mention));

	CHECK_EQ(Purple::ShowModeName(Purple::ShowMode::MessageOrReaction),
		u"message_or_reaction"_q);
	CHECK(!Purple::ParseShowMode(u"sometimes"_q).has_value());
	CHECK_EQ(Mode(*Purple::ParseShowMode(u"  MENTION "_q)),
		Mode(Purple::ShowMode::Mention));

	// A folder carries one too, for the chats it contributes - and badge_p
	// alongside it, which is a different question again.
	const auto folders = Parse(uR"(
[presets.work]
folders = [
  { name = "Music", include_in_main_view = "pinned", show_mode = "message", badge_p = false },
  { name = "B" },
]
)"_q);
	CHECK(folders.ok());
	const auto shaped = folders.settings.preset(u"work"_q);
	CHECK(shaped != nullptr);
	CHECK_EQ(int(shaped->folders.size()), 2);
	CHECK_EQ(Mode(shaped->folders[0].showMode), Mode(Purple::ShowMode::Message));
	CHECK(!shaped->folders[0].badge.value_or(true));

	// Saying nothing leaves a folder counted, which is what almost every
	// folder wants and nobody should have to write.
	CHECK(!shaped->folders[1].badge.has_value());
	CHECK(shaped->folders[1].badge.value_or(true));

	// enabled_p survives the parse as written, and the resolution is what
	// drops it - so a disabled entry keeps whatever was configured on it and
	// simply does nothing.
	const auto off = Parse(uR"(
[lists.all]
kinds = ["private"]

[presets.work]
list_order = [ { list = "all" } ]
folders = [
  { name = "XP", enabled_p = false, show_mode = "always", notify_p = false },
  { name = "Uni", enabled_p = false, include_in_main_view = "all" },
  { name = "B" },
]
)"_q);
	CHECK(off.ok());
	const auto written = off.settings.preset(u"work"_q);
	CHECK(written != nullptr);
	CHECK_EQ(int(written->folders.size()), 3);
	CHECK(!written->folders[0].enabled.value_or(true));
	CHECK_EQ(
		Mode(written->folders[0].showMode),
		Mode(Purple::ShowMode::Always));
	CHECK(!written->folders[2].enabled.has_value());

	// A disabled entry stays in the resolution, claimed and inert. It has to:
	// "*ALL" is expanded later against the account's real folders and skips
	// whatever the selection already names, so filtering the entry out here
	// would hand the folder straight back to a preset that also asked for all
	// of them.
	const auto only = Purple::Resolve(off.settings, u"work"_q);
	CHECK(only.has_value());
	CHECK_EQ(int(only->folders.size()), 3);
	CHECK(!Purple::FolderEnabled(only->folders[0]));
	CHECK(!Purple::FolderEnabled(only->folders[1]));
	CHECK(Purple::FolderEnabled(only->folders[2]));

	// What it does not do is act. All three derivations skip it, so a disabled
	// folder cannot silence, exempt or quieten anything from the grave - even
	// though XP said notify_p = false and Uni asked to be pulled in.
	CHECK(only->silencedFolders.empty());
	CHECK(only->exemptFolders.empty());
	CHECK(only->quietFolders.empty());

	// And the derivations still see the enabled ones beside it.
	auto mixed = *written;
	mixed.folders[2].notify = false;
	CHECK_EQ(
		Purple::SilencedFolderNames(mixed.folders).size(),
		size_t(1));
	CHECK_EQ(Purple::SilencedFolderNames(mixed.folders).front(), u"B"_q);
}

void TestViews() {
	Begin("views");

	const auto result = Parse(uR"(
[lists.a]
kinds = ["private"]
[lists.b]
kinds = ["bots"]

[presets.work]
list_order = [ { list = "a" } ]

[[presets.work.views]]
name   = "Focus"
pinned = [ 5, 6, 5 ]
list_order = [ { list = "a", show_mode = "always", notify_p = false } ]

[[presets.work.views]]
name = "Focus"
list_order = [ { list = "b" } ]

[[presets.work.views]]
name = "Empty"

[[presets.work.views]]
list_order = [ { list = "b" } ]
)"_q);
	CHECK(result.ok());
	CHECK(WarnsAbout(result, u"already a view called 'Focus'"_q));
	CHECK(WarnsAbout(result, u"names no list"_q));
	CHECK(WarnsAbout(result, u"a view needs 'name'"_q));

	// notify_p inside a view cannot mean anything: a chat has one mute state
	// however many tabs are showing it.
	CHECK(WarnsAbout(result, u"'notify_p' means nothing inside a view"_q));

	// But only when the view wrote it. A list_set exists to be reused, and it
	// was written for a preset's own order where notify_p is exactly what it
	// should say - warning about it every time the set is spread onto a tab
	// would make the idiom unusable while saying nothing to act on.
	const auto spread = Parse(uR"(
[lists.a]
kinds = ["private"]

[list_sets.core]
list_order = [ { list = "a", show_mode = "always", notify_p = true } ]

[presets.work]
list_order = [ "*core" ]

[[presets.work.views]]
name = "Focus"
list_order = [ "*core" ]
)"_q);
	CHECK(spread.ok());
	CHECK(!WarnsAbout(spread, u"'notify_p' means nothing inside a view"_q));
	CHECK_EQ(int(spread.settings.preset(u"work"_q)->views.size()), 1);

	const auto work = result.settings.preset(u"work"_q);
	CHECK_EQ(int(work->views.size()), 1);
	CHECK_EQ(work->views[0].name, u"Focus"_q);
	CHECK_EQ(work->views[0].pinned,
		(std::vector<Purple::PeerIdValue>{ 5, 6 }));
	CHECK_EQ(int(work->views[0].listOrder.size()), 1);

	// A view showing a chat the preset has taken out of the app entirely is not
	// a preference, it is an assertion failure waiting to happen.
	const auto gone = Parse(uR"(
[lists.a]
kinds = ["private"]

[presets.work]
hide_everywhere_p = true
list_order = [ { list = "a" } ]

[[presets.work.views]]
name = "Focus"
list_order = [ { list = "a" } ]
)"_q);
	CHECK(gone.ok());
	CHECK(WarnsAbout(gone, u"leaves nothing for an extra view to show"_q));
	CHECK(gone.settings.preset(u"work"_q)->views.empty());
}

void TestMembers() {
	Begin("members");

	const auto result = Parse(uR"(
[lists.a]
members = [ 1, 2, 2, 3, 1 ]

[lists.b]
members = [ "nope", 4 ]

[lists."*sneaky"]
members = [ 9 ]
)"_q);
	CHECK(result.ok());
	CHECK_EQ(result.settings.list(u"a"_q)->members,
		(std::vector<Purple::PeerIdValue>{ 1, 2, 3 }));
	CHECK(WarnsAbout(result, u"should be peer ids"_q));
	CHECK_EQ(result.settings.list(u"b"_q)->members,
		(std::vector<Purple::PeerIdValue>{ 4 }));

	// A list whose name starts with '*' could never be told apart from a set
	// reference by anyone reading the file.
	CHECK(WarnsAbout(result, u"reserved for set references"_q));
	CHECK(result.settings.list(u"*sneaky"_q) == nullptr);
}

void TestScheduleAndFocus() {
	Begin("schedule and focus");

	const auto result = Parse(uR"(
[presets.work]
list_order = []

[schedule]
enabled_p = true

[[schedule.rules]]
days   = ["mon", "tue"]
from   = "09:00"
to     = "17:00"
preset = "work"

[[schedule.rules]]
from   = "09:00"
to     = "17:00"
preset = "ghost"

[[schedule.rules]]
from   = "09:00"
to     = "09:00"
preset = "work"

[focus_sync]
enabled_p    = true
enter_preset = "work"
exit_preset  = "previous"

[peek]
hotkey   = "Ctrl+Alt+K"
auto_off = "90s"
)"_q);
	CHECK(result.ok());
	CHECK(result.settings.schedule.enabled);

	// Only the first rule is usable: the second names a missing preset, the
	// third is a zero-length window.
	CHECK_EQ(result.settings.schedule.rules.size(), size_t(1));
	CHECK(WarnsAbout(result, u"'ghost' does not exist"_q));
	CHECK(WarnsAbout(result, u"the same time"_q));

	const auto &rule = result.settings.schedule.rules[0];
	CHECK(rule.enabled);
	CHECK_EQ(rule.from, 9 * 60);
	CHECK_EQ(rule.till, 17 * 60);
	CHECK_EQ(int(rule.days.size()), 2);

	CHECK(result.settings.focusSync.enabled);
	CHECK_EQ(result.settings.focusSync.enterPreset, u"work"_q);
	CHECK_EQ(result.settings.peek.hotkey, u"Ctrl+Alt+K"_q);
	CHECK_EQ(result.settings.peek.autoOffSeconds, 90);

	// A DISABLED rule aimed at a preset that does not exist is kept and quiet:
	// that is the normal state of the example in the starter file, and a fresh
	// install must not complain on every start.
	const auto sleeping = Parse(uR"(
[[schedule.rules]]
enabled_p = false
days      = ["mon"]
from      = "09:00"
to        = "17:00"
preset    = "ghost"
)"_q);
	CHECK(sleeping.ok());
	CHECK(sleeping.warnings.empty());
	CHECK_EQ(sleeping.settings.schedule.rules.size(), size_t(1));
	CHECK(!sleeping.settings.schedule.rules[0].enabled);

	// Focus sync pointing at nothing turns itself off rather than half-working.
	const auto broken = Parse(uR"(
[focus_sync]
enabled_p    = true
enter_preset = "ghost"
)"_q);
	CHECK(broken.ok());
	CHECK(!broken.settings.focusSync.enabled);
	CHECK(WarnsAbout(broken, u"turning focus sync off"_q));
}

void TestScalarParsers() {
	Begin("scalar parsers");

	CHECK_EQ(Purple::ParseDuration(u"2m"_q).value_or(-1), 120);
	CHECK_EQ(Purple::ParseDuration(u"90s"_q).value_or(-1), 90);
	CHECK_EQ(Purple::ParseDuration(u"1h"_q).value_or(-1), 3600);
	CHECK_EQ(Purple::ParseDuration(u"0"_q).value_or(-1), 0);
	CHECK_EQ(Purple::ParseDuration(u"off"_q).value_or(-1), 0);
	CHECK(!Purple::ParseDuration(u"soon"_q).has_value());
	CHECK(!Purple::ParseDuration(u"-5m"_q).has_value());
	// Days, for bin_keep = "7d"; every duration key gains the suffix.
	CHECK_EQ(Purple::ParseDuration(u"7d"_q).value_or(-1), 7 * 86400);
	CHECK_EQ(Purple::ParseDuration(u"1D"_q).value_or(-1), 86400);
	CHECK_EQ(Purple::ParseDuration(u"0d"_q).value_or(-1), 0);
	CHECK(!Purple::ParseDuration(u"d"_q).has_value());
	CHECK(!Purple::ParseDuration(u"-1d"_q).has_value());
	CHECK(!Purple::ParseDuration(u"1.5d"_q).has_value());
	// Seconds that do not fit an int are refused rather than wrapped.
	CHECK(!Purple::ParseDuration(u"30000d"_q).has_value());
	CHECK(!Purple::ParseDuration(u"600000h"_q).has_value());
	CHECK_EQ(Purple::ParseDuration(u"24855d"_q).value_or(-1), 24855 * 86400);

	CHECK_EQ(Purple::ParseTimeOfDay(u"09:00"_q).value_or(-1), 540);
	CHECK_EQ(Purple::ParseTimeOfDay(u"23:59"_q).value_or(-1), 1439);
	CHECK(!Purple::ParseTimeOfDay(u"24:00"_q).has_value());
	CHECK(!Purple::ParseTimeOfDay(u"9am"_q).has_value());

	CHECK_EQ(Purple::ParseWeekday(u"mon"_q).value_or(-1), 1);
	CHECK_EQ(Purple::ParseWeekday(u"Sunday"_q).value_or(-1), 7);
	CHECK(!Purple::ParseWeekday(u"caturday"_q).has_value());
}

void TestPremiumStillParses() {
	Begin("premium");

	const auto result = Parse(uR"([premium]
# Unlock the client-side features.
enabled_p = true
)"_q);
	CHECK(result.ok());
	CHECK(result.settings.premium.enabled);

	// A file with nothing but the Premium toggle is complete, not
	// half-configured: it must not log a warning on every single start.
	CHECK(result.warnings.empty());
	CHECK(result.settings.lists.empty());
	CHECK(result.settings.presets.empty());
	CHECK(!result.settings.focusSync.enabled);

	const auto off = Parse(u"[premium]\nenabled_p = false\n"_q);
	CHECK(off.ok());
	CHECK(!off.settings.premium.enabled);

	// The old spelling is gone, and gone loudly - silently defaulting to true
	// would turn the toggle off-looking and on-behaving.
	const auto stale = Parse(u"[premium]\nenabled = false\n"_q);
	CHECK(stale.ok());
	CHECK(stale.settings.premium.enabled);
	CHECK(WarnsAbout(stale, u"spelled 'enabled_p' now"_q));

	// No file content at all is still a usable configuration.
	const auto empty = Parse(QString());
	CHECK(empty.ok());
	CHECK(empty.settings.premium.enabled);
	CHECK(empty.settings.lists.empty());
	CHECK(empty.warnings.empty());

	// A top-level list_order is where priority used to live.
	const auto order = Parse(u"list_order = [\"a\"]\n"_q);
	CHECK(order.ok());
	CHECK(WarnsAbout(order, u"each preset writes its own"_q));
}

void TestNotificationPreviews() {
	Begin("notification previews");
	using Purple::ChatKind;
	const auto allows = [](const Purple::ParseResult &result,
			Purple::PeerIdValue id,
			ChatKind kind) {
		return Purple::PreviewAlways(result.settings, id, kind);
	};

	const auto defaults = Parse(QString());
	CHECK(defaults.ok());
	CHECK(defaults.warnings.empty());
	CHECK(allows(defaults, 123, ChatKind::Bot));
	CHECK(allows(defaults, 123, ChatKind::Channel));
	CHECK(!allows(defaults, 123, ChatKind::Private));
	CHECK(!allows(defaults, 123, ChatKind::Group));
	CHECK(!allows(defaults, 0, ChatKind::Bot));
	CHECK(!allows(defaults, -1, ChatKind::Channel));

	const auto empty = Parse(u"[notifications]\npreview_always = []\n"_q);
	CHECK(empty.ok());
	CHECK(empty.warnings.empty());
	CHECK(!allows(empty, 123, ChatKind::Bot));
	CHECK(!allows(empty, 123, ChatKind::Channel));

	const auto mixed = Parse(uR"([notifications]
preview_always = ["MAGIC_BOTS", "MAGIC_CHANNELS", "private:123", "user:123", "private:000123", "bot:456", "group:789", "channel:321", "group:123", "MAGIC_BOTS"]
)"_q);
	CHECK(mixed.ok());
	CHECK(mixed.warnings.empty());
	CHECK_EQ(mixed.settings.notifications.previewAlways.size(), size_t(5));
	CHECK(allows(mixed, 123, ChatKind::Private));
	CHECK(allows(mixed, 123, ChatKind::Group));
	CHECK(allows(mixed, 456, ChatKind::Bot));
	CHECK(allows(mixed, 789, ChatKind::Group));
	CHECK(allows(mixed, 321, ChatKind::Channel));
	CHECK(allows(mixed, 999, ChatKind::Bot));
	CHECK(allows(mixed, 999, ChatKind::Channel));
	CHECK(!allows(mixed, 456, ChatKind::Private));

	const auto typed = Parse(uR"([notifications]
preview_always = ["private:123", "bot:456", "group:789", "channel:321"]
)"_q);
	CHECK(typed.ok());
	CHECK(!allows(typed, 123, ChatKind::Bot));
	CHECK(!allows(typed, 123, ChatKind::Channel));
	CHECK(allows(typed, 123, ChatKind::Private));
	CHECK(!allows(typed, 456, ChatKind::Channel));
	CHECK(allows(typed, 456, ChatKind::Bot));
	CHECK(!allows(typed, 999, ChatKind::Bot));
	CHECK(!allows(typed, 999, ChatKind::Channel));

	const auto invalid = Parse(uR"([notifications]
preview_always = ["private:0", "group:-1", "bot:+3", "channel: 4", "private:5 ", "group:1a", "channel:9223372036854775808", "unknown:1", "bot:", "MAGIC_USERS", 17, "private:7"]
)"_q);
	CHECK(invalid.ok());
	CHECK_EQ(invalid.warnings.size(), size_t(11));
	CHECK_EQ(invalid.settings.notifications.previewAlways.size(), size_t(1));
	CHECK(allows(invalid, 7, ChatKind::Private));
	CHECK(!allows(invalid, 1, ChatKind::Group));
	CHECK(!allows(invalid, 17, ChatKind::Bot));
	CHECK(!allows(invalid, 8, ChatKind::Channel));
	CHECK(WarnsAbout(invalid, u"preview_always"_q));

	const auto malformed = Parse(
		u"[notifications]\npreview_always = \"MAGIC_BOTS\"\n"_q);
	CHECK(malformed.ok());
	CHECK(WarnsAbout(malformed, u"should be an array"_q));
	CHECK(allows(malformed, 123, ChatKind::Bot));
	CHECK(allows(malformed, 123, ChatKind::Channel));
}

void TestBooleanKeysAreStrict() {
	Begin("boolean keys are strict");

	// toml++ converts on the way out of value<bool>(): `1' comes back as true
	// and `0' as false, while `"true"' is refused. That is a fine rule for a
	// library and the wrong one for this file, where every flag is spelled
	// with a _p suffix precisely so that its type is part of its name. A
	// number is a mistake, and a mistake that behaves is the kind nobody finds.
	const auto one = Parse(u"[premium]\nenabled_p = 1\n"_q);
	CHECK(one.ok());
	CHECK(WarnsAbout(one, u"should be true or false"_q));

	// And it falls back to the default rather than to what the number looked
	// like, which is what makes the warning worth reading: `enabled_p = 0'
	// leaves Premium on, so the file and the app visibly disagree.
	const auto zero = Parse(u"[premium]\nenabled_p = 0\n"_q);
	CHECK(zero.ok());
	CHECK(zero.settings.premium.enabled);
	CHECK(WarnsAbout(zero, u"should be true or false"_q));

	const auto quoted = Parse(u"[screen_time]\nenabled_p = \"true\"\n"_q);
	CHECK(quoted.ok());
	CHECK(!quoted.settings.screenTime.enabled);
	CHECK(WarnsAbout(quoted, u"should be true or false"_q));

	// The real thing still reads, and reads without a word.
	const auto real = Parse(u"[screen_time]\nenabled_p = true\n"_q);
	CHECK(real.ok());
	CHECK(real.settings.screenTime.enabled);
	CHECK(real.warnings.empty());

	// The other half of the same bug: a switch flipped over a number must
	// write, not answer "already that way". Comparing through value<bool>()
	// would call `enabled_p = 1' equal to true and leave the file alone - a
	// switch that reports success, changes nothing, and stays wrong.
	const auto text = u"[premium]\nenabled_p = 1\n"_q;
	const auto on = Purple::SetTableBool(
		text,
		Path(),
		u"premium"_q,
		u"enabled_p"_q,
		true);
	CHECK(on.ok());
	CHECK(on.changed);
	CHECK_EQ(on.text, u"[premium]\nenabled_p = true\n"_q);
	CHECK(Parse(on.text).warnings.empty());

	const auto off = Purple::SetTableBool(
		text,
		Path(),
		u"premium"_q,
		u"enabled_p"_q,
		false);
	CHECK(off.ok());
	CHECK(off.changed);
	CHECK_EQ(off.text, u"[premium]\nenabled_p = false\n"_q);

	// A boolean that is already what was asked for is still nothing to write.
	const auto again = Purple::SetTableBool(
		on.text,
		Path(),
		u"premium"_q,
		u"enabled_p"_q,
		true);
	CHECK(again.ok());
	CHECK(!again.changed);
}

void TestVersion() {
	Begin("version");

	// Absent is the ordinary case - every file written before the key existed
	// says nothing - so it must be silent. A file that starts nagging the day
	// it is read by a newer build would teach the banner to be ignored.
	const auto absent = Parse(Example());
	CHECK(absent.ok());
	CHECK_EQ(absent.settings.version, 1);
	CHECK(absent.warnings.empty());

	const auto current = Parse(u"version = 1\n"_q + Example());
	CHECK(current.ok());
	CHECK_EQ(current.settings.version, 1);
	CHECK(current.warnings.empty());

	// A file from a newer build parses as far as this one understands it, and
	// says so. Everything this build knows about is still exactly where it was.
	const auto newer = Parse(u"version = 3\n"_q + Example());
	CHECK(newer.ok());
	CHECK_EQ(newer.settings.version, 3);
	CHECK(WarnsAbout(newer, u"version 3"_q));
	CHECK_EQ(ListNames(newer.settings).join(u","_q),
		u"os,emergency,colleagues,people,noise"_q);
	CHECK_EQ(int(newer.settings.presets.size()), 2);

	const auto text = Parse(u"version = \"abc\"\n"_q + Example());
	CHECK(text.ok());
	CHECK_EQ(text.settings.version, 1);
	CHECK(WarnsAbout(text, u"should be a whole number"_q));

	const auto zero = Parse(u"version = 0\n"_q + Example());
	CHECK(zero.ok());
	CHECK_EQ(zero.settings.version, 1);
	CHECK(WarnsAbout(zero, u"should be 1 or more"_q));
}

void TestBrokenFile() {
	Begin("broken file");

	const auto result = Parse(u"[lists.a\nmembers = ["_q);
	CHECK(!result.ok());
	CHECK(!result.error.isEmpty());

	// And the splicer refuses to touch it rather than appending blindly.
	const auto spliced = Purple::AddListMember(
		u"[lists.a\nmembers = ["_q,
		Path(),
		u"a"_q,
		42,
		Titles());
	CHECK(!spliced.ok());
	CHECK(!spliced.changed);
	CHECK_EQ(spliced.text, u"[lists.a\nmembers = ["_q);
}

void TestSpliceAdd() {
	Begin("splice add");

	const auto before = Example();
	const auto result = Purple::AddListMember(
		before,
		Path(),
		u"colleagues"_q,
		555000111,
		[](Purple::PeerIdValue) { return u"New Person"_q; });
	CHECK(result.ok());
	CHECK(result.changed);
	CHECK(result.text.contains(u"555000111,   # New Person"_q)
		|| result.text.contains(u"555000111, # New Person"_q));

	// Every comment in the file survives, including the one inside the array.
	CHECK(result.text.contains(u"# my settings"_q));
	CHECK(result.text.contains(u"# who I actually work with"_q));
	CHECK(result.text.contains(u"# Ali Rezaei"_q));
	CHECK(result.text.contains(u"# My Todo Channel"_q));

	// The new id joins the end of the right list and nothing else moves.
	CHECK_EQ(Purple::ListMembers(result.text, Path(), u"colleagues"_q),
		(std::vector<Purple::PeerIdValue>{ 123456789, 987654321, 555000111 }));
	CHECK_EQ(Purple::ListMembers(result.text, Path(), u"os"_q),
		(std::vector<Purple::PeerIdValue>{ 1234567890 }));

	// The indentation of existing members is matched, not invented.
	CHECK(result.text.contains(u"\n  555000111,"_q));

	// Adding what is already there changes nothing at all.
	const auto again = Purple::AddListMember(
		result.text,
		Path(),
		u"colleagues"_q,
		555000111,
		Titles());
	CHECK(again.ok());
	CHECK(!again.changed);
	CHECK_EQ(again.text, result.text);
}

void TestSpliceRemove() {
	Begin("splice remove");

	const auto before = Example();
	const auto result = Purple::RemoveListMember(
		before,
		Path(),
		u"colleagues"_q,
		123456789,
		Titles());
	CHECK(result.ok());
	CHECK(result.changed);

	// Exactly one line goes, and it is the right one.
	CHECK_EQ(result.text.count('\n'), before.count('\n') - 1);
	CHECK(!result.text.contains(u"# Ali Rezaei"_q));
	CHECK(!result.text.contains(u"  123456789,"_q));
	CHECK(result.text.contains(u"987654321,    # Backend Team"_q));

	// The similar-looking id in another list is untouched.
	CHECK(result.text.contains(u"1234567890,   # My Todo Channel"_q));
	CHECK(result.text.contains(u"# who I actually work with"_q));
	CHECK_EQ(Purple::ListMembers(result.text, Path(), u"colleagues"_q),
		(std::vector<Purple::PeerIdValue>{ 987654321 }));

	// Removing what is not there is a no-op, not an error.
	const auto absent = Purple::RemoveListMember(
		before,
		Path(),
		u"colleagues"_q,
		42,
		Titles());
	CHECK(absent.ok());
	CHECK(!absent.changed);
	CHECK_EQ(absent.text, before);

	// Emptying a list leaves a well-formed empty array.
	auto emptied = Purple::RemoveListMember(
		before,
		Path(),
		u"emergency"_q,
		111222333,
		Titles());
	CHECK(emptied.ok());
	CHECK(Purple::ListMembers(emptied.text, Path(), u"emergency"_q).empty());
	CHECK(Parse(emptied.text).ok());
}

void TestSpliceCanonicalises() {
	Begin("splice canonicalises");

	const auto squashed = uR"(# head comment
[lists.a]
members = [ 1, 2, 3 ]   # inline note
[lists.b]
members = []
)"_q;
	const auto result = Purple::AddListMember(
		squashed,
		Path(),
		u"a"_q,
		4,
		[](Purple::PeerIdValue id) {
			return u"Name %1"_q.arg(id);
		});
	CHECK(result.ok());
	CHECK(result.changed);

	// Ids are preserved in order and the array becomes one-per-line.
	CHECK_EQ(Purple::ListMembers(result.text, Path(), u"a"_q),
		(std::vector<Purple::PeerIdValue>{ 1, 2, 3, 4 }));
	CHECK(result.text.contains(u"\n  1, # Name 1"_q));
	CHECK(result.text.contains(u"\n  4, # Name 4"_q));

	// The blast radius stops at the array: text before and after is untouched,
	// including the trailing comment that followed the closing bracket.
	CHECK(result.text.startsWith(u"# head comment\n[lists.a]\n"_q));
	CHECK(result.text.contains(u"]   # inline note"_q));
	CHECK(result.text.contains(u"[lists.b]"_q));
	CHECK(Parse(result.text).ok());

	// An empty array is canonicalised the same way.
	const auto filled = Purple::AddListMember(
		result.text,
		Path(),
		u"b"_q,
		9,
		Titles());
	CHECK(filled.ok());
	CHECK_EQ(Purple::ListMembers(filled.text, Path(), u"b"_q),
		(std::vector<Purple::PeerIdValue>{ 9 }));
}

void TestSpliceMissingArray() {
	Begin("splice missing array");

	const auto text = uR"([lists.a]
title = "A"

[lists.b]
title = "B"
)"_q;
	const auto result = Purple::AddListMember(
		text,
		Path(),
		u"a"_q,
		77,
		Titles());
	CHECK(result.ok());
	CHECK(result.changed);
	CHECK(Parse(result.text).ok());
	CHECK_EQ(Purple::ListMembers(result.text, Path(), u"a"_q),
		(std::vector<Purple::PeerIdValue>{ 77 }));
	CHECK(result.text.contains(u"title = \"A\""_q));
	CHECK(result.text.contains(u"[lists.b]"_q));

	// The array it puts back joins the column the block settled on too. The
	// app's own blocks never reach this case, because `members' is the longest
	// key it writes; a file padded wider by hand does.
	const auto lined = Purple::AddListMember(
		u"[lists.a]\ntitle      = \"A\"\n"_q,
		Path(),
		u"a"_q,
		77,
		Titles());
	CHECK(lined.ok());
	CHECK(lined.text.contains(u"members    = ["_q));
	CHECK(lined.text.contains(u"title      = \"A\""_q));
	CHECK_EQ(Purple::ListMembers(lined.text, Path(), u"a"_q),
		(std::vector<Purple::PeerIdValue>{ 77 }));

	// A list that is not in the file is refused, not created.
	const auto missing = Purple::AddListMember(
		text,
		Path(),
		u"ghosts"_q,
		1,
		Titles());
	CHECK(!missing.ok());
	CHECK_EQ(missing.text, text);
	CHECK(missing.error.contains(u"[lists.ghosts]"_q));
}

void TestSpliceStability() {
	Begin("splice stability");

	// 100 add/remove cycles, as the spec's acceptance test asks for. The file
	// has to come back byte-identical and every comment has to still be there.
	auto text = Example();
	const auto original = text;
	for (auto i = 0; i != 100; ++i) {
		const auto id = Purple::PeerIdValue(500000 + i);
		auto added = Purple::AddListMember(
			text,
			Path(),
			u"colleagues"_q,
			id,
			Titles());
		if (!added.ok()) {
			CHECK(added.ok());
			return;
		}
		auto removed = Purple::RemoveListMember(
			added.text,
			Path(),
			u"colleagues"_q,
			id,
			Titles());
		if (!removed.ok()) {
			CHECK(removed.ok());
			return;
		}
		text = removed.text;
	}
	CHECK_EQ(text, original);

	// And a long run of adds keeps the file parseable and ordered throughout.
	auto grown = Example();
	auto expected = std::vector<Purple::PeerIdValue>{ 123456789, 987654321 };
	for (auto i = 0; i != 50; ++i) {
		const auto id = Purple::PeerIdValue(600000 + i);
		auto added = Purple::AddListMember(
			grown,
			Path(),
			u"colleagues"_q,
			id,
			Titles());
		if (!added.ok()) {
			CHECK(added.ok());
			return;
		}
		grown = added.text;
		expected.push_back(id);
	}
	CHECK_EQ(Purple::ListMembers(grown, Path(), u"colleagues"_q), expected);
	CHECK(grown.contains(u"# who I actually work with"_q));
	CHECK(Parse(grown).ok());
}

void TestSpliceOddFormatting() {
	Begin("splice odd formatting");

	// Comments and blank lines between members must survive a removal of a
	// neighbour, which is the whole reason removal is line-based.
	const auto text = uR"([lists.a]
members = [
  1,  # first

  # a note about the next one
  2,
  3,
]
)"_q;
	const auto result = Purple::RemoveListMember(
		text,
		Path(),
		u"a"_q,
		2,
		Titles());
	CHECK(result.ok());
	CHECK(result.text.contains(u"# a note about the next one"_q));
	CHECK(result.text.contains(u"1,  # first"_q));
	CHECK_EQ(Purple::ListMembers(result.text, Path(), u"a"_q),
		(std::vector<Purple::PeerIdValue>{ 1, 3 }));

	// Tabs are indentation too.
	const auto tabbed = u"[lists.a]\nmembers = [\n\t1,\n]\n"_q;
	const auto added = Purple::AddListMember(
		tabbed,
		Path(),
		u"a"_q,
		2,
		Titles());
	CHECK(added.ok());
	CHECK(added.text.contains(u"\n\t2,"_q));
}

void TestSpliceCrlf() {
	Begin("splice CRLF");

	const auto text = u"[lists.a]\r\nmembers = [\r\n  1,\r\n]\r\n"_q;
	const auto added = Purple::AddListMember(
		text,
		Path(),
		u"a"_q,
		2,
		Titles());
	CHECK(added.ok());
	CHECK(Parse(added.text).ok());
	CHECK_EQ(Purple::ListMembers(added.text, Path(), u"a"_q),
		(std::vector<Purple::PeerIdValue>{ 1, 2 }));

	// No stray lone-LF line is introduced into a CRLF file.
	CHECK(!added.text.contains(u"\n"_q)
		|| added.text.count(u"\r\n"_q) == added.text.count('\n'));
}

void TestNameSanitising() {
	Begin("name sanitising");

	// A display name is user-controlled text landing in a TOML file; a newline
	// in it would otherwise write a second line into the array.
	const auto result = Purple::AddListMember(
		u"[lists.a]\nmembers = [\n]\n"_q,
		Path(),
		u"a"_q,
		5,
		[](Purple::PeerIdValue) {
			return u"evil\n999999, # injected"_q;
		});
	CHECK(result.ok());
	CHECK_EQ(Purple::ListMembers(result.text, Path(), u"a"_q),
		(std::vector<Purple::PeerIdValue>{ 5 }));
	CHECK(Parse(result.text).ok());
}

// A preset with two views, the first of them already pinning somebody. The
// pinned array is written the way the splice writes one, so a round trip can be
// checked byte for byte rather than "near enough".
[[nodiscard]] QString Viewed() {
	return uR"(# my settings

[lists.a]
kinds = ["private"]

[presets.work]
list_order = [ { list = "a" } ]

# the tab I actually watch
[[presets.work.views]]
name = "Focus"
pinned = [
  123456789, # Ali Rezaei
]
list_order = [ { list = "a" } ]

[[presets.work.views]]
name = "Rest"
list_order = [ { list = "a" } ]
)"_q;
}

void TestSpliceAddList() {
	Begin("splice add list");

	const auto before = uR"(# Mine.
[lists.os]
title = "OS"
members = [
  1, # One
]

[lists.people]
members = [
]

[presets.work]
list_order = [ { list = "os" } ]
)"_q;

	const auto added = Purple::AddList(
		before,
		Path(),
		u"reading"_q,
		u"Reading"_q);
	CHECK(added.ok());
	CHECK(added.changed);

	// Lands after the last list, not at the end of the file, so [presets.work]
	// is still below every [lists.*].
	CHECK(added.text.indexOf(u"[lists.reading]"_q)
		> added.text.indexOf(u"[lists.people]"_q));
	CHECK(added.text.indexOf(u"[lists.reading]"_q)
		< added.text.indexOf(u"[presets.work]"_q));

	// It parses, it is empty, and the comment above the first list survived.
	const auto parsed = Parse(added.text);
	CHECK(parsed.ok());
	const auto list = parsed.settings.list(u"reading"_q);
	CHECK(list != nullptr);
	CHECK(list->members.empty());
	CHECK_EQ(list->title, u"Reading"_q);
	CHECK(added.text.startsWith(u"# Mine."_q));

	// And the members array it wrote is the canonical shape, so the very next
	// tick from the chat menu splices one line in rather than rewriting it.
	const auto ticked = Purple::AddListMember(
		added.text,
		Path(),
		u"reading"_q,
		42,
		[](Purple::PeerIdValue) { return u"Someone"_q; });
	CHECK(ticked.ok());
	CHECK_EQ(
		Purple::ListMembers(ticked.text, Path(), u"reading"_q),
		(std::vector<Purple::PeerIdValue>{ 42 }));

	// A title that only repeats the name is not written - it would be noise in
	// a file somebody reads.
	const auto plain = Purple::AddList(before, Path(), u"inbox"_q, u"inbox"_q);
	CHECK(plain.ok());
	CHECK(!plain.text.contains(u"title = \"inbox\""_q));

	// Names the parser would refuse are refused here, before anything is
	// written, and so are duplicates.
	for (const auto &bad : { u""_q, u"   "_q, u"*core"_q, u"os"_q }) {
		const auto refused = Purple::AddList(before, Path(), bad, QString());
		CHECK(!refused.ok());
		CHECK_EQ(refused.text, before);
	}

	// A name TOML cannot hold bare is quoted rather than rejected.
	const auto odd = Purple::AddList(
		before,
		Path(),
		u"day one"_q,
		u"Day one"_q);
	CHECK(odd.ok());
	CHECK(odd.text.contains(u"[lists.\"day one\"]"_q));
	CHECK(Parse(odd.text).settings.list(u"day one"_q) != nullptr);

	// A file with no lists at all gets one at the end.
	const auto bare = Purple::AddList(
		u"[presets.work]\nlist_order = []\n"_q,
		Path(),
		u"first"_q,
		QString());
	CHECK(bare.ok());
	CHECK(Parse(bare.text).settings.list(u"first"_q) != nullptr);

	// A file that does not parse is never written to.
	const auto broken = Purple::AddList(
		u"[lists.a\n"_q,
		Path(),
		u"b"_q,
		QString());
	CHECK(!broken.ok());
}

void TestSplicePresetPinned() {
	Begin("splice preset pinned");

	const auto before = uR"([lists.a]
kinds = ["private"]

[presets.work]
list_order = [ { list = "a" } ]

[[presets.work.views]]
name = "Focus"
)"_q;
	CHECK(Purple::PresetPinned(before, Path(), u"work"_q).empty());

	// The array is written straight under the header, since a preset has no
	// `name' key to sit below.
	const auto added = Purple::SetPresetPinned(
		before,
		Path(),
		u"work"_q,
		{ 7, 8 },
		[](Purple::PeerIdValue id) {
			return (id == 7) ? u"Seven"_q : u"Eight"_q;
		});
	CHECK(added.ok());
	CHECK(added.changed);
	CHECK_EQ(
		Purple::PresetPinned(added.text, Path(), u"work"_q),
		(std::vector<Purple::PeerIdValue>{ 7, 8 }));
	CHECK(added.text.contains(u"# Seven"_q));

	// The view's own pins are a different array and are left alone, which is
	// the whole reason the two functions locate different tables.
	CHECK(Purple::ViewPinned(added.text, Path(), u"work"_q, u"Focus"_q).empty());

	// Past five, which is the point: the ceiling was the server's limit on the
	// account order the main view used to mirror, and this order is ours.
	const auto many = Purple::SetPresetPinned(
		added.text,
		Path(),
		u"work"_q,
		{ 1, 2, 3, 4, 5, 6, 7 },
		[](Purple::PeerIdValue id) { return QString::number(id); });
	CHECK(many.ok());
	CHECK_EQ(
		int(Purple::PresetPinned(many.text, Path(), u"work"_q).size()),
		7);

	// Writing the same order back is not a write at all, so the file's mtime
	// does not move and the watcher does not wake.
	const auto same = Purple::SetPresetPinned(
		many.text,
		Path(),
		u"work"_q,
		{ 1, 2, 3, 4, 5, 6, 7 },
		[](Purple::PeerIdValue id) { return QString::number(id); });
	CHECK(same.ok());
	CHECK(!same.changed);

	// Clearing it puts the preset back to mirroring the account.
	const auto cleared = Purple::SetPresetPinned(
		many.text,
		Path(),
		u"work"_q,
		{},
		[](Purple::PeerIdValue id) { return QString::number(id); });
	CHECK(cleared.ok());
	CHECK(Purple::PresetPinned(cleared.text, Path(), u"work"_q).empty());

	// A preset that is not there is refused rather than created.
	const auto missing = Purple::SetPresetPinned(
		before,
		Path(),
		u"nope"_q,
		{ 1 },
		[](Purple::PeerIdValue id) { return QString::number(id); });
	CHECK(!missing.ok());
	CHECK_EQ(missing.text, before);

	// And the parser reads back what the splice wrote.
	const auto parsed = Parse(added.text);
	CHECK(parsed.ok());
	CHECK_EQ(
		parsed.settings.preset(u"work"_q)->pinned,
		(std::vector<Purple::PeerIdValue>{ 7, 8 }));

	// Saying nothing leaves it empty, which is what keeps the main view
	// mirroring for every preset that never asked.
	const auto quiet = Parse(u"[presets.b]\nlist_order = []\n"_q);
	CHECK(quiet.ok());
	CHECK(quiet.settings.preset(u"b"_q)->pinned.empty());
}

void TestSpliceViewPinned() {
	Begin("splice view pins");

	using Ids = std::vector<Purple::PeerIdValue>;
	const auto before = Viewed();
	CHECK_EQ(Purple::ViewPinned(before, Path(), u"work"_q, u"Focus"_q),
		(Ids{ 123456789 }));
	CHECK(Purple::ViewPinned(before, Path(), u"work"_q, u"Rest"_q).empty());

	// Reordering rewrites the array and nothing else in the file.
	const auto moved = Purple::SetViewPinned(
		before,
		Path(),
		u"work"_q,
		u"Focus"_q,
		Ids{ 987654321, 123456789 },
		Titles());
	CHECK(moved.ok());
	CHECK(moved.changed);
	CHECK_EQ(Purple::ViewPinned(moved.text, Path(), u"work"_q, u"Focus"_q),
		(Ids{ 987654321, 123456789 }));
	CHECK(moved.text.contains(u"# my settings"_q));
	CHECK(moved.text.contains(u"# the tab I actually watch"_q));
	CHECK(moved.text.contains(u"\n  987654321, # Backend Team\n"_q));

	// The other view is not the one that moved, and stays without a key.
	CHECK(Purple::ViewPinned(moved.text, Path(), u"work"_q, u"Rest"_q).empty());
	CHECK_EQ(moved.text.count(u"pinned = ["_q), 1);

	// And back again, byte for byte. This is the property that matters: the
	// file is the user's, and the app has to be able to touch one array in it
	// without leaving a trace anywhere else.
	const auto back = Purple::SetViewPinned(
		moved.text,
		Path(),
		u"work"_q,
		u"Focus"_q,
		Ids{ 123456789 },
		Titles());
	CHECK(back.ok());
	CHECK(back.changed);
	CHECK_EQ(back.text, before);

	// Writing what is already there writes nothing.
	const auto same = Purple::SetViewPinned(
		before,
		Path(),
		u"work"_q,
		u"Focus"_q,
		Ids{ 123456789 },
		Titles());
	CHECK(same.ok());
	CHECK(!same.changed);
	CHECK_EQ(same.text, before);

	// A view with no array yet gets one, under its own name rather than at the
	// top of the block, and matched case-insensitively the way the parser
	// decides two views are the same one.
	const auto added = Purple::SetViewPinned(
		before,
		Path(),
		u"work"_q,
		u"rest"_q,
		Ids{ 111222333 },
		Titles());
	CHECK(added.ok());
	CHECK(added.changed);
	CHECK_EQ(Purple::ViewPinned(added.text, Path(), u"work"_q, u"Rest"_q),
		(Ids{ 111222333 }));
	CHECK(added.text.contains(
		u"name = \"Rest\"\npinned = [\n  111222333, # Maman\n]\n"_q));

	// Emptying leaves the array rather than the key, which is the shape the
	// next pin will write into.
	const auto emptied = Purple::SetViewPinned(
		before,
		Path(),
		u"work"_q,
		u"Focus"_q,
		Ids(),
		Titles());
	CHECK(emptied.ok());
	CHECK(emptied.changed);
	CHECK(Purple::ViewPinned(emptied.text, Path(), u"work"_q, u"Focus"_q)
		.empty());
	CHECK(emptied.text.contains(u"pinned = [\n]\n"_q));

	// Nothing is written for a preset or a view that is not there.
	for (const auto &[preset, view] : { std::pair{ u"work"_q, u"Gone"_q },
			std::pair{ u"missing"_q, u"Focus"_q } }) {
		const auto refused = Purple::SetViewPinned(
			before,
			Path(),
			preset,
			view,
			Ids{ 123456789 },
			Titles());
		CHECK(!refused.ok());
		CHECK(!refused.changed);
		CHECK_EQ(refused.text, before);
	}

	// An inline view is refused rather than mangled: there is no line to edit.
	const auto inlined = uR"([presets.work]
list_order = [ { list = "a" } ]
views = [ { name = "Focus", list_order = [ { list = "a" } ] } ]
)"_q;
	const auto squashed = Purple::SetViewPinned(
		inlined,
		Path(),
		u"work"_q,
		u"Focus"_q,
		Ids{ 123456789 },
		Titles());
	CHECK(!squashed.ok());
	CHECK_EQ(squashed.text, inlined);

	// A file that does not parse is never written to, same as every other
	// splice: the user may be halfway through an edit of their own.
	const auto broken = Purple::SetViewPinned(
		u"[presets.work"_q,
		Path(),
		u"work"_q,
		u"Focus"_q,
		Ids{ 123456789 },
		Titles());
	CHECK(!broken.ok());
	CHECK(!broken.changed);
}

void TestSetTableBool() {
	Begin("set table bool");

	// The Premium toggle writes into a file the user owns, so it may change
	// nothing but the one token it is responsible for.
	const auto text = uR"(# my settings
[premium]
# keep the ads away
enabled   =    true   # this comment matters

[other]
untouched = 1
)"_q;
	const auto off = Purple::SetTableBool(
		text,
		Path(),
		u"premium"_q,
		u"enabled"_q,
		false);
	CHECK(off.ok());
	CHECK(off.changed);
	CHECK(off.text.contains(u"enabled   =    false   # this comment matters"_q));
	CHECK(off.text.contains(u"# keep the ads away"_q));
	CHECK(off.text.contains(u"# my settings"_q));
	CHECK(off.text.contains(u"untouched = 1"_q));
	CHECK_EQ(off.text.count('\n'), text.count('\n'));

	// Setting what is already set writes nothing at all.
	const auto same = Purple::SetTableBool(
		text,
		Path(),
		u"premium"_q,
		u"enabled"_q,
		true);
	CHECK(same.ok());
	CHECK(!same.changed);
	CHECK_EQ(same.text, text);

	// A missing key joins the existing table rather than starting a new one.
	const auto added = Purple::SetTableBool(
		u"[premium]\n# a note\n\n[other]\nx = 1\n"_q,
		Path(),
		u"premium"_q,
		u"enabled"_q,
		true);
	CHECK(added.ok());
	CHECK(added.text.contains(u"enabled = true"_q));
	CHECK(added.text.contains(u"# a note"_q));
	CHECK_EQ(Parse(added.text).settings.premium.enabled, true);
	CHECK(Parse(added.text).ok());

	// Lined up with the keys already in the table, as the string op is.
	const auto lined = Purple::SetTableBool(
		u"[presets.home]\nlist_order = []\n\n[schedule]\n"
			"outside     = \"home\"\n"_q,
		Path(),
		u"schedule"_q,
		u"enabled_p"_q,
		false);
	CHECK(lined.ok());
	CHECK(lined.text.contains(u"[schedule]\nenabled_p   = false\n"
		"outside     = \"home\"\n"_q));
	CHECK(Parse(lined.text).ok());
	CHECK(!Parse(lined.text).settings.schedule.enabled);

	// A missing table is appended, and an empty file gains no leading blank.
	const auto fresh = Purple::SetTableBool(
		QString(),
		Path(),
		u"premium"_q,
		u"enabled"_q,
		false);
	CHECK(fresh.ok());
	CHECK_EQ(fresh.text, u"[premium]\nenabled = false\n"_q);

	const auto appended = Purple::SetTableBool(
		u"[other]\nx = 1\n"_q,
		Path(),
		u"premium"_q,
		u"enabled"_q,
		false);
	CHECK(appended.ok());
	CHECK(appended.text.startsWith(u"[other]\nx = 1\n"_q));
	CHECK(appended.text.contains(u"[premium]\nenabled = false"_q));
	CHECK(Parse(appended.text).ok());

	// A file mid-edit is left exactly as it is.
	const auto broken = Purple::SetTableBool(
		u"[premium\nenabled = true"_q,
		Path(),
		u"premium"_q,
		u"enabled"_q,
		false);
	CHECK(!broken.ok());
	CHECK(!broken.changed);
	CHECK_EQ(broken.text, u"[premium\nenabled = true"_q);
}

void TestSetTableString() {
	Begin("set table string");

	// The same contract as the boolean: one token changes and the rest of the
	// user's file - spacing, comments, other tables - is left exactly as it is.
	const auto text = uR"(# my settings
[schedule]
# what runs when no window does
outside   =    "normal"   # this comment matters

[other]
untouched = 1
)"_q;
	const auto home = Purple::SetTableString(
		text,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"home"_q);
	CHECK(home.ok());
	CHECK(home.changed);
	CHECK(home.text.contains(
		u"outside   =    \"home\"   # this comment matters"_q));
	CHECK(home.text.contains(u"# what runs when no window does"_q));
	CHECK(home.text.contains(u"# my settings"_q));
	CHECK(home.text.contains(u"untouched = 1"_q));
	CHECK_EQ(home.text.count('\n'), text.count('\n'));

	// Setting what is already set writes nothing at all.
	const auto same = Purple::SetTableString(
		text,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"normal"_q);
	CHECK(same.ok());
	CHECK(!same.changed);
	CHECK_EQ(same.text, text);

	// A missing key joins the existing table rather than starting a new one.
	const auto added = Purple::SetTableString(
		u"[schedule]\n# a note\n\n[other]\nx = 1\n"_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"normal"_q);
	CHECK(added.ok());
	CHECK(added.text.contains(u"outside = \"normal\""_q));
	CHECK(added.text.contains(u"# a note"_q));
	CHECK(Parse(added.text).ok());
	CHECK_EQ(Parse(added.text).settings.schedule.outside, u"normal"_q);

	// And it takes the column the table settled on, the way a key written with
	// the table would: an `outside = "home"' under a wider `enabled_p   =' is a
	// line that reads as belonging somewhere else.
	const auto lined = Purple::SetTableString(
		u"[presets.home]\nlist_order = []\n\n[schedule]\n"
			"enabled_p   = true\nrules       = []\n"_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"home"_q);
	CHECK(lined.ok());
	CHECK(lined.text.contains(u"[schedule]\noutside     = \"home\"\n"
		"enabled_p   = true\n"_q));
	CHECK(Parse(lined.text).ok());
	CHECK_EQ(Parse(lined.text).settings.schedule.outside, u"home"_q);

	// A missing table is appended, and an empty file gains no leading blank.
	const auto fresh = Purple::SetTableString(
		QString(),
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"normal"_q);
	CHECK(fresh.ok());
	CHECK_EQ(fresh.text, u"[schedule]\noutside = \"normal\"\n"_q);

	const auto appended = Purple::SetTableString(
		u"[other]\nx = 1\n"_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"normal"_q);
	CHECK(appended.ok());
	CHECK(appended.text.startsWith(u"[other]\nx = 1\n"_q));
	CHECK(appended.text.contains(u"[schedule]\noutside = \"normal\""_q));
	CHECK(Parse(appended.text).ok());

	// A file mid-edit is left exactly as it is.
	const auto broken = Purple::SetTableString(
		u"[schedule\noutside = \"normal\""_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"home"_q);
	CHECK(!broken.ok());
	CHECK(!broken.changed);
	CHECK_EQ(broken.text, u"[schedule\noutside = \"normal\""_q);

	// A quote in the value is escaped rather than closing the string early,
	// and so is the backslash that escapes it. (`table' is one top-level key,
	// the same as the boolean's, so this uses a real string setting rather
	// than a dotted path the op does not take.)
	const auto quotes = Purple::SetTableString(
		u"[peek]\nhotkey = \"Ctrl+Alt+K\"\n"_q,
		Path(),
		u"peek"_q,
		u"hotkey"_q,
		uR"(say "hi" \ ok)"_q);
	CHECK(quotes.ok());
	CHECK(quotes.text.contains(uR"(hotkey = "say \"hi\" \\ ok")"_q));
	const auto backQuotes = Parse(quotes.text);
	CHECK(backQuotes.ok());
	CHECK_EQ(backQuotes.settings.peek.hotkey, uR"(say "hi" \ ok)"_q);

	// The value it reads back is the value it wrote, so a second call with the
	// same text is a no-op rather than a rewrite.
	const auto again = Purple::SetTableString(
		quotes.text,
		Path(),
		u"peek"_q,
		u"hotkey"_q,
		uR"(say "hi" \ ok)"_q);
	CHECK(again.ok());
	CHECK(!again.changed);

	// A '#' inside the value is part of the value, not the start of a comment:
	// the replaced span is the one toml++ read, so nothing here scans for it.
	const auto hash = Purple::SetTableString(
		u"[schedule]\noutside = \"a # b\"  # real comment\n"_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"c # d"_q);
	CHECK(hash.ok());
	CHECK(hash.text.contains(u"outside = \"c # d\"  # real comment"_q));

	// A [schedule] with no header of its own gains one, exactly as the boolean
	// does - this is the file the schedule screen actually meets.
	const auto implicit = Purple::SetTableString(
		u"# rules only\n\n[presets.home]\nlist_order = []\n\n"
		"[[schedule.rules]]\ndays   = [\"mon\"]\nfrom   = \"09:00\"\n"
		"to     = \"17:00\"\npreset = \"home\"\n"_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"home"_q);
	CHECK(implicit.ok());
	CHECK(implicit.text.contains(u"[schedule]\noutside = \"home\"\n\n"
		"[[schedule.rules]]"_q));
	const auto backImplicit = Parse(implicit.text);
	CHECK(backImplicit.ok());
	CHECK_EQ(backImplicit.settings.schedule.outside, u"home"_q);
	CHECK_EQ(backImplicit.settings.schedule.rules.size(), size_t(1));

	// A table written as dotted keys has no header to insert under, and one
	// inserted above would swallow it. So it says what to do instead.
	const auto dotted = Purple::SetTableString(
		u"schedule.rules = []\n"_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"home"_q);
	CHECK(!dotted.ok());
	CHECK(dotted.error.contains(u"dotted keys"_q));

	// An inline table is refused by name rather than by a parse failure the
	// user cannot act on.
	const auto inlined = Purple::SetTableString(
		u"schedule = { enabled_p = true }\n"_q,
		Path(),
		u"schedule"_q,
		u"outside"_q,
		u"home"_q);
	CHECK(!inlined.ok());
	CHECK(inlined.error.contains(u"inline"_q));
}

// A schedule with everything the splicer has to survive: comments above a
// block and beside a value, a `days' array over four lines, and a rule the
// parser throws away sitting in the middle of the ones it keeps.
[[nodiscard]] QString ScheduleExample() {
	return uR"(# my settings

[presets.work]
list_order = []

[presets.play]
list_order = []

[schedule]
# when work happens
enabled_p = true

# the weekday window
[[schedule.rules]]
days   = [
  "mon",
  "tue",
]
from   = "09:00"
to     = "17:00"
preset = "work"   # the important one

[[schedule.rules]]
from   = "10:00"
preset = "play"

[[schedule.rules]]
enabled_p = false
days      = ["sat"]
from      = "20:00"
to        = "23:00"
preset    = "play"

[peek]
hotkey = "Ctrl+Alt+K"
)"_q;
}

[[nodiscard]] Purple::ScheduleRule Rule(
		bool enabled,
		std::vector<int> days,
		int from,
		int till,
		const QString &preset) {
	auto result = Purple::ScheduleRule();
	result.enabled = enabled;
	result.days = std::move(days);
	result.from = from;
	result.till = till;
	result.preset = preset;
	return result;
}

void TestScheduleRuleIdentity() {
	Begin("schedule rule identity");

	const auto text = ScheduleExample();
	const auto parsed = Parse(text);
	CHECK(parsed.ok());
	const auto &rules = parsed.settings.schedule.rules;

	// The middle rule has no 'to', so the parser drops it - and the rule after
	// it keeps the index it has in the file rather than moving up one. That is
	// the whole reason the index is recorded: an edit made from a screen has to
	// land on the rule the user was looking at.
	CHECK_EQ(rules.size(), size_t(2));
	CHECK_EQ(rules[0].sourceIndex, 0);
	CHECK_EQ(rules[1].sourceIndex, 2);
	CHECK_EQ(rules[1].from, 20 * 60);

	const auto lines = text.split('\n');
	CHECK_EQ(lines[rules[0].sourceLine - 1].trimmed(), u"[[schedule.rules]]"_q);
	CHECK_EQ(lines[rules[1].sourceLine - 1].trimmed(), u"[[schedule.rules]]"_q);
	CHECK(rules[1].sourceLine > rules[0].sourceLine);

	// A rule that came from nowhere says so.
	CHECK_EQ(Purple::ScheduleRule().sourceIndex, -1);
	CHECK_EQ(Purple::ScheduleRule().sourceLine, 0);
}

void TestSpliceScheduleSet() {
	Begin("splice schedule set");

	const auto text = ScheduleExample();
	const auto edited = Purple::SetScheduleRule(
		text,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(true, { 1, 5 }, 8 * 60 + 30, 16 * 60, u"play"_q));
	CHECK(edited.ok());
	CHECK(edited.changed);

	// Every value is rewritten where it stands, so the spacing and the comment
	// beside one survive; the multi-line array comes back as the one line it
	// now needs.
	CHECK(edited.text.contains(u"days   = [\"mon\", \"fri\"]"_q));
	CHECK(edited.text.contains(u"from   = \"08:30\""_q));
	CHECK(edited.text.contains(u"to     = \"16:00\""_q));
	CHECK(edited.text.contains(u"preset = \"play\"   # the important one"_q));
	CHECK(edited.text.contains(u"# my settings"_q));
	CHECK(edited.text.contains(u"# when work happens"_q));
	CHECK(edited.text.contains(u"# the weekday window"_q));
	CHECK(edited.text.contains(u"[peek]"_q));

	// 'enabled_p' was not in that block at all, so it joins the end of it.
	CHECK(edited.text.contains(u"preset = \"play\"   # the important one\n"
		"enabled_p = true"_q));

	const auto back = Parse(edited.text);
	CHECK(back.ok());
	CHECK_EQ(back.settings.schedule.rules.size(), size_t(2));
	CHECK_EQ(back.settings.schedule.rules[0].from, 8 * 60 + 30);
	CHECK_EQ(back.settings.schedule.rules[0].till, 16 * 60);
	CHECK_EQ(back.settings.schedule.rules[0].preset, u"play"_q);
	CHECK_EQ(int(back.settings.schedule.rules[0].days.size()), 2);
	CHECK_EQ(back.settings.schedule.rules[0].days[1], 5);
	CHECK_EQ(back.settings.schedule.rules[1].from, 20 * 60);
	CHECK_EQ(back.settings.schedule.rules[1].sourceIndex, 2);

	// Writing what is already there writes nothing.
	const auto same = Purple::SetScheduleRule(
		text,
		Path(),
		QString(),
		2,
		{ 20 * 60, 23 * 60, u"play"_q },
		Rule(false, { 6 }, 20 * 60, 23 * 60, u"play"_q));
	CHECK(same.ok());
	CHECK(!same.changed);
	CHECK_EQ(same.text, text);

	// The rule the screen read is not the rule in the file any more, so the
	// edit is refused rather than landing on whatever is there now.
	const auto stale = Purple::SetScheduleRule(
		text,
		Path(),
		QString(),
		0,
		{ 8 * 60, 17 * 60, u"work"_q },
		Rule(true, { 1 }, 9 * 60, 10 * 60, u"work"_q));
	CHECK(!stale.ok());
	CHECK(!stale.changed);
	CHECK_EQ(stale.text, text);
	CHECK(stale.error.contains(u"changed underneath"_q));

	const auto gone = Purple::SetScheduleRule(
		text,
		Path(),
		QString(),
		7,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(true, { 1 }, 9 * 60, 10 * 60, u"work"_q));
	CHECK(!gone.ok());
	CHECK_EQ(gone.text, text);

	// The broken rule in the middle is addressable like any other, and fixing
	// it leaves the rules on either side of it alone.
	const auto repaired = Purple::SetScheduleRule(
		text,
		Path(),
		QString(),
		1,
		{ 10 * 60, -1, u"play"_q },
		Rule(true, { 3 }, 10 * 60, 11 * 60, u"play"_q));
	CHECK(repaired.ok());
	CHECK(repaired.changed);

	// The three keys that block never had join the end of it in the column it
	// settled on, and `enabled_p' - too long for that column - takes the one
	// space rather than widening lines nobody asked to have rewritten.
	CHECK(repaired.text.contains(u"from   = \"10:00\"\npreset = \"play\"\n"
		"enabled_p = true\ndays   = [\"wed\"]\nto     = \"11:00\"\n"_q));
	const auto whole = Parse(repaired.text);
	CHECK(whole.ok());
	CHECK_EQ(whole.settings.schedule.rules.size(), size_t(3));
	CHECK_EQ(whole.settings.schedule.rules[0].from, 9 * 60);
	CHECK_EQ(whole.settings.schedule.rules[1].sourceIndex, 1);
	CHECK_EQ(whole.settings.schedule.rules[1].till, 11 * 60);
	CHECK_EQ(whole.settings.schedule.rules[2].sourceIndex, 2);
	CHECK_EQ(whole.settings.schedule.rules[2].from, 20 * 60);

	// A rule written inline is a table the app would have to re-serialise, so
	// it says so, with the line to go and look at.
	const auto inlined = u"[presets.work]\nlist_order = []\n\n[schedule]\n"
		"rules = [{ from = \"09:00\", to = \"10:00\", preset = \"work\" }]\n"_q;
	const auto refused = Purple::SetScheduleRule(
		inlined,
		Path(),
		QString(),
		0,
		{ 9 * 60, 10 * 60, u"work"_q },
		Rule(true, { 1 }, 9 * 60, 11 * 60, u"work"_q));
	CHECK(!refused.ok());
	CHECK(refused.error.contains(u"inline"_q));
	CHECK(refused.error.contains(u"line 5"_q));
	CHECK_EQ(refused.text, inlined);

	// And a rule the parser would throw away is refused before it is written,
	// rather than being saved into a file that then drops it.
	const auto empty = Purple::SetScheduleRule(
		text,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(true, { 1 }, 9 * 60, 9 * 60, u"work"_q));
	CHECK(!empty.ok());
	CHECK(empty.error.contains(u"same time"_q));
	CHECK_EQ(empty.text, text);

	// A rewritten value keeps the carriage return that ends its line, which is
	// not part of the value however much it looks like one.
	const auto windows = u"[presets.work]\r\nlist_order = []\r\n\r\n"
		"[schedule]\r\n[[schedule.rules]]\r\ndays = [\"mon\"]\r\n"
		"from = \"09:00\"\r\nto = \"17:00\"\r\npreset = \"work\"\r\n"_q;
	const auto rewritten = Purple::SetScheduleRule(
		windows,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(true, { 2 }, 10 * 60, 18 * 60, u"work"_q));
	CHECK(rewritten.ok());
	CHECK(rewritten.text.contains(u"from = \"10:00\"\r\n"_q));
	CHECK(rewritten.text.contains(u"days = [\"tue\"]\r\n"_q));
	CHECK(rewritten.text.contains(u"enabled_p = true\r\n"_q));
	CHECK(!rewritten.text.contains(u"\n\n"_q));
	CHECK_EQ(Parse(rewritten.text).settings.schedule.rules.size(), size_t(1));
	CHECK_EQ(Parse(rewritten.text).settings.schedule.rules[0].till, 18 * 60);

	// A rule block a person wrote wide and left an `enabled_p' out of. Only a
	// hand-written block can be missing a key at all - RuleValues writes all
	// five whenever the app writes a rule - so the column the added line has to
	// join is always one somebody chose by hand.
	const auto wide = u"[presets.work]\nlist_order = []\n\n[schedule]\n"
		"[[schedule.rules]]\ndays          = [\"mon\"]\n"
		"from          = \"09:00\"\nto            = \"17:00\"\n"
		"preset        = \"work\"\n"_q;
	const auto joined = Purple::SetScheduleRule(
		wide,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(false, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(joined.ok());
	CHECK(joined.changed);
	CHECK(joined.text.contains(u"preset        = \"work\"\n"
		"enabled_p     = false\n"_q));
	CHECK(Parse(joined.text).ok());
	CHECK(!Parse(joined.text).settings.schedule.rules[0].enabled);

	// A block that agrees on no column - written with one space, which is what
	// no padding at all looks like - gets the one space back. The alignment is
	// the file's, not a house style imposed on it.
	const auto plain = u"[presets.work]\nlist_order = []\n\n[schedule]\n"
		"[[schedule.rules]]\ndays = [\"mon\"]\nfrom = \"09:00\"\n"
		"to = \"17:00\"\npreset = \"work\"\n"_q;
	const auto plainly = Purple::SetScheduleRule(
		plain,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(false, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(plainly.ok());
	CHECK(plainly.text.contains(u"preset = \"work\"\nenabled_p = false\n"_q));

	// And a key too long for the column the block settled on takes the one
	// space too, leaving every line that was there exactly as it was: a splice
	// does not reflow lines it was not asked to touch.
	const auto narrow = u"[presets.work]\nlist_order = []\n\n[schedule]\n"
		"[[schedule.rules]]\ndays   = [\"mon\"]\nfrom   = \"09:00\"\n"
		"to     = \"17:00\"\npreset = \"work\"\n"_q;
	const auto longest = Purple::SetScheduleRule(
		narrow,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(false, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(longest.ok());
	CHECK(longest.text.contains(u"days   = [\"mon\"]\nfrom   = \"09:00\"\n"
		"to     = \"17:00\"\npreset = \"work\"\nenabled_p = false\n"_q));

	// A file mid-edit is left exactly as it is.
	const auto broken = Purple::SetScheduleRule(
		u"[schedule\nenabled_p = true"_q,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(true, { 1 }, 9 * 60, 10 * 60, u"work"_q));
	CHECK(!broken.ok());
	CHECK_EQ(broken.text, u"[schedule\nenabled_p = true"_q);
}

void TestSpliceScheduleAppend() {
	Begin("splice schedule append");

	const auto text = ScheduleExample();
	const auto added = Purple::AppendScheduleRule(
		text,
		Path(),
		QString(),
		Rule(true, { 7 }, 18 * 60, 20 * 60, u"work"_q));
	CHECK(added.ok());
	CHECK(added.changed);
	CHECK(added.text.contains(u"[[schedule.rules]]\nenabled_p = true\n"
		"days      = [\"sun\"]\nfrom      = \"18:00\"\nto        = \"20:00\"\n"
		"preset    = \"work\"\n"_q));

	// It goes after the last rule and before whatever section came next, which
	// is where a reader of the schedule will find it.
	CHECK(added.text.indexOf(u"18:00"_q) > added.text.indexOf(u"20:00\"\n"
		"preset    = \"play\""_q));
	CHECK(added.text.indexOf(u"[peek]"_q) > added.text.indexOf(u"18:00"_q));
	CHECK(added.text.contains(u"# the weekday window"_q));
	CHECK(added.text.contains(u"# the important one"_q));

	const auto back = Parse(added.text);
	CHECK(back.ok());
	CHECK_EQ(back.settings.schedule.rules.size(), size_t(3));
	CHECK_EQ(back.settings.schedule.rules[2].sourceIndex, 3);
	CHECK_EQ(back.settings.schedule.rules[2].from, 18 * 60);
	CHECK_EQ(back.settings.schedule.rules[2].preset, u"work"_q);

	// A [schedule] with no rules yet takes the first one under its own keys.
	const auto bare = u"[presets.work]\nlist_order = []\n\n[schedule]\n"
		"# off for now\nenabled_p = false\n\n[peek]\nhotkey = \"Ctrl+K\"\n"_q;
	const auto first = Purple::AppendScheduleRule(
		bare,
		Path(),
		QString(),
		Rule(true, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(first.ok());
	CHECK(first.text.contains(u"# off for now\nenabled_p = false\n\n"
		"[[schedule.rules]]"_q));
	CHECK(first.text.contains(u"\n\n[peek]"_q));
	CHECK(Parse(first.text).ok());
	CHECK_EQ(Parse(first.text).settings.schedule.rules.size(), size_t(1));

	// No schedule at all: the section goes in with the rule.
	const auto none = u"[presets.work]\nlist_order = []\n"_q;
	const auto started = Purple::AppendScheduleRule(
		none,
		Path(),
		QString(),
		Rule(true, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(started.ok());
	CHECK(started.text.startsWith(none));
	CHECK(started.text.contains(u"\n[schedule]\n[[schedule.rules]]\n"_q));
	CHECK(Parse(started.text).ok());
	CHECK_EQ(Parse(started.text).settings.schedule.rules.size(), size_t(1));

	// An empty file gains no leading blank line.
	const auto fresh = Purple::AppendScheduleRule(
		QString(),
		Path(),
		QString(),
		Rule(true, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(fresh.ok());
	CHECK(fresh.text.startsWith(u"[schedule]\n[[schedule.rules]]\n"_q));
	CHECK(fresh.text.endsWith(u"preset    = \"work\"\n"_q));

	// The refusals: an inline [schedule], and a rule the parser would drop.
	const auto inlined = u"schedule = { enabled_p = true }\n"_q;
	const auto refused = Purple::AppendScheduleRule(
		inlined,
		Path(),
		QString(),
		Rule(true, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(!refused.ok());
	CHECK(refused.error.contains(u"inline"_q));
	CHECK(refused.error.contains(u"line 1"_q));
	CHECK_EQ(refused.text, inlined);

	// A file with Windows endings keeps them, including on the lines we write.
	const auto crlf = u"[presets.work]\r\nlist_order = []\r\n\r\n"
		"[schedule]\r\nenabled_p = true\r\n"_q;
	const auto kept = Purple::AppendScheduleRule(
		crlf,
		Path(),
		QString(),
		Rule(true, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(kept.ok());
	CHECK(kept.text.contains(u"[[schedule.rules]]\r\nenabled_p = true\r\n"_q));
	CHECK(kept.text.contains(u"preset    = \"work\"\r\n"_q));
	CHECK(!kept.text.contains(u"\n\n"_q));
	CHECK_EQ(Parse(kept.text).settings.schedule.rules.size(), size_t(1));

	const auto nameless = Purple::AppendScheduleRule(
		text,
		Path(),
		QString(),
		Rule(true, { 1 }, 9 * 60, 17 * 60, QString()));
	CHECK(!nameless.ok());
	CHECK(nameless.error.contains(u"needs a preset"_q));
	CHECK_EQ(nameless.text, text);
}

void TestSpliceScheduleRemove() {
	Begin("splice schedule remove");

	const auto text = ScheduleExample();
	const auto first = Purple::RemoveScheduleRule(
		text,
		Path(),
		QString(),
		0,
		{ 9 * 60, 17 * 60, u"work"_q });
	CHECK(first.ok());
	CHECK(first.changed);
	CHECK(!first.text.contains(u"17:00"_q));

	// The comment above the block it took out stays - it is the user's, and
	// nothing here can tell whether it was about the rule or about the section.
	// So does the blank line above the block that follows.
	CHECK(first.text.contains(u"# the weekday window\n\n[[schedule.rules]]\n"
		"from   = \"10:00\""_q));
	CHECK(first.text.contains(u"# when work happens"_q));
	CHECK(first.text.contains(u"[peek]"_q));

	const auto back = Parse(first.text);
	CHECK(back.ok());
	CHECK_EQ(back.settings.schedule.rules.size(), size_t(1));
	CHECK_EQ(back.settings.schedule.rules[0].sourceIndex, 1);
	CHECK_EQ(back.settings.schedule.rules[0].from, 20 * 60);

	// The last rule leaves the section that follows it where it was.
	const auto last = Purple::RemoveScheduleRule(
		text,
		Path(),
		QString(),
		2,
		{ 20 * 60, 23 * 60, u"play"_q });
	CHECK(last.ok());
	CHECK(last.text.contains(u"preset = \"play\"\n\n[peek]"_q));
	CHECK(!last.text.contains(u"23:00"_q));
	CHECK_EQ(Parse(last.text).settings.schedule.rules.size(), size_t(1));

	// The only rule there was leaves the section itself standing.
	const auto single = u"[presets.work]\nlist_order = []\n\n[schedule]\n"
		"[[schedule.rules]]\nfrom = \"09:00\"\nto = \"10:00\"\n"
		"preset = \"work\"\n"_q;
	const auto emptied = Purple::RemoveScheduleRule(
		single,
		Path(),
		QString(),
		0,
		{ 9 * 60, 10 * 60, u"work"_q });
	CHECK(emptied.ok());
	CHECK_EQ(
		emptied.text,
		u"[presets.work]\nlist_order = []\n\n[schedule]\n"_q);
	CHECK(Parse(emptied.text).settings.schedule.rules.empty());
	CHECK(Parse(emptied.text).settings.schedule.enabled);

	// The same two refusals as the other ops.
	const auto stale = Purple::RemoveScheduleRule(
		text,
		Path(),
		QString(),
		2,
		{ 21 * 60, 23 * 60, u"play"_q });
	CHECK(!stale.ok());
	CHECK(stale.error.contains(u"changed underneath"_q));
	CHECK_EQ(stale.text, text);

	const auto gone = Purple::RemoveScheduleRule(
		text,
		Path(),
		QString(),
		9,
		{ 20 * 60, 23 * 60, u"play"_q });
	CHECK(!gone.ok());
	CHECK_EQ(gone.text, text);

	const auto inlined = u"[schedule]\nrules = [{ from = \"09:00\", "
		"to = \"10:00\", preset = \"work\" }]\n"_q;
	const auto refused = Purple::RemoveScheduleRule(
		inlined,
		Path(),
		QString(),
		0,
		{ 9 * 60, 10 * 60, u"work"_q });
	CHECK(!refused.ok());
	CHECK(refused.error.contains(u"inline"_q));
	CHECK_EQ(refused.text, inlined);
}

// One file describing three devices: a flat array that predates rulesets, a
// ruleset for phones, a ruleset that runs everywhere alongside whatever wins,
// and one for a laptop nobody in these tests is holding.
[[nodiscard]] QString RulesetsExample() {
	return uR"(# my settings

[presets.work]
list_order = []

[presets.home]
list_order = []

[schedule]
# when work happens
enabled_p = true

# the rules everybody had before rulesets existed
[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"   # the important one

# the phone works longer hours
[[schedule.rulesets]]
name    = "phone"
device  = "mobile"
outside = "home"

[[schedule.rulesets.rules]]
days   = ["mon"]
from   = "08:00"
to     = "18:00"
preset = "work"

[[schedule.rulesets]]
name = "quiet"
mode = "always"

[[schedule.rulesets.rules]]
days   = ["mon"]
from   = "22:00"
to     = "07:00"
preset = "home"

[[schedule.rulesets]]
name   = "the laptop"
device = "mac-3f9a"

[[schedule.rulesets.rules]]
days   = ["mon"]
from   = "10:00"
to     = "11:00"
preset = "home"

[peek]
hotkey = "Ctrl+Alt+K"
)"_q;
}

[[nodiscard]] Purple::DeviceIdentity Device(
		const QString &id,
		const QString &platform,
		const QString &cls) {
	auto result = Purple::DeviceIdentity();
	result.id = id;
	result.platform = platform;
	result.cls = cls;
	return result;
}

// Budgets with everything the splicer has to survive: a comment above a block
// and beside a value, keys set away from their defaults, and a budget the
// parser throws away sitting in the middle of the ones it keeps.
[[nodiscard]] QString BudgetExample() {
	return uR"(# my settings

[presets.work]
list_order = []

[screen_time]
# the log is on
enabled_p = true

# the noisy one
[[screen_time.budgets]]
target  = "chat:7"
per_day = "30m"
mode    = "hard"   # behind a cover
snooze  = "10m"

[[screen_time.budgets]]
target  = "kind:bananas"
per_day = "1h"

[[screen_time.budgets]]
target          = "preset:work"
per_day         = "2h"
snoozes_per_day = 0

[peek]
hotkey = "Ctrl+Alt+K"
)"_q;
}

[[nodiscard]] Purple::ScreenTimeBudget Budget(
		const QString &target,
		int perDaySeconds) {
	auto result = Purple::ScreenTimeBudget();
	result.target = target;
	result.perDaySeconds = perDaySeconds;
	return result;
}

void TestBudgetIdentity() {
	Begin("budget identity");

	const auto parsed = Parse(BudgetExample());
	CHECK(parsed.ok());
	const auto &budgets = parsed.settings.screenTime.budgets;

	// The middle budget names a kind that is not one, so the parser drops it -
	// and the budget after it keeps the index it has in the file rather than
	// moving up one. That is the whole reason the index is recorded: an edit
	// made from a screen has to land on the budget the user was looking at.
	CHECK_EQ(budgets.size(), size_t(2));
	CHECK_EQ(budgets[0].sourceIndex, 0);
	CHECK_EQ(budgets[1].sourceIndex, 2);
	CHECK_EQ(budgets[1].preset, u"work"_q);
	CHECK_EQ(budgets[0].snoozeSeconds, 10 * 60);
	CHECK_EQ(budgets[0].snoozesPerDay, 2);
	CHECK_EQ(budgets[1].snoozesPerDay, 0);

	// A budget that came from nowhere says so.
	CHECK_EQ(Purple::ScreenTimeBudget().sourceIndex, -1);
}

void TestSpliceBudgetAppend() {
	Begin("splice budget append");

	const auto text = BudgetExample();
	auto added = Budget(u"kind:groups"_q, 45 * 60);
	const auto first = Purple::AppendBudget(text, Path(), added);
	CHECK(first.ok());
	CHECK(first.changed);

	// Everything at its default is left out of the file: a budget that spells
	// out what it would have meant anyway is harder to read for no gain.
	CHECK(first.text.contains(u"[[screen_time.budgets]]\n"
		"target  = \"kind:groups\"\nper_day = \"45m\"\n"_q));
	CHECK(!first.text.contains(u"soft"_q));

	// It goes after the last budget and before whatever section came next.
	CHECK(first.text.indexOf(u"kind:groups"_q)
		> first.text.indexOf(u"snoozes_per_day = 0"_q));
	CHECK(first.text.indexOf(u"[peek]"_q)
		> first.text.indexOf(u"kind:groups"_q));
	CHECK(first.text.contains(u"# the noisy one"_q));
	CHECK(first.text.contains(u"# behind a cover"_q));
	CHECK(first.text.contains(u"# the log is on"_q));

	const auto back = Parse(first.text);
	CHECK(back.ok());
	CHECK_EQ(back.settings.screenTime.budgets.size(), size_t(3));
	CHECK_EQ(back.settings.screenTime.budgets[2].sourceIndex, 3);
	CHECK_EQ(back.settings.screenTime.budgets[2].perDaySeconds, 45 * 60);
	CHECK_EQ(back.settings.screenTime.budgets[2].snoozesPerDay, 2);
	CHECK(back.settings.screenTime.budgets[2].mode
		== Purple::BudgetMode::Soft);

	// A key away from its default is written, and the keys line up on the
	// widest one that is actually there.
	auto strict = Budget(u"all"_q, 2 * 60 * 60);
	strict.mode = Purple::BudgetMode::Hard;
	strict.snoozeSeconds = 90;
	strict.snoozesPerDay = 0;
	const auto full = Purple::AppendBudget(text, Path(), strict);
	CHECK(full.ok());
	CHECK(full.text.contains(u"[[screen_time.budgets]]\n"
		"target          = \"all\"\nper_day         = \"2h\"\n"
		"mode            = \"hard\"\nsnooze          = \"90s\"\n"
		"snoozes_per_day = 0\n"_q));
	CHECK_EQ(Parse(full.text).settings.screenTime.budgets[2].snoozeSeconds, 90);

	// A [screen_time] with no budgets yet takes the first one under its own
	// keys, which is where somebody reading it looks.
	const auto bare = u"[presets.work]\nlist_order = []\n\n[screen_time]\n"
		"# off for now\nenabled_p = false\n\n[peek]\nhotkey = \"Ctrl+K\"\n"_q;
	const auto under = Purple::AppendBudget(
		bare,
		Path(),
		Budget(u"all"_q, 60 * 60));
	CHECK(under.ok());
	CHECK(under.text.contains(u"# off for now\nenabled_p = false\n\n"
		"[[screen_time.budgets]]"_q));
	CHECK(under.text.contains(u"\n\n[peek]"_q));
	CHECK_EQ(Parse(under.text).settings.screenTime.budgets.size(), size_t(1));

	// No screen time at all: the section goes in with the budget.
	const auto none = u"[presets.work]\nlist_order = []\n"_q;
	const auto started = Purple::AppendBudget(
		none,
		Path(),
		Budget(u"chat:5"_q, 15 * 60));
	CHECK(started.ok());
	CHECK(started.text.startsWith(none));
	CHECK(started.text.contains(
		u"\n[screen_time]\n[[screen_time.budgets]]\n"_q));
	CHECK(Parse(started.text).ok());
	CHECK_EQ(Parse(started.text).settings.screenTime.budgets.size(), size_t(1));
	CHECK_EQ(Parse(started.text).settings.screenTime.budgets[0].chat, 5);

	// An empty file gains no leading blank line.
	const auto fresh = Purple::AppendBudget(
		QString(),
		Path(),
		Budget(u"all"_q, 30 * 60));
	CHECK(fresh.ok());
	CHECK(fresh.text.startsWith(
		u"[screen_time]\n[[screen_time.budgets]]\n"_q));
	CHECK(fresh.text.endsWith(u"per_day = \"30m\"\n"_q));

	// A file with Windows endings keeps them, including on the lines we write.
	const auto crlf = u"[presets.work]\r\nlist_order = []\r\n\r\n"
		"[screen_time]\r\nenabled_p = true\r\n"_q;
	const auto kept = Purple::AppendBudget(
		crlf,
		Path(),
		Budget(u"all"_q, 60 * 60));
	CHECK(kept.ok());
	CHECK(kept.text.contains(u"[[screen_time.budgets]]\r\n"
		"target  = \"all\"\r\nper_day = \"1h\"\r\n"_q));
	CHECK(!kept.text.contains(u"\n\n"_q));
	CHECK_EQ(Parse(kept.text).settings.screenTime.budgets.size(), size_t(1));

	// The refusals: an inline [screen_time], a budgets array the file wrote out
	// in full, a target with nothing in it, and one the parser would drop.
	const auto inlined = u"screen_time = { enabled_p = true }\n"_q;
	const auto refused = Purple::AppendBudget(
		inlined,
		Path(),
		Budget(u"all"_q, 60 * 60));
	CHECK(!refused.ok());
	CHECK(refused.error.contains(u"inline"_q));
	CHECK(refused.error.contains(u"line 1"_q));
	CHECK_EQ(refused.text, inlined);

	const auto literal = u"[screen_time]\nbudgets = []\n"_q;
	const auto array = Purple::AppendBudget(
		literal,
		Path(),
		Budget(u"all"_q, 60 * 60));
	CHECK(!array.ok());
	CHECK(array.error.contains(u"empty array"_q));
	CHECK_EQ(array.text, literal);

	const auto nameless = Purple::AppendBudget(
		text,
		Path(),
		Budget(u"   "_q, 60 * 60));
	CHECK(!nameless.ok());
	CHECK(nameless.error.contains(u"needs a target"_q));
	CHECK_EQ(nameless.text, text);

	const auto nonsense = Purple::AppendBudget(
		text,
		Path(),
		Budget(u"chat:banana"_q, 60 * 60));
	CHECK(!nonsense.ok());
	CHECK(nonsense.error.contains(u"would not read back"_q));
	CHECK_EQ(nonsense.text, text);

	// A file mid-edit is left exactly as it is.
	const auto broken = Purple::AppendBudget(
		u"[screen_time\nenabled_p = true"_q,
		Path(),
		Budget(u"all"_q, 60 * 60));
	CHECK(!broken.ok());
	CHECK_EQ(broken.text, u"[screen_time\nenabled_p = true"_q);
}

void TestSpliceBudgetSet() {
	Begin("splice budget set");

	const auto text = BudgetExample();
	auto edited = Budget(u"chat:7"_q, 20 * 60);
	edited.mode = Purple::BudgetMode::Hard;
	edited.snoozeSeconds = 10 * 60;
	const auto changed = Purple::SetBudget(
		text,
		Path(),
		0,
		u"chat:7"_q,
		edited);
	CHECK(changed.ok());
	CHECK(changed.changed);

	// The value is rewritten where it stands, so the spacing and the comment
	// beside one survive.
	CHECK(changed.text.contains(u"per_day = \"20m\""_q));
	CHECK(changed.text.contains(u"mode    = \"hard\"   # behind a cover"_q));
	CHECK(changed.text.contains(u"# the noisy one"_q));
	CHECK(changed.text.contains(u"[peek]"_q));
	CHECK(changed.text.contains(u"snoozes_per_day = 0"_q));
	CHECK_EQ(Parse(changed.text).settings.screenTime.budgets[0].perDaySeconds,
		20 * 60);

	// Writing what is already there writes nothing.
	auto same = Budget(u"preset:work"_q, 2 * 60 * 60);
	same.snoozesPerDay = 0;
	const auto quiet = Purple::SetBudget(
		text,
		Path(),
		2,
		u"preset:work"_q,
		same);
	CHECK(quiet.ok());
	CHECK(!quiet.changed);
	CHECK_EQ(quiet.text, text);

	// Everything back to its default takes those keys out of the file: a
	// screen says "the default" by not writing it down.
	const auto plain = Purple::SetBudget(
		text,
		Path(),
		0,
		u"chat:7"_q,
		Budget(u"chat:7"_q, 30 * 60));
	CHECK(plain.ok());
	CHECK(plain.changed);
	CHECK(!plain.text.contains(u"mode"_q));
	CHECK(!plain.text.contains(u"# behind a cover"_q));
	CHECK(!plain.text.contains(u"snooze  ="_q));
	CHECK(plain.text.contains(u"# the noisy one\n[[screen_time.budgets]]\n"
		"target  = \"chat:7\"\nper_day = \"30m\"\n\n"_q));
	const auto stripped = Parse(plain.text);
	CHECK(stripped.ok());
	CHECK_EQ(stripped.settings.screenTime.budgets.size(), size_t(2));
	CHECK(stripped.settings.screenTime.budgets[0].mode
		== Purple::BudgetMode::Soft);
	CHECK_EQ(stripped.settings.screenTime.budgets[0].snoozeSeconds, 5 * 60);
	CHECK_EQ(stripped.settings.screenTime.budgets[0].snoozesPerDay, 2);

	// And back again: a key the block no longer has joins the end of it, lined
	// up with the keys that are already there rather than with one space - a
	// `mode = "hard"' under a `target  =' reads as a different block. The key
	// too long for that column takes the one space, because widening it would
	// mean re-padding the lines above, which a splicer does not do to lines it
	// was not asked to change.
	auto restored = Budget(u"chat:7"_q, 30 * 60);
	restored.mode = Purple::BudgetMode::Hard;
	restored.snoozeSeconds = 60;
	restored.snoozesPerDay = 1;
	const auto again = Purple::SetBudget(
		plain.text,
		Path(),
		0,
		u"chat:7"_q,
		restored);
	CHECK(again.ok());
	CHECK(again.text.contains(u"target  = \"chat:7\"\nper_day = \"30m\"\n"
		"mode    = \"hard\"\nsnooze  = \"1m\"\nsnoozes_per_day = 1\n"_q));

	// A block written with one space everywhere gets one space back: the
	// alignment is the file's, not a house style imposed on it.
	const auto plainly = Purple::SetBudget(
		u"[[screen_time.budgets]]\ntarget = \"chat:7\"\nper_day = \"30m\"\n"_q,
		Path(),
		0,
		u"chat:7"_q,
		restored);
	CHECK(plainly.ok());
	CHECK(plainly.text.contains(u"per_day = \"30m\"\nmode = \"hard\"\n"
		"snooze = \"1m\"\nsnoozes_per_day = 1\n"_q));

	// A block whose own lines disagree has no alignment to match, so a key
	// added to it is written the plainest way rather than picking a side.
	const auto mixed = Purple::SetBudget(
		u"[[screen_time.budgets]]\ntarget  = \"chat:7\"\nper_day= \"30m\"\n"_q,
		Path(),
		0,
		u"chat:7"_q,
		restored);
	CHECK(mixed.ok());
	CHECK(mixed.text.contains(u"mode = \"hard\"\n"_q));

	// An indented block keeps its indentation and lines up inside it.
	const auto nested = Purple::SetBudget(
		u"[[screen_time.budgets]]\n  target  = \"chat:7\"\n"
		"  per_day = \"30m\"\n"_q,
		Path(),
		0,
		u"chat:7"_q,
		restored);
	CHECK(nested.ok());
	CHECK(nested.text.contains(u"  mode    = \"hard\"\n"_q));
	const auto whole = Parse(again.text);
	CHECK(whole.ok());
	CHECK_EQ(whole.settings.screenTime.budgets.size(), size_t(2));
	CHECK(whole.settings.screenTime.budgets[0].mode
		== Purple::BudgetMode::Hard);
	CHECK_EQ(whole.settings.screenTime.budgets[0].snoozeSeconds, 60);
	CHECK_EQ(whole.settings.screenTime.budgets[0].snoozesPerDay, 1);

	// The broken budget in the middle is addressable like any other, and fixing
	// it leaves the budgets on either side of it alone.
	const auto repaired = Purple::SetBudget(
		text,
		Path(),
		1,
		u"kind:bananas"_q,
		Budget(u"kind:channels"_q, 60 * 60));
	CHECK(repaired.ok());
	CHECK(repaired.text.contains(u"target  = \"kind:channels\""_q));
	const auto three = Parse(repaired.text);
	CHECK(three.ok());
	CHECK_EQ(three.settings.screenTime.budgets.size(), size_t(3));
	CHECK_EQ(three.settings.screenTime.budgets[0].sourceIndex, 0);
	CHECK_EQ(three.settings.screenTime.budgets[1].sourceIndex, 1);
	CHECK_EQ(three.settings.screenTime.budgets[2].sourceIndex, 2);
	CHECK_EQ(three.settings.screenTime.budgets[0].chat, 7);
	CHECK_EQ(three.settings.screenTime.budgets[2].preset, u"work"_q);

	// The budget the screen read is not the budget in the file any more, so the
	// edit is refused rather than landing on whatever is there now.
	const auto stale = Purple::SetBudget(
		text,
		Path(),
		2,
		u"chat:7"_q,
		Budget(u"chat:7"_q, 60 * 60));
	CHECK(!stale.ok());
	CHECK(!stale.changed);
	CHECK_EQ(stale.text, text);
	CHECK(stale.error.contains(u"changed underneath"_q));

	const auto gone = Purple::SetBudget(
		text,
		Path(),
		9,
		u"chat:7"_q,
		Budget(u"chat:7"_q, 60 * 60));
	CHECK(!gone.ok());
	CHECK_EQ(gone.text, text);

	// A budget written inline is a table the app would have to re-serialise, so
	// it says so, with the line to go and look at.
	const auto inlined = u"[screen_time]\nbudgets = [{ target = \"all\", "
		"per_day = \"1h\" }]\n"_q;
	const auto refused = Purple::SetBudget(
		inlined,
		Path(),
		0,
		u"all"_q,
		Budget(u"all"_q, 30 * 60));
	CHECK(!refused.ok());
	CHECK(refused.error.contains(u"inline"_q));
	CHECK(refused.error.contains(u"line 2"_q));
	CHECK_EQ(refused.text, inlined);

	// And a budget the parser would throw away is refused before it is written,
	// rather than being saved into a file that then drops it.
	const auto nonsense = Purple::SetBudget(
		text,
		Path(),
		0,
		u"chat:7"_q,
		Budget(u"kind:bananas"_q, 30 * 60));
	CHECK(!nonsense.ok());
	CHECK(nonsense.error.contains(u"would not read back"_q));
	CHECK_EQ(nonsense.text, text);

	// A rewritten value keeps the carriage return that ends its line.
	const auto crlf = u"[screen_time]\r\n[[screen_time.budgets]]\r\n"
		"target = \"all\"\r\nper_day = \"1h\"\r\n"_q;
	const auto windows = Purple::SetBudget(
		crlf,
		Path(),
		0,
		u"all"_q,
		Budget(u"all"_q, 30 * 60));
	CHECK(windows.ok());
	CHECK(windows.text.contains(u"per_day = \"30m\"\r\n"_q));
	CHECK(!windows.text.contains(u"\n\n"_q));
	CHECK_EQ(
		Parse(windows.text).settings.screenTime.budgets[0].perDaySeconds,
		30 * 60);
}

void TestSpliceBudgetRemove() {
	Begin("splice budget remove");

	const auto text = BudgetExample();
	const auto first = Purple::RemoveBudget(text, Path(), 0, u"chat:7"_q);
	CHECK(first.ok());
	CHECK(first.changed);
	CHECK(!first.text.contains(u"chat:7"_q));
	CHECK(!first.text.contains(u"# behind a cover"_q));

	// The comment above the block it took out stays - it is the user's, and
	// nothing here can tell whether it was about the budget or about the
	// section. So does the blank line above the block that follows.
	CHECK(first.text.contains(u"# the noisy one\n\n[[screen_time.budgets]]\n"
		"target  = \"kind:bananas\""_q));
	CHECK(first.text.contains(u"# the log is on"_q));
	CHECK(first.text.contains(u"[peek]"_q));

	const auto back = Parse(first.text);
	CHECK(back.ok());
	CHECK_EQ(back.settings.screenTime.budgets.size(), size_t(1));
	CHECK_EQ(back.settings.screenTime.budgets[0].sourceIndex, 1);
	CHECK_EQ(back.settings.screenTime.budgets[0].preset, u"work"_q);

	// The broken one in the middle goes by the same address as any other, and
	// the two it sat between keep theirs.
	const auto middle = Purple::RemoveBudget(
		text,
		Path(),
		1,
		u"kind:bananas"_q);
	CHECK(middle.ok());
	CHECK(!middle.text.contains(u"bananas"_q));
	const auto two = Parse(middle.text);
	CHECK(two.ok());
	CHECK_EQ(two.settings.screenTime.budgets.size(), size_t(2));
	CHECK_EQ(two.settings.screenTime.budgets[0].sourceIndex, 0);
	CHECK_EQ(two.settings.screenTime.budgets[1].sourceIndex, 1);
	CHECK_EQ(two.settings.screenTime.budgets[1].preset, u"work"_q);

	// The last budget leaves the section that follows it where it was.
	const auto last = Purple::RemoveBudget(
		text,
		Path(),
		2,
		u"preset:work"_q);
	CHECK(last.ok());
	CHECK(last.text.contains(u"per_day = \"1h\"\n\n[peek]"_q));
	CHECK(!last.text.contains(u"preset:work"_q));
	CHECK_EQ(Parse(last.text).settings.screenTime.budgets.size(), size_t(1));

	// The only budget there was leaves the section itself standing.
	const auto single = u"[presets.work]\nlist_order = []\n\n[screen_time]\n"
		"enabled_p = true\n\n[[screen_time.budgets]]\ntarget = \"all\"\n"
		"per_day = \"1h\"\n"_q;
	const auto emptied = Purple::RemoveBudget(single, Path(), 0, u"all"_q);
	CHECK(emptied.ok());
	CHECK_EQ(
		emptied.text,
		u"[presets.work]\nlist_order = []\n\n[screen_time]\n"
			"enabled_p = true\n"_q);
	CHECK(Parse(emptied.text).settings.screenTime.budgets.empty());
	CHECK(Parse(emptied.text).settings.screenTime.enabled);

	// The same refusals as the other ops.
	const auto stale = Purple::RemoveBudget(text, Path(), 2, u"chat:7"_q);
	CHECK(!stale.ok());
	CHECK(stale.error.contains(u"changed underneath"_q));
	CHECK_EQ(stale.text, text);

	const auto gone = Purple::RemoveBudget(text, Path(), 9, u"chat:7"_q);
	CHECK(!gone.ok());
	CHECK_EQ(gone.text, text);

	const auto missing = Purple::RemoveBudget(
		u"[screen_time]\nenabled_p = true\n"_q,
		Path(),
		0,
		u"all"_q);
	CHECK(!missing.ok());
	CHECK(missing.error.contains(u"no [[screen_time.budgets]]"_q));

	const auto inlined = u"[screen_time]\nbudgets = [{ target = \"all\", "
		"per_day = \"1h\" }]\n"_q;
	const auto refused = Purple::RemoveBudget(inlined, Path(), 0, u"all"_q);
	CHECK(!refused.ok());
	CHECK(refused.error.contains(u"inline"_q));
	CHECK_EQ(refused.text, inlined);
}

void TestSpliceRulesets() {
	Begin("splice rulesets");

	const auto text = RulesetsExample();

	// A new ruleset lands after everything the schedule already holds, so the
	// file keeps its schedule in one piece rather than growing a second one at
	// the bottom. Only what differs from the default is written down.
	const auto added = Purple::AddRuleset(
		text,
		Path(),
		u"tablet"_q,
		u"android"_q,
		Purple::RulesetMode::Always);
	CHECK(added.ok());
	CHECK(added.changed);
	CHECK(added.text.contains(u"[[schedule.rulesets]]\nname    = \"tablet\"\n"
		"device  = \"android\"\nmode    = \"always\"\n\n[peek]"_q));
	CHECK(added.text.contains(u"# my settings"_q));
	CHECK(added.text.contains(u"# the phone works longer hours"_q));
	const auto backAdded = Parse(added.text);
	CHECK(backAdded.ok());
	CHECK_EQ(backAdded.settings.schedule.rulesets.size(), size_t(5));
	const auto &tablet = backAdded.settings.schedule.rulesets[4];
	CHECK_EQ(tablet.name, u"tablet"_q);
	CHECK_EQ(tablet.device, u"android"_q);
	CHECK(tablet.mode == Purple::RulesetMode::Always);
	CHECK(tablet.rules.empty());

	// The defaults are left unwritten, because a file that spells out what it
	// would have meant anyway is harder to read for no gain.
	const auto plain = Purple::AddRuleset(
		text,
		Path(),
		u"tablet"_q,
		u"any"_q,
		Purple::RulesetMode::Enabled);
	CHECK(plain.ok());
	CHECK(plain.text.contains(u"[[schedule.rulesets]]\nname    = \"tablet\"\n"_q));
	CHECK(!plain.text.contains(u"mode    = \"enabled\""_q));

	// The name is the address every later edit goes through, so a second
	// ruleset cannot take one that is already in use.
	const auto taken = Purple::AddRuleset(
		text,
		Path(),
		u"PHONE"_q,
		QString(),
		Purple::RulesetMode::Enabled);
	CHECK(!taken.ok());
	CHECK(!taken.changed);
	CHECK(taken.error.contains(u"already a schedule ruleset"_q));

	const auto nameless = Purple::AddRuleset(
		text,
		Path(),
		u"   "_q,
		QString(),
		Purple::RulesetMode::Enabled);
	CHECK(!nameless.ok());
	CHECK(nameless.error.contains(u"needs a name"_q));

	// A file with no schedule at all gains the section along with the ruleset.
	const auto fresh = Purple::AddRuleset(
		u"[presets.work]\nlist_order = []\n"_q,
		Path(),
		u"phone"_q,
		u"mobile"_q,
		Purple::RulesetMode::Enabled);
	CHECK(fresh.ok());
	CHECK(fresh.text.contains(u"[schedule]\n[[schedule.rulesets]]\n"
		"name    = \"phone\"\ndevice  = \"mobile\"\n"_q));
	CHECK(Parse(fresh.text).ok());

	// One key at a time, where it stands, comment and spacing kept.
	const auto moved = Purple::SetRulesetString(
		text,
		Path(),
		u"phone"_q,
		u"outside"_q,
		u"normal"_q);
	CHECK(moved.ok());
	CHECK(moved.text.contains(u"outside = \"normal\""_q));
	CHECK_EQ(moved.text.count('\n'), text.count('\n'));
	CHECK_EQ(
		Parse(moved.text).settings.schedule.rulesets[1].outside.value_or(
			QString()),
		u"normal"_q);

	// A key the ruleset never had joins the end of its own block, above the
	// first of its rules rather than inside it.
	const auto scoped = Purple::SetRulesetString(
		text,
		Path(),
		u"quiet"_q,
		u"device"_q,
		u"desktop"_q);
	CHECK(scoped.ok());
	CHECK(scoped.text.contains(u"name = \"quiet\"\nmode = \"always\"\n"
		"device = \"desktop\"\n\n[[schedule.rulesets.rules]]"_q));
	CHECK_EQ(
		Parse(scoped.text).settings.schedule.rulesets[2].device,
		u"desktop"_q);

	// A key joining a ruleset lines its `=' up with the keys already in the
	// block, the way one written with it does. The ruleset's own `rules' are
	// blocks further down the file rather than a line of this block, so they
	// have no column to contribute and do not stop the rest from agreeing.
	const auto lined = Purple::SetRulesetString(
		text,
		Path(),
		u"phone"_q,
		u"mode"_q,
		u"always"_q);
	CHECK(lined.ok());
	CHECK(lined.text.contains(u"outside = \"home\"\nmode    = \"always\"\n\n"
		"[[schedule.rulesets.rules]]"_q));
	CHECK(Parse(lined.text).settings.schedule.rulesets[1].mode
		== Purple::RulesetMode::Always);

	// An empty value takes the key out, which is how a screen says "back to the
	// default" without writing the default down.
	const auto cleared = Purple::SetRulesetString(
		text,
		Path(),
		u"phone"_q,
		u"outside"_q,
		QString());
	CHECK(cleared.ok());
	CHECK(cleared.changed);
	CHECK(!cleared.text.contains(u"outside = \"home\""_q));
	CHECK(cleared.text.contains(u"device  = \"mobile\"\n\n"
		"[[schedule.rulesets.rules]]"_q));
	CHECK(!Parse(cleared.text).settings.schedule.rulesets[1]
		.outside.has_value());

	// Clearing what is not there, and setting what is already set, both write
	// nothing at all.
	const auto twice = Purple::SetRulesetString(
		cleared.text,
		Path(),
		u"phone"_q,
		u"outside"_q,
		QString());
	CHECK(twice.ok());
	CHECK(!twice.changed);
	const auto same = Purple::SetRulesetString(
		text,
		Path(),
		u"phone"_q,
		u"device"_q,
		u"mobile"_q);
	CHECK(same.ok());
	CHECK(!same.changed);
	CHECK_EQ(same.text, text);

	// A rename is allowed; a rename onto an address already in use is not.
	const auto renamed = Purple::SetRulesetString(
		text,
		Path(),
		u"phone"_q,
		u"name"_q,
		u"pocket"_q);
	CHECK(renamed.ok());
	CHECK_EQ(
		Parse(renamed.text).settings.schedule.rulesets[1].name,
		u"pocket"_q);
	const auto collides = Purple::SetRulesetString(
		text,
		Path(),
		u"phone"_q,
		u"name"_q,
		u"quiet"_q);
	CHECK(!collides.ok());
	CHECK(collides.error.contains(u"already a schedule ruleset"_q));

	const auto missing = Purple::SetRulesetString(
		text,
		Path(),
		u"nobody"_q,
		u"device"_q,
		u"mobile"_q);
	CHECK(!missing.ok());
	CHECK(missing.error.contains(u"no schedule ruleset called 'nobody'"_q));

	// A ruleset goes with its rules: they are its rules and mean nothing
	// without it. The comment above it stays, the way it does for a rule.
	const auto gone = Purple::RemoveRuleset(text, Path(), u"phone"_q);
	CHECK(gone.ok());
	CHECK(gone.changed);
	CHECK(!gone.text.contains(u"08:00"_q));
	CHECK(!gone.text.contains(u"\"mobile\""_q));
	CHECK(gone.text.contains(u"# the phone works longer hours\n\n"
		"[[schedule.rulesets]]\nname = \"quiet\""_q));
	CHECK(gone.text.contains(u"[peek]"_q));
	const auto backGone = Parse(gone.text);
	CHECK(backGone.ok());
	CHECK_EQ(backGone.settings.schedule.rulesets.size(), size_t(3));
	CHECK_EQ(backGone.settings.schedule.rulesets[1].name, u"quiet"_q);
	CHECK_EQ(backGone.settings.schedule.rules.size(), size_t(1));

	// The last ruleset in the file leaves the section after it where it was.
	const auto lastGone = Purple::RemoveRuleset(
		text,
		Path(),
		u"the laptop"_q);
	CHECK(lastGone.ok());
	CHECK(lastGone.text.contains(u"preset = \"home\"\n\n[peek]"_q));
	CHECK(!lastGone.text.contains(u"mac-3f9a"_q));

	const auto neverWas = Purple::RemoveRuleset(text, Path(), u"nobody"_q);
	CHECK(!neverWas.ok());
	CHECK_EQ(neverWas.text, text);
}

void TestSpliceRulesetRules() {
	Begin("splice ruleset rules");

	const auto text = RulesetsExample();

	// The same op as for a flat rule, addressed inside a ruleset, and the index
	// counts within that ruleset alone.
	const auto edited = Purple::SetScheduleRule(
		text,
		Path(),
		u"phone"_q,
		0,
		{ 8 * 60, 18 * 60, u"work"_q },
		Rule(true, { 1, 2 }, 7 * 60 + 30, 19 * 60, u"home"_q));
	CHECK(edited.ok());
	CHECK(edited.changed);
	CHECK(edited.text.contains(u"days   = [\"mon\", \"tue\"]"_q));
	CHECK(edited.text.contains(u"from   = \"07:30\""_q));
	CHECK(edited.text.contains(u"to     = \"19:00\""_q));

	// The flat rule and the other rulesets are exactly where they were.
	CHECK(edited.text.contains(u"preset = \"work\"   # the important one"_q));
	CHECK(edited.text.contains(u"# the phone works longer hours"_q));
	CHECK(edited.text.contains(u"name = \"quiet\"\nmode = \"always\""_q));
	const auto back = Parse(edited.text);
	CHECK(back.ok());
	CHECK_EQ(back.settings.schedule.rules.size(), size_t(1));
	CHECK_EQ(back.settings.schedule.rules[0].from, 9 * 60);
	CHECK_EQ(back.settings.schedule.rulesets[1].rules[0].from, 7 * 60 + 30);
	CHECK_EQ(back.settings.schedule.rulesets[1].rules[0].preset, u"home"_q);
	CHECK_EQ(back.settings.schedule.rulesets[2].rules[0].from, 22 * 60);

	// The guard against a stale screen holds inside a ruleset too: the same
	// index in the flat array is a different rule, and it is not touched.
	const auto stale = Purple::SetScheduleRule(
		text,
		Path(),
		u"phone"_q,
		0,
		{ 9 * 60, 17 * 60, u"work"_q },
		Rule(true, { 1 }, 7 * 60, 19 * 60, u"home"_q));
	CHECK(!stale.ok());
	CHECK(!stale.changed);
	CHECK_EQ(stale.text, text);
	CHECK(stale.error.contains(u"schedule ruleset 'phone' rule 1"_q));
	CHECK(stale.error.contains(u"changed underneath"_q));

	const auto nowhere = Purple::SetScheduleRule(
		text,
		Path(),
		u"nobody"_q,
		0,
		{ 8 * 60, 18 * 60, u"work"_q },
		Rule(true, { 1 }, 7 * 60, 19 * 60, u"home"_q));
	CHECK(!nowhere.ok());
	CHECK(nowhere.error.contains(u"no schedule ruleset called 'nobody'"_q));

	// A rule appended to a ruleset goes after that ruleset's last rule, before
	// the next ruleset's header.
	const auto appended = Purple::AppendScheduleRule(
		text,
		Path(),
		u"quiet"_q,
		Rule(true, { 6, 7 }, 12 * 60, 13 * 60, u"home"_q));
	CHECK(appended.ok());
	CHECK(appended.text.contains(u"[[schedule.rulesets.rules]]\n"
		"enabled_p = true\ndays      = [\"sat\", \"sun\"]\n"
		"from      = \"12:00\"\nto        = \"13:00\"\n"
		"preset    = \"home\"\n\n[[schedule.rulesets]]\n"
		"name   = \"the laptop\""_q));
	const auto backAppended = Parse(appended.text);
	CHECK(backAppended.ok());
	CHECK_EQ(backAppended.settings.schedule.rulesets[2].rules.size(), size_t(2));
	CHECK_EQ(backAppended.settings.schedule.rulesets[2].rules[1].from, 12 * 60);
	CHECK_EQ(backAppended.settings.schedule.rulesets[3].name, u"the laptop"_q);
	CHECK_EQ(backAppended.settings.schedule.rules.size(), size_t(1));

	// A ruleset with no rules yet takes its first one under its own keys, which
	// is where somebody reading the file looks for it.
	const auto bare = u"[presets.work]\nlist_order = []\n\n"
		"[[schedule.rulesets]]\nname   = \"phone\"\ndevice = \"mobile\"\n\n"
		"[peek]\nhotkey = \"Ctrl+Alt+K\"\n"_q;
	const auto started = Purple::AppendScheduleRule(
		bare,
		Path(),
		u"phone"_q,
		Rule(true, { 1 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK(started.ok());
	CHECK(started.text.contains(u"device = \"mobile\"\n\n"
		"[[schedule.rulesets.rules]]\nenabled_p = true"_q));
	CHECK(started.text.contains(u"[peek]"_q));
	const auto backStarted = Parse(started.text);
	CHECK(backStarted.ok());
	CHECK_EQ(backStarted.settings.schedule.rulesets[0].rules.size(), size_t(1));

	// And taking one out leaves the ruleset and everything after it alone.
	const auto removed = Purple::RemoveScheduleRule(
		text,
		Path(),
		u"phone"_q,
		0,
		{ 8 * 60, 18 * 60, u"work"_q });
	CHECK(removed.ok());
	CHECK(removed.changed);
	CHECK(!removed.text.contains(u"08:00"_q));
	CHECK(removed.text.contains(u"outside = \"home\"\n\n"
		"[[schedule.rulesets]]\nname = \"quiet\""_q));
	const auto backRemoved = Parse(removed.text);
	CHECK(backRemoved.ok());
	CHECK(backRemoved.settings.schedule.rulesets[1].rules.empty());
	CHECK_EQ(backRemoved.settings.schedule.rulesets[2].rules.size(), size_t(1));
	CHECK_EQ(backRemoved.settings.schedule.rules.size(), size_t(1));
}

void TestSetTableBoolImplicitHeader() {
	Begin("set table bool implicit header");

	// A file with rules but no [schedule] line of its own. toml++ still hands
	// back a table, pointing at the first rule - so the key has to bring the
	// missing header with it rather than being filed inside that rule.
	const auto text = u"# rules only\n\n[presets.work]\nlist_order = []\n\n"
		"[[schedule.rules]]\ndays   = [\"mon\"]\nfrom   = \"09:00\"\n"
		"to     = \"17:00\"\npreset = \"work\"\n"_q;
	const auto off = Purple::SetTableBool(
		text,
		Path(),
		u"schedule"_q,
		u"enabled_p"_q,
		false);
	CHECK(off.ok());
	CHECK(off.changed);
	CHECK(off.text.contains(u"[schedule]\nenabled_p = false\n\n"
		"[[schedule.rules]]"_q));
	CHECK(off.text.contains(u"# rules only"_q));
	const auto back = Parse(off.text);
	CHECK(back.ok());
	CHECK(!back.settings.schedule.enabled);
	CHECK_EQ(back.settings.schedule.rules.size(), size_t(1));

	// Once the header is there the key is edited in place like any other.
	const auto on = Purple::SetTableBool(
		off.text,
		Path(),
		u"schedule"_q,
		u"enabled_p"_q,
		true);
	CHECK(on.ok());
	CHECK(on.text.contains(u"[schedule]\nenabled_p = true\n"_q));
	CHECK_EQ(on.text.count('\n'), off.text.count('\n'));

	// A table written as dotted keys has no header to insert under, and a
	// header inserted above one would swallow it. So it says what to do.
	const auto dotted = Purple::SetTableBool(
		u"schedule.rules = []\n"_q,
		Path(),
		u"schedule"_q,
		u"enabled_p"_q,
		true);
	CHECK(!dotted.ok());
	CHECK(dotted.error.contains(u"dotted keys"_q));

	// An inline table is refused by name rather than by a parse failure the
	// user cannot act on.
	const auto inlined = Purple::SetTableBool(
		u"premium = { enabled_p = true }\n"_q,
		Path(),
		u"premium"_q,
		u"other_p"_q,
		true);
	CHECK(!inlined.ok());
	CHECK(inlined.error.contains(u"inline"_q));
}

void TestStateRoundTrip() {
	Begin("state round trip");

	auto state = Purple::State();
	state.activePreset = u"work"_q;
	state.activeSource = Purple::PresetSource::Schedule;
	state.previousPreset = u"normal"_q;
	state.previousSource = Purple::PresetSource::Manual;
	state.focusActive = true;
	state.focusSeen = true;
	state.schedulePaused = true;
	state.schedulePausedUntil = 1755500000;
	state.scheduleTarget = u"work"_q;
	state.peekActive = true;
	state.peekDeadlineUnix = 1755400000;
	state.resolvedCache.preset = u"work"_q;
	state.resolvedCache.viewName = u"Deep Work"_q;
	state.resolvedCache.hideEverywhere = true;
	state.resolvedCache.lists = {
		{ u"os"_q, Purple::ShowMode::Always, true },
		{ u"people"_q, Purple::ShowMode::Mention, false },
	};
	state.resolvedCache.folders = {
		{ .name = u"Music"_q, .notify = false },
		{ .name = u"Family"_q, .include = Purple::FolderInclude::All },
		{ .name = Purple::AllFoldersName(), .show = false, },
	};
	state.resolvedCache.views = {
		{
			u"Focus"_q,
			{ 5, 6 },
			{ { u"os"_q, Purple::ShowMode::Always, true } },
		},
	};

	const auto text = Purple::SerializeState(state);
	const auto back = Purple::ParseState(text, u"state.toml"_q);
	CHECK_EQ(back.activePreset, u"work"_q);
	CHECK(back.activeSource == Purple::PresetSource::Schedule);
	CHECK_EQ(back.previousPreset, u"normal"_q);
	CHECK(back.previousSource == Purple::PresetSource::Manual);
	CHECK(back.focusActive);
	CHECK(back.focusSeen);
	CHECK(back.schedulePaused);
	CHECK_EQ(back.schedulePausedUntil, int64(1755500000));
	CHECK_EQ(back.scheduleTarget, u"work"_q);
	CHECK(back.peekActive);
	CHECK_EQ(back.peekDeadlineUnix, int64(1755400000));

	CHECK(back.resolvedCache.valid());
	CHECK_EQ(back.resolvedCache.preset, u"work"_q);
	CHECK_EQ(back.resolvedCache.viewName, u"Deep Work"_q);
	CHECK(back.resolvedCache.hideEverywhere);
	CHECK_EQ(back.resolvedCache.lists.size(), size_t(2));
	CHECK_EQ(back.resolvedCache.lists[1].list, u"people"_q);
	CHECK_EQ(Mode(back.resolvedCache.lists[1].show),
		Mode(Purple::ShowMode::Mention));
	CHECK(!back.resolvedCache.lists[1].notify);
	
	
	CHECK_EQ(int(back.resolvedCache.folders.size()), 3);
	CHECK_EQ(back.resolvedCache.folders[0].name, u"Music"_q);
	CHECK(back.resolvedCache.folders[0].notify.has_value());
	CHECK(!back.resolvedCache.folders[0].notify.value_or(true));
	CHECK(!back.resolvedCache.folders[0].include.has_value());
	CHECK_EQ(back.resolvedCache.folders[1].name, u"Family"_q);
	CHECK_EQ(
		int(back.resolvedCache.folders[1].include.value_or(
			Purple::FolderInclude::None)),
		int(Purple::FolderInclude::All));
	CHECK(Purple::IsAllFolders(back.resolvedCache.folders[2]));
	CHECK(!back.resolvedCache.folders[2].show.value_or(true));

	CHECK_EQ(int(back.resolvedCache.views.size()), 1);
	CHECK_EQ(back.resolvedCache.views[0].name, u"Focus"_q);
	CHECK_EQ(back.resolvedCache.views[0].pinned,
		(std::vector<Purple::PeerIdValue>{ 5, 6 }));
	CHECK_EQ(int(back.resolvedCache.views[0].lists.size()), 1);
	CHECK_EQ(back.resolvedCache.views[0].lists[0].list, u"os"_q);

	// Serialising the round-tripped state reproduces the file exactly, so
	// nothing drifts as the app rewrites it over and over.
	CHECK_EQ(Purple::SerializeState(back), text);
}

void TestStateDefaults() {
	Begin("state defaults");

	// No file, and a file we cannot read, both start from stock behaviour
	// rather than from a preset the user never chose.
	for (const auto &text : { QString(), u"active_preset = ["_q }) {
		const auto state = Purple::ParseState(text, u"state.toml"_q);
		CHECK_EQ(state.activePreset, u"normal"_q);
		CHECK(state.activeSource == Purple::PresetSource::Manual);
		CHECK(!state.schedulePaused);
		CHECK_EQ(state.schedulePausedUntil, int64(0));
		CHECK(!state.focusActive);
		CHECK(!state.focusSeen);
		CHECK(!state.peekActive);
		CHECK(!state.resolvedCache.valid());
	}

	// A cache that names a preset but describes no lists is not usable: the
	// engine would resolve nothing and quietly default every chat.
	const auto partial = Purple::ParseState(
		u"active_preset = \"work\"\n[resolved_cache]\npreset = \"work\"\n"_q,
		u"state.toml"_q);
	CHECK_EQ(partial.activePreset, u"work"_q);
	CHECK(!partial.resolvedCache.valid());

	// A file written before the deadline existed: paused, and paused until it
	// is lifted by hand, which is exactly what it meant when it was written.
	const auto older = Purple::ParseState(
		u"active_preset = \"work\"\nschedule_paused = true\n"_q,
		u"state.toml"_q);
	CHECK(older.schedulePaused);
	CHECK_EQ(older.schedulePausedUntil, int64(0));

	// An unknown source name is not a reason to refuse the rest of the file.
	const auto odd = Purple::ParseState(
		u"active_preset = \"work\"\nactive_preset_source = \"telepathy\"\n"_q,
		u"state.toml"_q);
	CHECK_EQ(odd.activePreset, u"work"_q);
	CHECK(odd.activeSource == Purple::PresetSource::Manual);
}

void TestStateQuoting() {
	Begin("state quoting");

	// Preset names come out of the hand-written settings.toml, so they can
	// hold anything a TOML key can hold.
	auto state = Purple::State();
	state.activePreset = u"quote\" and \\ backslash"_q;
	state.resolvedCache.preset = state.activePreset;
	state.resolvedCache.lists = { { u"tab\there"_q, Purple::ShowMode::Always, true } };

	const auto text = Purple::SerializeState(state);
	const auto back = Purple::ParseState(text, u"state.toml"_q);
	CHECK_EQ(back.activePreset, state.activePreset);
	CHECK(back.resolvedCache.valid());
	CHECK_EQ(back.resolvedCache.lists[0].list, u"tab\there"_q);

	// Including a control character, which the file can only have written
	// escaped. Written back raw it would make state.toml unreadable, and an
	// unreadable state.toml reads as Normal: every hidden chat back in view.
	auto control = Purple::State();
	control.activePreset = u"bell \x07 and \x1f delete \x7f"_q;
	const auto controlBack = Purple::ParseState(
		Purple::SerializeState(control),
		u"state.toml"_q);
	CHECK_EQ(controlBack.activePreset, control.activePreset);
}

// The two fingerprints, and the rule they exist for. Everything about the
// ping-pong lives in ShouldAutoSend, so all of it is provable here: the app
// around it has a network and a file watcher and proves nothing cheaply.
void TestAutoSend() {
	Begin("auto send");

	const auto bytes = QByteArray("[sync]\nsend_after_save_p = true\n");
	const auto other = QByteArray("[sync]\nsend_after_save_p = false\n");
	const auto fingerprint = Purple::SettingsFingerprint(bytes);

	// "<length>:<sha256hex>", which is the shape the Android watcher writes -
	// the two halves of a sync have to be comparing the same string.
	CHECK(fingerprint.startsWith(
		QString::number(bytes.size()) + QChar(':')));
	CHECK_EQ(int(fingerprint.size()),
		QString::number(bytes.size()).size() + 1 + 64);
	CHECK_EQ(fingerprint, Purple::SettingsFingerprint(bytes));
	CHECK(fingerprint != Purple::SettingsFingerprint(other));

	// Empty bytes still have a fingerprint, and it is not the empty string -
	// which matters, because empty is what "never sent" is written as.
	CHECK(!Purple::SettingsFingerprint(QByteArray()).isEmpty());

	auto settings = Purple::Settings();
	auto state = Purple::State();

	// Off is off: nothing else is even asked.
	CHECK(!Purple::ShouldAutoSend(settings, state, bytes, false));

	settings.sync.sendAfterSave = true;
	CHECK(Purple::ShouldAutoSend(settings, state, bytes, false));

	// The import's own write never sends, even now, before anything has been
	// recorded: the bytes came from the other device.
	CHECK(!Purple::ShouldAutoSend(settings, state, bytes, true));

	// Sent once, and the same file does not go again. A different one does.
	state.lastSentFingerprint = fingerprint;
	CHECK(!Purple::ShouldAutoSend(settings, state, bytes, false));
	CHECK(Purple::ShouldAutoSend(settings, state, other, false));

	// The ping-pong itself: what this device wrote because the other device
	// sent it does not come back, however the save that follows was triggered.
	state = Purple::State();
	state.lastImportedFingerprint = fingerprint;
	CHECK(!Purple::ShouldAutoSend(settings, state, bytes, false));
	CHECK(Purple::ShouldAutoSend(settings, state, other, false));

	// Both round trip, and an older state.toml that has neither reads as
	// "never sent, never imported" rather than as anything else.
	state = Purple::State();
	state.activePreset = u"work"_q;
	state.lastSentFingerprint = fingerprint;
	state.lastImportedFingerprint = Purple::SettingsFingerprint(other);
	const auto text = Purple::SerializeState(state);
	const auto back = Purple::ParseState(text, u"state.toml"_q);
	CHECK_EQ(back.lastSentFingerprint, fingerprint);
	CHECK_EQ(back.lastImportedFingerprint,
		Purple::SettingsFingerprint(other));
	CHECK_EQ(Purple::SerializeState(back), text);

	const auto older = Purple::ParseState(
		u"active_preset = \"work\"\n"_q,
		u"state.toml"_q);
	CHECK(older.lastSentFingerprint.isEmpty());
	CHECK(older.lastImportedFingerprint.isEmpty());

	// Which is exactly the state that sends: an upgrade does not owe the user
	// a suppressed first send.
	CHECK(Purple::ShouldAutoSend(settings, older, bytes, false));
}

// A file exercising every resolution rule at once: a locked list, a chat in two
// lists, a three-deep inheritance chain, and a child that empties its folders.
[[nodiscard]] QString Presets() {
	return uR"(
[lists.os]
members = [ 100 ]

[lists.emergency]
members = [ 200, 300 ]

[lists.colleagues]
members = [ 300, 400 ]

[lists.private]
kinds = ["private"]

[lists.groups]
kinds = ["groups"]

[lists.channels]
kinds = ["channels"]

[lists.bots]
kinds = ["bots"]

[lists.everything]
kinds = ["private", "groups", "channels", "bots"]

[list_sets.protected]
list_order = [
  { list = "os",        show_mode = "always", notify_p = true },
  { list = "emergency", show_mode = "always", notify_p = true },
]

[presets.work]
list_order = [
  "*protected",
  { list = "colleagues", show_mode = "mention",  notify_p = true },
  { list = "private",    show_mode = "always",  notify_p = false },
  { list = "groups",     show_mode = "mention",  notify_p = true },
  { list = "channels",   show_mode = "never", notify_p = false },
  { list = "bots",       show_mode = "always",  notify_p = true },
]
folders = [ { name = "Music", notify_p = false } ]

[presets.strict]
list_order = [
  "*protected",
  { list = "colleagues", show_mode = "always",  notify_p = true },
  { list = "private",    show_mode = "never", notify_p = false },
  { list = "groups",     show_mode = "mention",  notify_p = true },
  { list = "channels",   show_mode = "never", notify_p = false },
]
folders = [ "*ALL" ]

[presets.lockdown]
list_order = [ "*protected" ]
folders = []
)"_q;
}

void TestResolveBasics() {
	Begin("resolve basics");

	const auto parsed = Parse(Presets());
	CHECK(parsed.ok());

	const auto work = Purple::Resolve(parsed.settings, u"work"_q);
	CHECK(work.has_value());
	CHECK(!work->normal);

	// The preset's own entries, in its own order, with "*protected" spliced in
	// at the front - not every list in the file.
	CHECK_EQ(work->lists.size(), size_t(7));
	CHECK_EQ(work->lists[0].list, u"os"_q);
	CHECK_EQ(Mode(work->list(u"private"_q)->show),
		Mode(Purple::ShowMode::Always));
	CHECK(!work->list(u"private"_q)->notify);
	CHECK_EQ(Mode(work->list(u"channels"_q)->show),
		Mode(Purple::ShowMode::Never));
	CHECK(work->list(u"everything"_q) == nullptr);

	// notify collapses here; show deliberately does not, because its default
	// depends on the chat and one entry can claim several kinds.
	CHECK_EQ(Mode(work->list(u"os"_q)->show), Mode(Purple::ShowMode::Always));
	CHECK_EQ(Mode(work->list(u"colleagues"_q)->show),
		Mode(Purple::ShowMode::Mention));

	CHECK_EQ(int(work->folders.size()), 1);
	CHECK_EQ(work->folders[0].name, u"Music"_q);
	CHECK(work->views.empty());

	// Off unless a preset asks: hiding a chat from the work view is a small
	// thing to get wrong, and taking it out of the forward picker is not.
	CHECK(!work->hideEverywhere);

	// Normal is a bypass, not a preset with everything switched on.
	const auto normal = Purple::Resolve(parsed.settings, u"normal"_q);
	CHECK(normal.has_value());
	CHECK(normal->normal);
	CHECK(normal->lists.empty());
	CHECK(Purple::MatchList(
		parsed.settings,
		*normal,
		400,
		Purple::ChatKind::Private) == nullptr);
	CHECK(Purple::Visible(
		parsed.settings,
		*normal,
		400,
		Purple::ChatKind::Private).show
		!= Purple::ShowMode::Never);

	// A preset the settings do not describe cannot be resolved, and the caller
	// is meant to fall back rather than to defaults. With no inheritance there
	// is no implicit root to land on either.
	CHECK(!Purple::Resolve(parsed.settings, u"ghost"_q).has_value());
	CHECK(!Purple::Resolve(parsed.settings, u"default"_q).has_value());
	CHECK(!Purple::Resolve(parsed.settings, QString()).has_value());
}

void TestResolveViewName() {
	Begin("resolve view name");

	const auto named = Parse(uR"(
[presets.work]
default_view_name = "Deep Work"

[presets.plain]
list_order = []

[presets."deep focus"]
list_order = []
)"_q);
	CHECK(named.ok());
	const auto work = Purple::Resolve(named.settings, u"work"_q);
	const auto plain = Purple::Resolve(named.settings, u"plain"_q);
	const auto spaced = Purple::Resolve(named.settings, u"deep focus"_q);
	CHECK(work.has_value() && work->viewName == u"Deep Work"_q);
	CHECK(plain.has_value() && plain->viewName == u"Plain"_q);

	// Only the first letter, so a name with a space in it is not title-cased
	// into something the user did not write.
	CHECK(spaced.has_value() && spaced->viewName == u"Deep focus"_q);
	CHECK_EQ(Purple::DefaultViewName(u"work"_q), u"Work"_q);
	CHECK_EQ(Purple::DefaultViewName(u"WORK"_q), u"WORK"_q);
	CHECK(Purple::DefaultViewName(QString()).isEmpty());

	// A capital anywhere means the casing was chosen, so it is left alone
	// rather than tidied into something the user did not write.
	CHECK_EQ(Purple::DefaultViewName(u"iH"_q), u"iH"_q);
	CHECK_EQ(Purple::DefaultViewName(u"deep Focus"_q), u"deep Focus"_q);
	CHECK_EQ(Purple::DefaultViewName(u"eBay"_q), u"eBay"_q);

	// Digits and punctuation are not capitals and decide nothing.
	CHECK_EQ(Purple::DefaultViewName(u"p0"_q), u"P0"_q);
	CHECK_EQ(Purple::DefaultViewName(u"9to5"_q), u"9to5"_q);

	// The cache carries it, so a broken reload does not also rename the tab.
	const auto cached = Purple::FromCache(
		Purple::ToCache(*work, named.settings));
	CHECK(cached.has_value() && cached->viewName == u"Deep Work"_q);

	// A cache written by a build that did not know the key still names the
	// tab something, rather than leaving it blank.
	auto older = Purple::ToCache(*work, named.settings);
	older.viewName = QString();
	const auto restored = Purple::FromCache(older);
	CHECK(restored.has_value() && restored->viewName == u"Work"_q);

	// The same answer from the parsed preset, without resolving it. This is
	// what the preset picker reads: it lists presets from the file, and a row
	// naming one has to agree with the tab that preset produces.
	const auto presets = &named.settings;
	CHECK(presets->preset(u"work"_q) != nullptr);
	CHECK_EQ(
		Purple::PresetTitle(*presets->preset(u"work"_q)),
		u"Deep Work"_q);
	CHECK_EQ(Purple::PresetTitle(*presets->preset(u"plain"_q)), u"Plain"_q);
	CHECK_EQ(
		Purple::PresetTitle(*presets->preset(u"deep focus"_q)),
		u"Deep focus"_q);

	// The two-argument form is what the gate has in hand, since a resolution
	// carries the name and the view name rather than the preset.
	CHECK_EQ(Purple::PresetTitle(u"work"_q, QString()), u"Work"_q);
	CHECK_EQ(Purple::PresetTitle(u"work"_q, u"Deep Work"_q), u"Deep Work"_q);

	// A name whose casing was chosen comes back as it was written, whichever
	// letter carries the capital.
	CHECK_EQ(Purple::PresetTitle(u"WORK"_q, QString()), u"WORK"_q);
	CHECK_EQ(Purple::PresetTitle(u"iH"_q, QString()), u"iH"_q);
	CHECK(Purple::PresetTitle(QString(), QString()).isEmpty());
}

void TestFallThrough() {
	Begin("fall-through");

	const auto parsed = Parse(Presets());

	// lockdown names two lists and nothing else. Everything they do not hold is
	// hidden AND silenced: a preset names what gets through, and saying nothing
	// about a chat is saying no.
	const auto lockdown = Purple::Resolve(parsed.settings, u"lockdown"_q);
	CHECK(lockdown.has_value());
	CHECK(Purple::MatchList(
		parsed.settings,
		*lockdown,
		999,
		Purple::ChatKind::Private) == nullptr);
	const auto missed = Purple::Visible(
		parsed.settings,
		*lockdown,
		999,
		Purple::ChatKind::Private);
	CHECK_EQ(Mode(missed.show), Mode(Purple::ShowMode::Never));
	CHECK(!missed.notify);
	

	// What it does name still comes through, by id and by kind alike.
	const auto kept = Purple::Visible(
		parsed.settings,
		*lockdown,
		100,
		Purple::ChatKind::Channel);
	CHECK(kept.show != Purple::ShowMode::Never);
	CHECK(kept.notify);

	// An entry naming a list that does not exist claims nothing, so the chat
	// falls through rather than being swallowed by a name that means nothing.
	const auto ghost = Parse(uR"(
[lists.a]
kinds = ["private"]

[presets.work]
list_order = [ { list = "ghosts", show_mode = "always" }, { list = "a", show_mode = "always" } ]
)"_q);
	const auto resolved = Purple::Resolve(ghost.settings, u"work"_q);
	CHECK_EQ(Purple::MatchList(
		ghost.settings,
		*resolved,
		1,
		Purple::ChatKind::Private)->list, u"a"_q);
}

void TestMatchPriority() {
	Begin("match priority");

	const auto parsed = Parse(Presets());
	const auto work = Purple::Resolve(parsed.settings, u"work"_q);

	// 300 is in both emergency and colleagues; the earlier entry wins.
	const auto matched = Purple::MatchList(
		parsed.settings,
		*work,
		300,
		Purple::ChatKind::Private);
	CHECK(matched != nullptr);
	CHECK_EQ(matched->list, u"emergency"_q);

	// 400 is only in colleagues.
	CHECK_EQ(Purple::MatchList(
		parsed.settings,
		*work,
		400,
		Purple::ChatKind::Private)->list, u"colleagues"_q);

	// A member id beats a kind rule further down, which is the whole point of
	// being able to name one chat out of a sweeping rule.
	CHECK_EQ(Purple::MatchList(
		parsed.settings,
		*work,
		100,
		Purple::ChatKind::Channel)->list, u"os"_q);
	CHECK_EQ(Purple::MatchList(
		parsed.settings,
		*work,
		999,
		Purple::ChatKind::Channel)->list, u"channels"_q);
	CHECK_EQ(Purple::MatchList(
		parsed.settings,
		*work,
		999,
		Purple::ChatKind::Bot)->list, u"bots"_q);

	// A list matches when either half does; both empty matches nothing.
	const auto os = parsed.settings.list(u"os"_q);
	CHECK(Purple::ListHolds(*os, 100, Purple::ChatKind::Bot));
	CHECK(!Purple::ListHolds(*os, 101, Purple::ChatKind::Bot));
	const auto bots = parsed.settings.list(u"bots"_q);
	CHECK(Purple::ListHolds(*bots, 12345, Purple::ChatKind::Bot));
	CHECK(!Purple::ListHolds(*bots, 12345, Purple::ChatKind::Group));

	// Moving an entry flips which of the two wins - the order in the preset IS
	// the priority, and nothing else decides it. The spread stays in the file,
	// just below colleagues, so this is a reorder rather than a deletion.
	const auto before =
		u"  \"*protected\",\n"
		"  { list = \"colleagues\", show_mode = \"mention\",  "
		"notify_p = true },\n"_q;
	auto swapped = Presets();
	CHECK(swapped.contains(before));
	swapped.replace(
		before,
		u"  { list = \"colleagues\", show_mode = \"mention\",  "
		"notify_p = true },\n  \"*protected\",\n"_q);
	const auto reparsed = Parse(swapped);
	CHECK(reparsed.ok());
	const auto after = Purple::Resolve(reparsed.settings, u"work"_q);

	// Still seven entries: emergency moved, it did not disappear.
	CHECK_EQ(after->lists.size(), size_t(7));
	CHECK(after->list(u"emergency"_q) != nullptr);
	CHECK_EQ(Purple::MatchList(
		reparsed.settings,
		*after,
		300,
		Purple::ChatKind::Private)->list, u"colleagues"_q);

	// And 200, which only emergency holds, still lands there.
	CHECK_EQ(Purple::MatchList(
		reparsed.settings,
		*after,
		200,
		Purple::ChatKind::Private)->list, u"emergency"_q);
}

void TestViewMembership() {
	Begin("view membership");

	const auto parsed = Parse(uR"(
[lists.team]
members = [ 10, 20 ]

[lists.people]
kinds = ["private"]

[presets.work]
list_order = [ { list = "people", show_mode = "always" } ]

[[presets.work.views]]
name   = "Focus"
pinned = [ 20, 10 ]
list_order = [
  { list = "team",   show_mode = "never" },
  { list = "people", show_mode = "always" },
]
)"_q);
	CHECK(parsed.ok());
	const auto work = Purple::Resolve(parsed.settings, u"work"_q);
	CHECK(work.has_value());
	CHECK_EQ(int(work->views.size()), 1);

	const auto &view = work->views[0];
	CHECK_EQ(view.name, u"Focus"_q);
	CHECK_EQ(view.pinned, (std::vector<Purple::PeerIdValue>{ 20, 10 }));

	// The first entry claims the team ids and drops them; everyone else who is
	// a DM is on the tab. A kind nothing names is off it.
	CHECK(!Purple::ViewHolds(
		parsed.settings,
		*work,
		view,
		10,
		Purple::ChatKind::Private));
	CHECK(Purple::ViewHolds(
		parsed.settings,
		*work,
		view,
		30,
		Purple::ChatKind::Private));
	CHECK(!Purple::ViewHolds(
		parsed.settings,
		*work,
		view,
		30,
		Purple::ChatKind::Bot));

	// A view selects membership; it never changes what a chat may do. Both
	// those team ids are still shown and still notifying on the main view.
	const auto visible = Purple::Visible(
		parsed.settings,
		*work,
		10,
		Purple::ChatKind::Private);
	CHECK(visible.show != Purple::ShowMode::Never);
	CHECK(visible.notify);

	// And the cache carries the whole thing, pins included.
	const auto cached = Purple::FromCache(
		Purple::ToCache(*work, parsed.settings));
	CHECK(cached.has_value());
	CHECK_EQ(int(cached->views.size()), 1);
	CHECK_EQ(cached->views[0].name, u"Focus"_q);
	CHECK_EQ(cached->views[0].pinned,
		(std::vector<Purple::PeerIdValue>{ 20, 10 }));
	CHECK(!Purple::ViewHolds(
		parsed.settings,
		*cached,
		cached->views[0],
		10,
		Purple::ChatKind::Private));
}

void TestMentionGate() {
	Begin("mention gate");

	const auto parsed = Parse(Presets());
	const auto work = Purple::Resolve(parsed.settings, u"work"_q);
	const auto strict = Purple::Resolve(parsed.settings, u"strict"_q);

	// A visible group is gated when its entry asks for it.
	const auto group = Purple::Visible(
		parsed.settings,
		*work,
		999,
		Purple::ChatKind::Group);
	CHECK(group.show != Purple::ShowMode::Never);
	CHECK_EQ(Mode(group.show), Mode(Purple::ShowMode::Mention));

	// Channels and DMs never are, whatever the entry says.
	CHECK(Purple::Visible(
		parsed.settings,
		*work,
		999,
		Purple::ChatKind::Private).show
		!= Purple::ShowMode::Mention);
	CHECK(Purple::Visible(
		parsed.settings,
		*work,
		100,
		Purple::ChatKind::Channel).show
		!= Purple::ShowMode::Mention);

	// The gate is per entry, so strict can leave colleagues ungated while
	// gating everything the "groups" entry sweeps up.
	CHECK(Purple::Visible(
		parsed.settings,
		*strict,
		400,
		Purple::ChatKind::Group).show
		!= Purple::ShowMode::Mention);
	CHECK_EQ(Mode(Purple::Visible(
		parsed.settings,
		*strict,
		999,
		Purple::ChatKind::Group).show),
		Mode(Purple::ShowMode::Mention));

	// A chat nothing claims is hidden whether or not anyone mentioned us in it.
	const auto lockdown = Purple::Resolve(parsed.settings, u"lockdown"_q);
	const auto hidden = Purple::Visible(
		parsed.settings,
		*lockdown,
		999,
		Purple::ChatKind::Group);
	CHECK_EQ(Mode(hidden.show), Mode(Purple::ShowMode::Never));
	CHECK(hidden.show != Purple::ShowMode::Mention);
}

void TestPeek() {
	Begin("peek");

	const auto parsed = Parse(Presets());
	auto work = *Purple::Resolve(parsed.settings, u"work"_q);

	// What work does without a peek: channels are gone, DMs are silent, groups
	// wait for a mention.
	const auto channel = [&] {
		return Purple::Visible(
			parsed.settings,
			work,
			999,
			Purple::ChatKind::Channel);
	};
	const auto priv = [&] {
		return Purple::Visible(
			parsed.settings,
			work,
			999,
			Purple::ChatKind::Private);
	};
	const auto group = [&] {
		return Purple::Visible(
			parsed.settings,
			work,
			999,
			Purple::ChatKind::Group);
	};
	CHECK_EQ(Mode(channel().show), Mode(Purple::ShowMode::Never));
	CHECK(!priv().notify);
	CHECK_EQ(Mode(group().show), Mode(Purple::ShowMode::Mention));

	// A peek reveals everything the preset hides and lifts the mention gate,
	// and deliberately leaves the silencing alone: it is a look at the chat
	// list, not two minutes of notifications for chats already on the screen.
	work.peeking = true;
	CHECK(channel().show != Purple::ShowMode::Never);

	// Revealed and still silent, which is the rule stated as plainly as it can
	// be: a peek changes what you can see and nothing about what may interrupt.
	CHECK(!channel().notify);
	CHECK(group().show != Purple::ShowMode::Never);
	CHECK(group().show != Purple::ShowMode::Mention);
	CHECK(priv().show != Purple::ShowMode::Never);
	CHECK(!priv().notify);

	// It never reaches the cache, so a resolution restored from state.toml
	// cannot come back still revealed with nothing left to end it.
	const auto restored = Purple::FromCache(
		Purple::ToCache(work, parsed.settings));
	CHECK(restored.has_value());
	CHECK(!restored->peeking);
	CHECK_EQ(Mode(restored->list(u"channels"_q)->show),
		Mode(Purple::ShowMode::Never));

	// The deadline is what expires a peek that outlived the app.
	auto state = Purple::State();
	state.peekActive = true;
	state.peekDeadlineUnix = 2000;
	CHECK(Purple::PeekLive(state, 1999));
	CHECK(!Purple::PeekLive(state, 2000));
	CHECK(!Purple::PeekLive(state, 5000));

	// No deadline is auto_off = "off": it runs until it is turned off by hand.
	state.peekDeadlineUnix = 0;
	CHECK(Purple::PeekLive(state, 5000));

	state.peekActive = false;
	CHECK(!Purple::PeekLive(state, 0));
}

void TestPeekLengths() {
	Begin("peek lengths");

	// Nothing said: one length governs both gestures, which is what the file
	// meant before either of the newer keys existed.
	const auto silent = Parse(u"[presets.work]\nlist_order = []\n"_q);
	CHECK_EQ(silent.settings.peek.autoOffSeconds, 120);
	CHECK(!silent.settings.peek.tapSeconds.has_value());
	CHECK(!silent.settings.peek.hotkeyLengthSeconds.has_value());
	CHECK_EQ(Purple::PeekTapSeconds(silent.settings), 120);
	CHECK_EQ(Purple::PeekHotkeySeconds(silent.settings), 120);

	// `hotkey' is still the key SEQUENCE, and `hotkey_length' is how long the
	// peek it starts lasts - two keys because they are two things, and the
	// older of them keeps the name it was documented under.
	const auto both = Parse(uR"(
[peek]
hotkey        = "Ctrl+Alt+K"
auto_off      = "90s"
tap           = "5m"
hotkey_length = "30s"
)"_q);
	CHECK(both.ok());
	CHECK_EQ(both.settings.peek.hotkey, u"Ctrl+Alt+K"_q);
	CHECK_EQ(both.settings.peek.autoOffSeconds, 90);
	CHECK_EQ(Purple::PeekTapSeconds(both.settings), 300);
	CHECK_EQ(Purple::PeekHotkeySeconds(both.settings), 30);

	// Each falls back on its own, so a file may say one and mean `auto_off'
	// by the other.
	const auto tapOnly = Parse(u"[peek]\nauto_off = \"3m\"\ntap = \"10m\"\n"_q);
	CHECK_EQ(Purple::PeekTapSeconds(tapOnly.settings), 600);
	CHECK_EQ(Purple::PeekHotkeySeconds(tapOnly.settings), 180);

	// "off" is a length of its own - a peek with no clock on it - and not an
	// absent key falling back to `auto_off'.
	const auto off = Parse(u"[peek]\nauto_off = \"3m\"\ntap = \"off\"\n"_q);
	CHECK(off.settings.peek.tapSeconds.has_value());
	CHECK_EQ(Purple::PeekTapSeconds(off.settings), 0);
	CHECK_EQ(Purple::PeekHotkeySeconds(off.settings), 180);

	// A spelling the parser cannot read warns and leaves the key unset, so it
	// falls back to what the file already says about peek lengths rather than
	// to a number written down nowhere.
	const auto broken = Parse(
		u"[peek]\nauto_off = \"3m\"\ntap = \"soon\"\nhotkey_length = \"?\"\n"_q);
	CHECK(WarnsAbout(broken, u"peek: 'tap' should look like"_q));
	CHECK(WarnsAbout(broken, u"peek: 'hotkey_length' should look like"_q));
	CHECK(!broken.settings.peek.tapSeconds.has_value());
	CHECK_EQ(Purple::PeekTapSeconds(broken.settings), 180);
	CHECK_EQ(Purple::PeekHotkeySeconds(broken.settings), 180);

	// A phone taps for its own length. `tap_mobile' is read like the rest, and
	// the device-aware reader is the only one that looks at it.
	const auto phone = Device(u"pixel-1"_q, u"android"_q, u"mobile"_q);
	const auto laptop = Device(u"mac-3f9a"_q, u"macos"_q, u"desktop"_q);
	const auto mobile = Parse(uR"(
[peek]
auto_off   = "90s"
tap        = "10m"
tap_mobile = "2m"
)"_q);
	CHECK(mobile.ok());
	CHECK_EQ(mobile.settings.peek.tapMobileSeconds.value_or(-1), 120);
	CHECK_EQ(Purple::PeekTapSeconds(mobile.settings, phone), 120);

	// The desktop keys go on meaning what they meant, and a client that did not
	// say what it is gets the same answer the one-argument reader gives.
	CHECK_EQ(Purple::PeekTapSeconds(mobile.settings, laptop), 600);
	CHECK_EQ(
		Purple::PeekTapSeconds(mobile.settings, Purple::DeviceIdentity()),
		600);
	CHECK_EQ(Purple::PeekTapSeconds(mobile.settings), 600);

	// Class is compared the way a ruleset's is: case ignored.
	CHECK_EQ(
		Purple::PeekTapSeconds(
			mobile.settings,
			Device(QString(), u"ios"_q, u"Mobile"_q)),
		120);

	// A phone whose file says nothing about it taps for five minutes, NOT for
	// `tap' or `auto_off': those were written at a keyboard, and a phone has no
	// file of its own to correct them in.
	CHECK_EQ(Purple::PeekTapSeconds(tapOnly.settings, phone), 300);
	CHECK_EQ(Purple::PeekTapSeconds(tapOnly.settings, laptop), 600);
	CHECK_EQ(Purple::PeekTapSeconds(silent.settings, phone), 300);
	CHECK_EQ(
		Purple::PeekTapSeconds(silent.settings, phone),
		Purple::kPeekTapMobileDefaultSeconds);

	// "off" is a length a phone may ask for, the same as anywhere else.
	const auto mobileOff = Parse(
		u"[peek]\nauto_off = \"3m\"\ntap_mobile = \"off\"\n"_q);
	CHECK(mobileOff.settings.peek.tapMobileSeconds.has_value());
	CHECK_EQ(Purple::PeekTapSeconds(mobileOff.settings, phone), 0);
	CHECK_EQ(Purple::PeekTapSeconds(mobileOff.settings, laptop), 180);

	// A spelling it cannot read warns, leaves the key unset, and the phone
	// lands on the five minutes rather than on the desktop's number.
	const auto mobileBroken = Parse(
		u"[peek]\nauto_off = \"3m\"\ntap = \"10m\"\ntap_mobile = \"soon\"\n"_q);
	CHECK(WarnsAbout(mobileBroken, u"peek: 'tap_mobile' should look like"_q));
	CHECK(WarnsAbout(mobileBroken, u"falling back to five minutes"_q));
	CHECK(!mobileBroken.settings.peek.tapMobileSeconds.has_value());
	CHECK_EQ(Purple::PeekTapSeconds(mobileBroken.settings, phone), 300);
	CHECK_EQ(Purple::PeekTapSeconds(mobileBroken.settings, laptop), 600);

	// And the older warnings still name `auto_off', which is still where those
	// two keys fall back to.
	CHECK(WarnsAbout(broken, u"'tap' should look like \"5m\", \"90s\" or "
		"\"off\", falling back to 'auto_off'."_q));

	// The detents, which both apps must draw from here: the chips a sheet
	// offers and the stops a dial snaps to are the same seven lengths.
	const auto &detents = Purple::PeekDetentsSeconds();
	CHECK_EQ(detents.size(), size_t(7));
	CHECK_EQ(detents.front(), 60);
	CHECK_EQ(detents.back(), 3600);
	CHECK_EQ(Purple::PeekDetentIndex(60), 0);
	CHECK_EQ(Purple::PeekDetentIndex(300), 2);
	CHECK_EQ(Purple::PeekDetentIndex(3600), 6);

	// Zero is "until I stop", one position past the last detent, so a dial is
	// one continuous track.
	CHECK_EQ(Purple::PeekDetentIndex(0), 7);
	CHECK_EQ(Purple::PeekDetentIndex(-5), 7);
	CHECK_EQ(Purple::PeekDetentSecondsAt(7), 0);
	CHECK_EQ(Purple::PeekDetentSecondsAt(-1), 0);
	CHECK_EQ(Purple::PeekDetentSecondsAt(99), 0);
	CHECK_EQ(Purple::PeekDetentSecondsAt(0), 60);
	CHECK_EQ(Purple::PeekDetentSecondsAt(6), 3600);

	// A length between two detents reads as the nearer one, and a tie reads as
	// the shorter: rounding a peek up would reveal more than was asked for.
	CHECK_EQ(Purple::PeekDetentIndex(100), 1);
	CHECK_EQ(Purple::PeekDetentIndex(90), 0);
	CHECK_EQ(Purple::PeekDetentIndex(210), 1);
	CHECK_EQ(Purple::PeekDetentIndex(200), 1);

	// Past the last detent is still the last detent. Only zero means "until I
	// stop", so a file asking for two hours has asked for a peek that ends.
	CHECK_EQ(Purple::PeekDetentIndex(7200), 6);

	// Every detent is its own index, both ways round.
	for (auto i = 0; i != int(detents.size()); ++i) {
		CHECK_EQ(Purple::PeekDetentIndex(Purple::PeekDetentSecondsAt(i)), i);
	}
}

void TestPeekControls() {
	Begin("global peek controls");
	const auto desktop = Device(u"desktop"_q, u"macos"_q, u"desktop"_q);
	const auto mobile = Device(u"phone"_q, u"android"_q, u" Mobile "_q);
	const auto absent = Parse(QString());
	CHECK(absent.ok());
	CHECK(Purple::PeekExitHiddenChats(absent.settings));
	CHECK(!absent.settings.peek.startDelaySeconds.has_value());
	CHECK_EQ(Purple::PeekStartDelaySeconds(absent.settings, desktop), 0);
	CHECK_EQ(Purple::PeekStartDelaySeconds(absent.settings, mobile), 10);
	CHECK_EQ(Purple::PeekStartDelaySeconds(absent.settings, Purple::DeviceIdentity()), 0);
	const auto explicitZero = Parse(u"[peek]\nstart_delay_seconds = 0\nexit_hidden_chats_p = false\n"_q);
	CHECK(explicitZero.ok());
	CHECK(explicitZero.warnings.empty());
	CHECK(!Purple::PeekExitHiddenChats(explicitZero.settings));
	CHECK_EQ(Purple::PeekStartDelaySeconds(explicitZero.settings, desktop), 0);
	CHECK_EQ(Purple::PeekStartDelaySeconds(explicitZero.settings, mobile), 0);
	const auto shared = Parse(u"[peek]\nstart_delay_seconds = 17\n[presets.work]\nlist_order = []\n[presets.other]\nlist_order = []\n"_q);
	CHECK(shared.ok());
	CHECK_EQ(Purple::PeekStartDelaySeconds(shared.settings, desktop), 17);
	CHECK_EQ(Purple::PeekStartDelaySeconds(shared.settings, mobile), 17);
	CHECK(Purple::Resolve(shared.settings, u"work"_q).has_value());
	CHECK(Purple::Resolve(shared.settings, u"other"_q).has_value());
	const auto perPreset = Parse(u"[presets.work]\nlist_order = []\nstart_delay_seconds = 90\nexit_hidden_chats_p = false\n"_q);
	CHECK(perPreset.ok());
	CHECK(Purple::PeekExitHiddenChats(perPreset.settings));
	CHECK_EQ(Purple::PeekStartDelaySeconds(perPreset.settings, mobile), 10);
	const auto badFlag = Parse(u"[peek]\nexit_hidden_chats_p = 0\n"_q);
	CHECK(badFlag.ok());
	CHECK(!badFlag.warnings.empty());
	CHECK(Purple::PeekExitHiddenChats(badFlag.settings));
	for (const auto value : { u"-1"_q, u"1.5"_q, u"true"_q, u"\"10\""_q,
		u"2147483648"_q, u"[10]"_q }) {
		const auto invalid = Parse(u"[peek]\nstart_delay_seconds = %1\n"_q.arg(value));
		CHECK(invalid.ok());
		CHECK(!invalid.warnings.empty());
		CHECK(!invalid.settings.peek.startDelaySeconds.has_value());
		CHECK_EQ(Purple::PeekStartDelaySeconds(invalid.settings, mobile), 10);
	}
	const auto text = u"# keep header\n[peek]\nstart_delay_seconds   =   12   # keep note\nunknown_key = [1, 2]\n[future]\nvalue = 'preserve'\n"_q;
	const auto changed = Purple::SetPeekStartDelay(text, u"test.toml"_q, 0);
	CHECK(changed.ok());
	CHECK(changed.changed);
	CHECK_EQ(changed.text, QString(text).replace(u"=   12"_q, u"=   0"_q));
	CHECK_EQ(Purple::PeekStartDelaySeconds(Parse(changed.text).settings, mobile), 0);
	const auto same = Purple::SetPeekStartDelay(changed.text, u"test.toml"_q, 0);
	CHECK(same.ok());
	CHECK(!same.changed);
	CHECK_EQ(same.text, changed.text);
	const auto negative = Purple::SetPeekStartDelay(text, u"test.toml"_q, -1);
	CHECK(!negative.ok());
	CHECK_EQ(negative.text, text);
	const auto invalid = Purple::SetPeekStartDelay(u"[peek\n"_q, u"test.toml"_q, 3);
	CHECK(!invalid.ok());
	CHECK_EQ(invalid.text, u"[peek\n"_q);
	const auto appended = Purple::SetPeekStartDelay(u"[future]\nx = 1\n"_q, u"test.toml"_q, 8);
	CHECK(appended.ok());
	CHECK(appended.text.startsWith(u"[future]\nx = 1\n"_q));
	CHECK_EQ(Purple::PeekStartDelaySeconds(Parse(appended.text).settings, mobile), 8);
	const auto inlineText = u"peek = { other = true }\n"_q;
	const auto inlineEdit = Purple::SetPeekStartDelay(inlineText, u"test.toml"_q, 8);
	CHECK(!inlineEdit.ok());
	CHECK_EQ(inlineEdit.text, inlineText);
	const auto flag = Purple::SetTableBool(text, u"test.toml"_q, u"peek"_q, u"exit_hidden_chats_p"_q, false);
	CHECK(flag.ok());
	CHECK(!Purple::PeekExitHiddenChats(Parse(flag.text).settings));
	CHECK(flag.text.contains(u"unknown_key = [1, 2]"_q));
}

void TestPeekReadyTimeout() {
	Begin("peek ready step timeout");
	const auto absent = Parse(QString());
	CHECK(!absent.settings.peek.readyTimeoutSeconds.has_value());
	CHECK_EQ(Purple::PeekReadyTimeoutSeconds(absent.settings), 600);
	const auto shared = Parse(u"[peek]\nready_timeout_seconds = 45\n"_q);
	CHECK(shared.ok());
	CHECK(shared.warnings.empty());
	CHECK_EQ(Purple::PeekReadyTimeoutSeconds(shared.settings), 45);
	const auto minimum = Parse(u"[peek]\nready_timeout_seconds = 10\n"_q);
	CHECK(minimum.warnings.empty());
	CHECK_EQ(Purple::PeekReadyTimeoutSeconds(minimum.settings), 10);
	// Too short to press anything is raised to the minimum, out loud.
	for (const auto value : { u"0"_q, u"9"_q }) {
		const auto low = Parse(u"[peek]\nready_timeout_seconds = %1\n"_q.arg(value));
		CHECK(low.ok());
		CHECK(!low.warnings.empty());
		CHECK_EQ(Purple::PeekReadyTimeoutSeconds(low.settings), 10);
	}
	for (const auto value : { u"-1"_q, u"1.5"_q, u"true"_q, u"\"600\""_q,
		u"2147483648"_q, u"[600]"_q }) {
		const auto invalid = Parse(u"[peek]\nready_timeout_seconds = %1\n"_q.arg(value));
		CHECK(invalid.ok());
		CHECK(!invalid.warnings.empty());
		CHECK(!invalid.settings.peek.readyTimeoutSeconds.has_value());
		CHECK_EQ(Purple::PeekReadyTimeoutSeconds(invalid.settings), 600);
	}
	// Per-preset keys are not read: the timeout is global, like the delay.
	const auto perPreset = Parse(u"[presets.work]\nlist_order = []\nready_timeout_seconds = 30\n"_q);
	CHECK_EQ(Purple::PeekReadyTimeoutSeconds(perPreset.settings), 600);

	const auto text = u"# keep header\n[peek]\nstart_delay_seconds = 12\nready_timeout_seconds   =   300   # keep note\nunknown_key = [1, 2]\n[future]\nvalue = 'preserve'\n"_q;
	const auto changed = Purple::SetPeekReadyTimeout(text, u"test.toml"_q, 60);
	CHECK(changed.ok());
	CHECK(changed.changed);
	CHECK_EQ(changed.text, QString(text).replace(u"=   300"_q, u"=   60"_q));
	CHECK_EQ(Purple::PeekReadyTimeoutSeconds(Parse(changed.text).settings), 60);
	CHECK_EQ(*Parse(changed.text).settings.peek.startDelaySeconds, 12);
	const auto same = Purple::SetPeekReadyTimeout(changed.text, u"test.toml"_q, 60);
	CHECK(same.ok());
	CHECK(!same.changed);
	CHECK_EQ(same.text, changed.text);
	for (const auto value : { 9, 0, -1 }) {
		const auto low = Purple::SetPeekReadyTimeout(text, u"test.toml"_q, value);
		CHECK(!low.ok());
		CHECK_EQ(low.text, text);
	}
	const auto added = Purple::SetPeekReadyTimeout(u"[peek]\nexit_hidden_chats_p = true\n"_q, u"test.toml"_q, 900);
	CHECK(added.ok());
	CHECK(added.text.contains(u"exit_hidden_chats_p = true"_q));
	CHECK_EQ(Purple::PeekReadyTimeoutSeconds(Parse(added.text).settings), 900);
	const auto appended = Purple::SetPeekReadyTimeout(u"[future]\nx = 1\n"_q, u"test.toml"_q, 120);
	CHECK(appended.ok());
	CHECK(appended.text.startsWith(u"[future]\nx = 1\n"_q));
	CHECK_EQ(Purple::PeekReadyTimeoutSeconds(Parse(appended.text).settings), 120);
	const auto inlineText = u"peek = { other = true }\n"_q;
	const auto inlineEdit = Purple::SetPeekReadyTimeout(inlineText, u"test.toml"_q, 120);
	CHECK(!inlineEdit.ok());
	CHECK_EQ(inlineEdit.text, inlineText);
	const auto broken = Purple::SetPeekReadyTimeout(u"[peek\n"_q, u"test.toml"_q, 120);
	CHECK(!broken.ok());
	// The delay splice still writes only its own key.
	const auto delay = Purple::SetPeekStartDelay(text, u"test.toml"_q, 3);
	CHECK(delay.ok());
	CHECK(delay.text.contains(u"ready_timeout_seconds   =   300"_q));
}

void TestPeekLocks() {
	Begin("peek locks");

	const auto phone = Device(u"pixel-1"_q, u"android"_q, u"mobile"_q);
	const auto laptop = Device(u"mac-3f9a"_q, u"macos"_q, u"desktop"_q);
	const auto screen = Purple::LockKind::Screen;
	const auto app = Purple::LockKind::App;

	// A file that says nothing: the desktop ends a peek on either lock, and the
	// phone on neither. That is today's behaviour on the phone exactly, which
	// is the point of the mobile key defaulting to off.
	const auto silent = Parse(u"[presets.work]\nlist_order = []\n"_q);
	CHECK(silent.settings.peek.endOnScreenLock);
	CHECK(silent.settings.peek.endOnAppLock);
	CHECK(!silent.settings.peek.endOnAppLockMobile);
	CHECK(Purple::PeekEndsOnLock(silent.settings, laptop, screen));
	CHECK(Purple::PeekEndsOnLock(silent.settings, laptop, app));
	CHECK(!Purple::PeekEndsOnLock(silent.settings, phone, screen));
	CHECK(!Purple::PeekEndsOnLock(silent.settings, phone, app));

	// A client that did not say what it is answers as a desktop, like every
	// other device question in here.
	CHECK(Purple::PeekEndsOnLock(
		silent.settings,
		Purple::DeviceIdentity(),
		screen));

	// The keys, all three, read as written.
	const auto written = Parse(uR"(
[peek]
end_on_screen_lock_p     = false
end_on_app_lock_p        = false
end_on_app_lock_mobile_p = true
)"_q);
	CHECK(written.ok());
	CHECK(!Purple::PeekEndsOnLock(written.settings, laptop, screen));
	CHECK(!Purple::PeekEndsOnLock(written.settings, laptop, app));
	CHECK(Purple::PeekEndsOnLock(written.settings, phone, app));

	// A phone's SCREEN lock ends nothing whatever the file says, because there
	// is no key for it: a phone locks all day by itself.
	const auto everything = Parse(
		u"[peek]\nend_on_screen_lock_p = true\n"_q);
	CHECK(!Purple::PeekEndsOnLock(everything.settings, phone, screen));

	// Class is compared the way a ruleset's is: case ignored.
	CHECK(Purple::PeekEndsOnLock(
		written.settings,
		Device(QString(), u"ios"_q, u"Mobile"_q),
		app));

	// Something that is not a boolean warns and leaves the default standing,
	// rather than being read as a number the way toml++ would.
	const auto broken = Parse(u"[peek]\nend_on_app_lock_p = 0\n"_q);
	CHECK(WarnsAbout(broken, u"peek: 'end_on_app_lock_p' should be true or "
		"false"_q));
	CHECK(broken.settings.peek.endOnAppLock);

	// Ending one: the ordinary stop path, with the reason left in state for
	// whatever comes back to the screen afterwards.
	const auto now = int64(1788000000);
	auto state = Purple::State();
	CHECK(Purple::StartPeek(state, now, 300));
	CHECK(Purple::EndPeekForLock(state, now, silent.settings, laptop, screen));
	CHECK(!state.peekActive);
	CHECK_EQ(state.peekDeadlineUnix, int64(0));
	CHECK(state.peekEnded == Purple::PeekEnd::ScreenLock);

	// And it says so in the file, so the app that reads the state back knows
	// what to say.
	const auto reloaded = Purple::ParseState(
		Purple::SerializeState(state),
		Path());
	CHECK(reloaded.peekEnded == Purple::PeekEnd::ScreenLock);
	CHECK_EQ(Purple::PeekEndName(reloaded.peekEnded), u"screen_lock"_q);

	// The next peek answers it. Left standing, the word would be read as the
	// reason THIS peek ended the moment it runs out.
	CHECK(Purple::StartPeek(state, now, 300));
	CHECK(state.peekEnded == Purple::PeekEnd::None);
	CHECK(Purple::PeekEndName(state.peekEnded).isEmpty());

	// The app lock is the other kind, and it is the phone's default that keeps
	// the phone where it was: the same lock, the same call, nothing moved.
	CHECK(Purple::EndPeekForLock(state, now, silent.settings, laptop, app));
	CHECK(state.peekEnded == Purple::PeekEnd::AppLock);
	CHECK(Purple::StartPeek(state, now, 300));
	CHECK(!Purple::EndPeekForLock(state, now, silent.settings, phone, app));
	CHECK(!Purple::EndPeekForLock(state, now, silent.settings, phone, screen));
	CHECK(Purple::PeekLive(state, now));
	CHECK(state.peekEnded == Purple::PeekEnd::None);

	// A peek the file says nothing should end is left running, and so is one
	// that has already run out - nothing to end, and a lock is not what ended
	// it.
	CHECK(!Purple::EndPeekForLock(state, now, written.settings, laptop, app));
	CHECK(Purple::PeekLive(state, now));
	CHECK(!Purple::EndPeekForLock(
		state,
		now + 300,
		silent.settings,
		laptop,
		screen));
	CHECK(state.peekEnded == Purple::PeekEnd::None);

	// Turning one off by hand is Manual, which is what every gesture that
	// reaches StopPeek() is.
	Purple::StopPeek(state);
	CHECK(state.peekEnded == Purple::PeekEnd::Manual);
	CHECK_EQ(Purple::PeekEndName(state.peekEnded), u"manual"_q);

	// A word the file does not know reads as nothing at all, which is what an
	// older state.toml with no such key says too.
	CHECK(Purple::PeekEndFromName(u"whenever"_q) == Purple::PeekEnd::None);
	CHECK(Purple::PeekEndFromName(QString()) == Purple::PeekEnd::None);
	CHECK(Purple::PeekEndFromName(u"app_lock"_q) == Purple::PeekEnd::AppLock);
}

void TestAccountPeeks() {
	const auto first = u"0-101"_q;
	const auto second = u"0-202"_q;
	const auto testServer = u"1-101"_q;
	auto state = Purple::State();
	CHECK(Purple::StartPeek(state, 1000, 300));
	CHECK(!Purple::PeekLive(Purple::AccountPeekState(state, first), 1000));
	auto a = Purple::AccountPeekState(state, first);
	CHECK(Purple::StartPeek(a, 1000, 120));
	Purple::SaveAccountPeek(state, first, a);
	CHECK(!state.peekActive);
	CHECK(Purple::PeekLive(Purple::AccountPeekState(state, first), 1000));
	CHECK(!Purple::PeekLive(Purple::AccountPeekState(state, second), 1000));
	CHECK(!Purple::PeekLive(Purple::AccountPeekState(state, testServer), 1000));
	auto b = Purple::AccountPeekState(state, second);
	CHECK(Purple::StartPeek(b, 1010, 0));
	Purple::SaveAccountPeek(state, second, b);
	CHECK(Purple::ExtendPeek(a, 1020, 60, Purple::kPeekExtendCapSeconds));
	Purple::SaveAccountPeek(state, first, a);
	auto restored = Purple::ParseState(Purple::SerializeState(state), u"test"_q);
	CHECK(restored.accountPeeks == state.accountPeeks);
	CHECK(Purple::PeekLeftSeconds(Purple::AccountPeekState(restored, first), 1020) == 160);
	CHECK(Purple::PeekUntilStopped(Purple::AccountPeekState(restored, second)));
	Purple::StopPeek(a, Purple::PeekEnd::AppLock);
	Purple::SaveAccountPeek(restored, first, a);
	CHECK(!Purple::PeekLive(Purple::AccountPeekState(restored, first), 1020));
	CHECK(Purple::PeekLive(Purple::AccountPeekState(restored, second), 999999));
	CHECK(Purple::AccountPeekState(restored, first).peekEnded == Purple::PeekEnd::AppLock);
	CHECK(Purple::AccountPeekState(restored, second).peekEnded == Purple::PeekEnd::None);
	Purple::SaveAccountPeek(restored, u"invalid"_q, b);
	CHECK(restored.accountPeeks.size() == 2);
	auto expired = Purple::AccountPeekState(state, first);
	CHECK(!Purple::PeekLive(expired, 1180));
	CHECK(Purple::PeekLive(Purple::AccountPeekState(state, second), 1180));
	const auto invalid = Purple::ParseState(u"[[account_peeks]]\naccount = \"0-101\"\n"
		"active = true\ndeadline_unix = \"invalid\"\n"_q, u"test"_q);
	CHECK(invalid.accountPeeks.empty());
	CHECK(!Purple::PeekLive(Purple::AccountPeekState(invalid, first), 1000));
}

void TestPeekState() {
	Begin("peek state");

	auto state = Purple::State();
	const auto now = int64(1788000000);
	CHECK_EQ(Purple::PeekLeftSeconds(state, now), 0);
	CHECK(!Purple::PeekUntilStopped(state));

	// A peek with a length: the deadline is what ends it, including one that
	// outlived the app.
	CHECK(Purple::StartPeek(state, now, 300));
	CHECK(state.peekActive);
	CHECK_EQ(state.peekDeadlineUnix, now + 300);
	CHECK_EQ(Purple::PeekLeftSeconds(state, now), 300);
	CHECK_EQ(Purple::PeekLeftSeconds(state, now + 299), 1);
	CHECK_EQ(Purple::PeekLeftSeconds(state, now + 300), 0);
	CHECK(!Purple::PeekLive(state, now + 300));
	CHECK(!Purple::PeekUntilStopped(state));

	// Starting the same peek in the same second changes nothing, so a caller
	// that writes on a change does not write.
	CHECK(!Purple::StartPeek(state, now, 300));
	CHECK(Purple::StartPeek(state, now + 1, 300));

	// A length of zero is a peek with no clock on it. PeekLeftSeconds says
	// zero for that too, which is why the second question exists.
	CHECK(Purple::StartPeek(state, now, 0));
	CHECK_EQ(state.peekDeadlineUnix, int64(0));
	CHECK(Purple::PeekLive(state, now + 999999));
	CHECK_EQ(Purple::PeekLeftSeconds(state, now), 0);
	CHECK(Purple::PeekUntilStopped(state));
	CHECK(!Purple::StartPeek(state, now, 0));

	// There is nothing to add to a peek that already has no end.
	CHECK(!Purple::ExtendPeek(state, now, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, int64(0));

	Purple::StopPeek(state);
	CHECK(!state.peekActive);
	CHECK_EQ(state.peekDeadlineUnix, int64(0));
	CHECK(!Purple::PeekLive(state, now));
	CHECK(!Purple::PeekUntilStopped(state));

	// Extending measures from the deadline the peek already has, not from now:
	// pressing "+5 min" twice quickly means ten minutes, not five and a bit.
	CHECK(Purple::StartPeek(state, now, 300));
	CHECK(Purple::ExtendPeek(state, now + 60, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 600);
	CHECK_EQ(Purple::PeekLeftSeconds(state, now + 60), 540);

	// The remaining time is capped from now, whatever the sum comes to.
	CHECK(Purple::ExtendPeek(state, now + 60, 7200, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 60 + 3600);
	CHECK_EQ(Purple::PeekLeftSeconds(state, now + 60), 3600);

	// And once it is capped the button does nothing rather than quietly
	// shortening the peek it was pressed to lengthen.
	CHECK(!Purple::ExtendPeek(state, now + 60, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 60 + 3600);

	// The cap moves with the clock, so a minute later there is a minute's
	// worth of room again.
	CHECK(Purple::ExtendPeek(state, now + 600, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 60 + 3600 + 300);

	// A peek STARTED at the cap is what the cap was written for and what it
	// used to miss. Its deadline stands still while `now' walks towards it, so
	// it reads as a second or two short of `now + cap' for as long as it runs -
	// the old clamp always found that room, and every press answered "extended
	// to 60:00 left" while the peek ran on for ever.
	CHECK(Purple::StartPeek(state, now, 3600));
	CHECK(!Purple::ExtendPeek(state, now, 300, 3600));
	CHECK(!Purple::ExtendPeek(state, now + 1, 300, 3600));
	CHECK(!Purple::ExtendPeek(state, now + 5, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 3600);

	// A second under the cap is still as long as a peek gets.
	CHECK(Purple::StartPeek(state, now, 3599));
	CHECK(!Purple::ExtendPeek(state, now, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 3599);

	// The boundary in between: half a minute of room is the last thing that
	// counts as being at the cap, and one second more is a press that buys
	// something - all of the room there is, which is what the clamp is for.
	CHECK(Purple::StartPeek(state, now, 3600 - Purple::kPeekAtCapSlackSeconds));
	CHECK(!Purple::ExtendPeek(state, now, 300, 3600));
	CHECK(Purple::StartPeek(state, now, 3600 - Purple::kPeekAtCapSlackSeconds - 1));
	CHECK(Purple::ExtendPeek(state, now, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 3600);

	// An ordinary peek is untouched by any of that: nowhere near the cap, so
	// the whole extension lands.
	CHECK(Purple::StartPeek(state, now, 300));
	CHECK(Purple::ExtendPeek(state, now, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 600);

	// A cap of zero or less is no cap at all.
	CHECK(Purple::StartPeek(state, now, 300));
	CHECK(Purple::ExtendPeek(state, now, 7200, 0));
	CHECK_EQ(state.peekDeadlineUnix, now + 7500);

	// Nothing to extend: no peek, an expired one, or nothing to add.
	CHECK(!Purple::ExtendPeek(state, now, 0, 3600));
	CHECK(!Purple::ExtendPeek(state, now, -60, 3600));
	Purple::StopPeek(state);
	CHECK(!Purple::ExtendPeek(state, now, 300, 3600));

	CHECK(Purple::StartPeek(state, now, 60));
	CHECK(!Purple::ExtendPeek(state, now + 60, 300, 3600));
	CHECK_EQ(state.peekDeadlineUnix, now + 60);

	// Starting one again is how an expired peek comes back, not extending it.
	CHECK(Purple::StartPeek(state, now + 60, 60));
	CHECK_EQ(Purple::PeekLeftSeconds(state, now + 60), 60);

	// The cap the callers pass unless they have a reason not to.
	CHECK_EQ(Purple::kPeekExtendCapSeconds, 3600);
}

void TestNamedExplicitly() {
	Begin("named explicitly");

	const auto parsed = Parse(uR"(
[lists.close_people]
members = [ 111, 222 ]

[lists.everyone]
kinds = ["private"]

[lists.banned]
members = [ 333 ]

[presets.work]
list_order = [
  { list = "close_people" },
  { list = "banned", show_mode = "never" },
  { list = "everyone" },
]

[[presets.work.views]]
name       = "P0"
list_order = [ { list = "close_people" } ]

[presets.plain]
list_order = [ { list = "everyone" } ]
)"_q);
	CHECK(parsed.ok());
	const auto work = Purple::Resolve(parsed.settings, u"work"_q);
	const auto plain = Purple::Resolve(parsed.settings, u"plain"_q);
	CHECK(work.has_value() && plain.has_value());

	const auto named = [&](const std::optional<Purple::Resolved> &resolved,
			Purple::PeerIdValue id) {
		return Purple::NamedExplicitly(parsed.settings, *resolved, id);
	};

	// Written into a list's members, and that list is ordered: yes.
	CHECK(named(work, 111));
	CHECK(named(work, 222));

	// The whole point of the predicate. 999 is a private chat, so
	// { list = "everyone" } matches it and it is very much in the view - but
	// nobody wrote it down, so it is not grounds for keeping an empty chat in
	// the chat list. Getting this wrong drags in every contact with no
	// conversation.
	CHECK(!named(work, 999));

	// Named in order to be hidden is not a request for it to be anywhere.
	CHECK(!named(work, 333));

	// A view counts, which is the case that motivated all of this: the main
	// order may gate the chat while a tab holds it unconditionally.
	const auto viewOnly = Parse(uR"(
[lists.close_people]
members = [ 111 ]

[presets.work]
list_order = []

[[presets.work.views]]
name       = "P0"
list_order = [ { list = "close_people" } ]
)"_q);
	CHECK(viewOnly.ok());
	const auto held = Purple::Resolve(viewOnly.settings, u"work"_q);
	CHECK(held.has_value());
	CHECK(Purple::NamedExplicitly(viewOnly.settings, *held, 111));

	// A preset that does not order the list gets nothing from it, even though
	// the list is right there in the file.
	CHECK(!named(plain, 111));

	// Normal is a bypass, and must not be keeping anything anywhere.
	const auto normal = Purple::Resolve(parsed.settings, Purple::NormalPreset());
	CHECK(normal.has_value());
	CHECK(!Purple::NamedExplicitly(parsed.settings, *normal, 111));

	// An id of zero is "we could not work out what this peer is", never a match.
	CHECK(!named(work, 0));
}

void TestPresetHotkeys() {
	Begin("preset hotkeys");

	const auto parsed = Parse(uR"(
[lists.all]
kinds = ["private"]

[presets.work]
hotkey = "Ctrl+Shift+W"
list_order = [ { list = "all" } ]

[presets.deep]
hotkey = "Ctrl+Shift+G"
list_order = [ { list = "all" } ]
)"_q);
	CHECK(parsed.ok());
	CHECK(parsed.warnings.empty());
	CHECK_EQ(parsed.settings.preset(u"work"_q)->hotkey, u"Ctrl+Shift+W"_q);
	CHECK_EQ(parsed.settings.preset(u"deep"_q)->hotkey, u"Ctrl+Shift+G"_q);

	// No key is the normal case and says nothing.
	const auto silent = Parse(
		u"[lists.all]\nkinds = [\"private\"]\n"
		"[presets.work]\nlist_order = [ { list = \"all\" } ]\n"_q);
	CHECK(silent.ok());
	CHECK(silent.warnings.empty());
	CHECK(silent.settings.preset(u"work"_q)->hotkey.isEmpty());

	// Two presets on one key: Qt fires NEITHER action when a sequence is
	// ambiguous, so the second is dropped rather than left to break both.
	const auto clash = Parse(uR"(
[lists.all]
kinds = ["private"]

[presets.work]
hotkey = "Ctrl+Shift+W"
list_order = [ { list = "all" } ]

[presets.deep]
hotkey = "ctrl+shift+W"
list_order = [ { list = "all" } ]
)"_q);
	CHECK(clash.ok());
	CHECK_EQ(int(clash.warnings.size()), 1);
	CHECK_EQ(clash.settings.preset(u"work"_q)->hotkey, u"Ctrl+Shift+W"_q);
	CHECK(clash.settings.preset(u"deep"_q)->hotkey.isEmpty());

	// And against peek, which is claimed first because it is not a preset and
	// cannot be renamed out of the way.
	const auto peek = Parse(uR"(
[lists.all]
kinds = ["private"]

[peek]
hotkey = "Ctrl+Shift+Y"

[presets.work]
hotkey = "Ctrl+Shift+Y"
list_order = [ { list = "all" } ]
)"_q);
	CHECK(peek.ok());
	CHECK_EQ(int(peek.warnings.size()), 1);
	CHECK(peek.settings.preset(u"work"_q)->hotkey.isEmpty());
	CHECK_EQ(peek.settings.peek.hotkey, u"Ctrl+Shift+Y"_q);
}

void TestOverrides() {
	Begin("until overrides");

	CHECK_EQ(
		int(*Purple::ParseOverrideKind(u" NOTIFY "_q)),
		int(Purple::OverrideKind::Notify));
	CHECK(!Purple::ParseOverrideKind(u"maybe"_q).has_value());
	CHECK_EQ(
		Purple::OverrideKindName(Purple::OverrideKind::Hide),
		u"hide"_q);

	auto state = Purple::State();
	state.activePreset = u"work"_q;
	state.overrides = {
		{ 10, Purple::OverrideKind::Show, 2000, 200, u"work"_q },
		{ 11, Purple::OverrideKind::Hide, 1500, 300, u"work"_q },
		{ 12, Purple::OverrideKind::Notify, 3000, 400, u"deep"_q },
		{ 13, Purple::OverrideKind::Show, 500, 100, u"work"_q },
	};

	// Scoped to the preset it was made under. The one made in "deep" is
	// invisible from "work" even though it has not expired.
	CHECK(Purple::OverrideFor(state, 10, u"work"_q, 1000) != nullptr);
	CHECK(Purple::OverrideFor(state, 12, u"work"_q, 1000) == nullptr);
	CHECK(Purple::OverrideFor(state, 12, u"deep"_q, 1000) != nullptr);
	CHECK(Purple::OverrideFor(state, 12, u"DEEP"_q, 1000) != nullptr);

	// And already filtered for expiry, so a caller is one test rather than
	// three. Entry 13 ran out at 500.
	CHECK(Purple::OverrideFor(state, 13, u"work"_q, 1000) == nullptr);
	CHECK(Purple::OverrideFor(state, 13, u"work"_q, 400) != nullptr);

	// Nothing matches under Normal, which has no preset name at all.
	CHECK(Purple::OverrideFor(state, 10, QString(), 1000) == nullptr);

	CHECK_EQ(
		int(Purple::OverrideFor(state, 11, u"work"_q, 1000)->kind),
		int(Purple::OverrideKind::Hide));

	// The timer is armed for the earliest still outstanding under the running
	// preset - "deep"'s later one must not hold "work"'s timer open.
	CHECK_EQ(Purple::NextOverrideDeadline(state, u"work"_q), int64(500));
	CHECK_EQ(Purple::NextOverrideDeadline(state, u"deep"_q), int64(3000));
	CHECK_EQ(Purple::NextOverrideDeadline(state, QString()), int64(0));

	// Pruning reports whether anything went, so the caller knows if a rebuild
	// is owed rather than doing one every tick.
	CHECK(!Purple::PruneOverrides(state, 400));
	CHECK_EQ(int(state.overrides.size()), 4);
	CHECK(Purple::PruneOverrides(state, 1600));
	CHECK_EQ(int(state.overrides.size()), 2);
	CHECK(Purple::OverrideFor(state, 11, u"work"_q, 1000) == nullptr);
	CHECK(Purple::OverrideFor(state, 10, u"work"_q, 1000) != nullptr);

	// They survive the state.toml round trip, deadlines and all - the whole
	// reason the deadline is unix seconds rather than crl::time.
	const auto text = Purple::SerializeState(state);
	const auto back = Purple::ParseState(text, Path());
	CHECK_EQ(int(back.overrides.size()), 2);
	CHECK_EQ(back.overrides.front().peer, Purple::PeerIdValue(10));
	CHECK_EQ(back.overrides.front().untilUnix, int64(2000));
	CHECK_EQ(back.overrides.front().startedUnix, int64(200));
	CHECK_EQ(back.overrides.front().preset, u"work"_q);
	CHECK_EQ(
		int(back.overrides.back().kind),
		int(Purple::OverrideKind::Notify));

	// An ended Peek keeps an account record. Its table must not take ownership
	// of the timed overrides for the whole running preset.
	state.accountPeeks[u"0-101"_q] = { false, 0, Purple::PeekEnd::Manual };
	state.accountPeeks[u"0-202"_q] = { true, 1500, Purple::PeekEnd::None };
	const auto withPeeks = Purple::ParseState(Purple::SerializeState(state), Path());
	CHECK(withPeeks.accountPeeks == state.accountPeeks);
	CHECK_EQ(int(withPeeks.overrides.size()), 2);
	CHECK(Purple::OverrideFor(withPeeks, 10, u"work"_q, 1000) != nullptr);
	CHECK(Purple::OverrideFor(withPeeks, 10, u"work"_q, 2000) == nullptr);
	CHECK(Purple::OverrideFor(withPeeks, 12, u"deep"_q, 1000) != nullptr);


	// A state with none writes no key at all, so the common file stays quiet.
	auto empty = Purple::State();
	empty.activePreset = u"work"_q;
	CHECK(!Purple::SerializeState(empty).contains(u"overrides"_q));

	// An entry missing anything it needs is skipped rather than fought over,
	// like every other reader in that file.
	const auto broken = Purple::ParseState(uR"(
active_preset = "work"
overrides = [
  { peer = 1, kind = "show", started = 9, until = 99, preset = "work" },
  { peer = 0, kind = "show", started = 9, until = 99, preset = "work" },
  { peer = 2, kind = "nonsense", started = 9, until = 99, preset = "work" },
  { peer = 3, kind = "show", started = 9, preset = "work" },
]
)"_q, Path());
	CHECK_EQ(int(broken.overrides.size()), 1);
	CHECK_EQ(broken.overrides.front().peer, Purple::PeerIdValue(1));
}

// The people pinned in the search panel. They are one account's own, so the
// app-wide file never lends them out, while the switch beside them is inherited.
void TestSuggestionPins() {
	Begin("suggestion pins");

	const auto title = [](Purple::PeerIdValue id) {
		return (id == 7) ? u"Seven"_q : QString();
	};
	const auto silent = Parse(u"[suggestions]\nhide_invisible_p = false\n"_q);
	CHECK(silent.ok());
	CHECK(silent.settings.suggestions.pinned.empty());
	CHECK(silent.settings.suggestions.pinnedWhenOff);

	const auto read = Parse(
		u"[suggestions]\npinned = [7, 8, 7]\npinned_when_off_p = false\n"_q);
	CHECK(read.ok());
	CHECK(read.warnings.empty());
	CHECK_EQ(
		read.settings.suggestions.pinned,
		(std::vector<Purple::PeerIdValue>{ 7, 8 }));
	CHECK(!read.settings.suggestions.pinnedWhenOff);
	CHECK(WarnsAbout(
		Parse(u"[suggestions]\npinned = 7\n"_q),
		u"'pinned' should be an array"_q));

	// No file, no table, a table with other keys, and Windows line endings.
	for (const auto &before : {
			QString(),
			u"# mine"_q,
			u"version = 2\n[sync]\nsend_after_save_p = true\n"_q,
			u"[suggestions] # note\nhide_invisible_p = false # keep\n[peek]\n"_q,
			u"[peek]\r\nauto_off = \"60s\"\r\n"_q }) {
		const auto added = Purple::SetSuggestionPinned(
			before, Path(), { 7, 8 }, title);
		CHECK(added.ok());
		CHECK(added.changed);
		CHECK(added.text.contains(u"# Seven"_q));
		for (const auto &line : before.split('\n')) {
			CHECK(added.text.contains(line));
		}
		CHECK_EQ(added.text.count(u"[suggestions]"_q), 1);
		if (before.contains('\r')) {
			CHECK_EQ(added.text.count('\n'), added.text.count(u"\r\n"_q));
		}
		CHECK_EQ(
			Parse(added.text).settings.suggestions.pinned,
			(std::vector<Purple::PeerIdValue>{ 7, 8 }));
		CHECK(!Purple::SetSuggestionPinned(
			added.text, Path(), { 7, 8 }, title).changed);
		const auto moved = Purple::SetSuggestionPinned(
			added.text, Path(), { 8, 9, 7 }, title);
		CHECK_EQ(
			Parse(moved.text).settings.suggestions.pinned,
			(std::vector<Purple::PeerIdValue>{ 8, 9, 7 }));
		const auto cleared = Purple::SetSuggestionPinned(
			moved.text, Path(), {}, title);
		CHECK(cleared.ok());
		CHECK(Parse(cleared.text).settings.suggestions.pinned.empty());
	}
	CHECK(!Purple::SetSuggestionPinned(u"[peek]\n"_q, Path(), {}, title).changed);
	for (const auto &refusedText : {
			u"suggestions = { hide_invisible_p = false }\n"_q,
			u"suggestions.hide_invisible_p = false\n"_q,
			u"suggestions = 1\n"_q,
			u"[suggestions]\npinned = 7\n"_q,
			u"[suggestions\n"_q }) {
		const auto refused = Purple::SetSuggestionPinned(
			refusedText, Path(), { 7 }, title);
		CHECK(!refused.ok());
		CHECK(!refused.changed);
		CHECK_EQ(refused.text, refusedText);
	}

	const auto global = u"[suggestions]\npinned = [1, 2]\n"
		"pinned_when_off_p = false\nhide_invisible_p = false\n"_q;
	const auto other = Purple::LayerSettings(
		global, Path(), u"version = 2\n"_q, u"account.toml"_q);
	CHECK(other.effective.settings.suggestions.pinned.empty());
	CHECK(!other.effective.settings.suggestions.pinnedWhenOff);
	CHECK(!other.effective.settings.suggestions.hideInvisible);
	const auto own = Purple::LayerSettings(
		global,
		Path(),
		u"version = 2\n[suggestions]\npinned = [3]\npinned_when_off_p = true\n"_q,
		u"account.toml"_q);
	CHECK_EQ(
		own.effective.settings.suggestions.pinned,
		(std::vector<Purple::PeerIdValue>{ 3 }));
	CHECK(own.effective.settings.suggestions.pinnedWhenOff);
	CHECK(!own.effective.settings.suggestions.hideInvisible);
}

// The two keys added for the Android screens: one global, one per preset, both
// defaulting to true and both read in silence by a build that predates them.
void TestSuggestionsAndArchive() {
	Begin("suggestions and archive");

	const auto silent = Parse(uR"(
[lists.os]
members = [1]

[presets.work]
list_order = [ { list = "os" } ]
)"_q);
	CHECK(silent.ok());
	CHECK(silent.warnings.empty());
	CHECK(silent.settings.suggestions.hideInvisible);
	CHECK(!silent.settings.preset(u"work"_q)->hideArchive.has_value());
	CHECK(Purple::Resolve(silent.settings, u"work"_q)->hideArchive);

	const auto off = Parse(uR"(
[suggestions]
hide_invisible_p = false

[lists.os]
members = [1]

[presets.work]
hide_archive_p = false
list_order = [ { list = "os" } ]
)"_q);
	CHECK(off.ok());
	CHECK(off.warnings.empty());
	CHECK(!off.settings.suggestions.hideInvisible);
	CHECK_EQ(off.settings.preset(u"work"_q)->hideArchive.value_or(true), false);
	CHECK(!Purple::Resolve(off.settings, u"work"_q)->hideArchive);

	// Normal never asks - the consumer keys on whether a preset is filtering at
	// all - so it carries the default and nothing acts on it.
	CHECK(Purple::Resolve(off.settings, u"normal"_q)->hideArchive);

	// Anything that is not a boolean is a warning and the default, like every
	// other flag in the file.
	const auto wrong = Parse(uR"(
[suggestions]
hide_invisible_p = "yes"

[lists.os]
members = [1]

[presets.work]
hide_archive_p = "no"
list_order = [ { list = "os" } ]
)"_q);
	CHECK(wrong.ok());
	CHECK(wrong.settings.suggestions.hideInvisible);
	CHECK(WarnsAbout(wrong, u"'hide_invisible_p' should be true or false"_q));
	CHECK(WarnsAbout(wrong, u"'hide_archive_p' should be true or false"_q));
	CHECK(!wrong.settings.preset(u"work"_q)->hideArchive.has_value());
	CHECK(Purple::Resolve(wrong.settings, u"work"_q)->hideArchive);

	const auto notATable = Parse(u"suggestions = 1\n"_q);
	CHECK(notATable.ok());
	CHECK(notATable.settings.suggestions.hideInvisible);
	CHECK(WarnsAbout(notATable, u"'suggestions' should be a table"_q));

	// The archive flag rides in the resolved cache, so a settings.toml broken
	// mid-edit does not hand the archive back while the preset still runs.
	auto state = Purple::State();
	state.activePreset = u"work"_q;
	state.resolvedCache = Purple::ToCache(
		*Purple::Resolve(off.settings, u"work"_q),
		off.settings);
	const auto written = Purple::SerializeState(state);
	CHECK(written.contains(u"hide_archive = false"_q));
	const auto read = Purple::ParseState(written, u"state.toml"_q);
	CHECK(read.resolvedCache.valid());
	CHECK(!read.resolvedCache.hideArchive);
	CHECK(!Purple::FromCache(read.resolvedCache)->hideArchive);

	// A state.toml written before the key existed restores the default rather
	// than the false an absent boolean would otherwise read as.
	const auto older = Purple::ParseState(
		u"active_preset = \"work\"\n[resolved_cache]\npreset = \"work\"\n"
		"lists = [{ list = \"os\", notify = true }]\n"_q,
		u"state.toml"_q);
	CHECK(older.resolvedCache.valid());
	CHECK(older.resolvedCache.hideArchive);
	CHECK(Purple::FromCache(older.resolvedCache)->hideArchive);
}

// The preset's own say over the "add a story" button. It used to fall out of
// the stories policy and the lists, so under follow it vanished unless a list
// happened to name Saved Messages; it is one key of its own now, hidden unless
// the file asks otherwise.
void TestAddStoryButton() {
	Begin("add a story button");

	const auto silent = Parse(uR"(
[lists.os]
members = [1]

[presets.work]
list_order = [ { list = "os" } ]
)"_q);
	CHECK(silent.ok());
	CHECK(silent.warnings.empty());
	CHECK(!silent.settings.preset(u"work"_q)->hideAddStory.has_value());
	CHECK(Purple::Resolve(silent.settings, u"work"_q)->hideAddStory);

	const auto off = Parse(uR"(
[lists.os]
members = [1]

[presets.work]
hide_add_story_p = false
list_order = [ { list = "os" } ]
)"_q);
	CHECK(off.ok());
	CHECK(off.warnings.empty());
	CHECK_EQ(
		off.settings.preset(u"work"_q)->hideAddStory.value_or(true),
		false);
	CHECK(!Purple::Resolve(off.settings, u"work"_q)->hideAddStory);

	// The two flags are neighbours in the file and strangers to each other:
	// handing the archive back says nothing about the button, which is the
	// whole reason this key exists separately.
	const auto split = Parse(uR"(
[lists.os]
members = [1]

[presets.work]
hide_add_story_p = true
hide_archive_p = false
list_order = [ { list = "os" } ]
)"_q);
	CHECK(split.ok());
	CHECK(split.warnings.empty());
	CHECK_EQ(
		split.settings.preset(u"work"_q)->hideAddStory.value_or(false),
		true);
	CHECK(Purple::Resolve(split.settings, u"work"_q)->hideAddStory);
	CHECK(!Purple::Resolve(split.settings, u"work"_q)->hideArchive);

	// Normal never asks - the consumer keys on whether a preset is filtering at
	// all - so it carries the default and nothing acts on it.
	CHECK(Purple::Resolve(off.settings, u"normal"_q)->hideAddStory);

	// Anything that is not a boolean is a warning and the default, like every
	// other flag in the file.
	const auto wrong = Parse(uR"(
[lists.os]
members = [1]

[presets.work]
hide_add_story_p = "no"
list_order = [ { list = "os" } ]
)"_q);
	CHECK(wrong.ok());
	CHECK(WarnsAbout(wrong, u"'hide_add_story_p' should be true or false"_q));
	CHECK(!wrong.settings.preset(u"work"_q)->hideAddStory.has_value());
	CHECK(Purple::Resolve(wrong.settings, u"work"_q)->hideAddStory);

	// It rides in the resolved cache next to the archive flag, so a
	// settings.toml broken mid-edit does not put the button back on the strip
	// while the preset is still running.
	auto state = Purple::State();
	state.activePreset = u"work"_q;
	state.resolvedCache = Purple::ToCache(
		*Purple::Resolve(off.settings, u"work"_q),
		off.settings);
	const auto written = Purple::SerializeState(state);
	CHECK(written.contains(u"hide_add_story = false"_q));
	const auto read = Purple::ParseState(written, u"state.toml"_q);
	CHECK(read.resolvedCache.valid());
	CHECK(!read.resolvedCache.hideAddStory);
	CHECK(!Purple::FromCache(read.resolvedCache)->hideAddStory);
	CHECK(read.resolvedCache.hideArchive);
	CHECK(Purple::FromCache(read.resolvedCache)->hideArchive);

	// A state.toml written before the key existed restores the default rather
	// than the false an absent boolean would otherwise read as.
	const auto older = Purple::ParseState(
		u"active_preset = \"work\"\n[resolved_cache]\npreset = \"work\"\n"
		"lists = [{ list = \"os\", notify = true }]\n"_q,
		u"state.toml"_q);
	CHECK(older.resolvedCache.valid());
	CHECK(older.resolvedCache.hideAddStory);
	CHECK(Purple::FromCache(older.resolvedCache)->hideAddStory);
}

// The two flags that are off unless the file asks: one about a strip the server
// fills in, one about sending the file itself somewhere. Both default to false,
// which is what an older settings.toml with neither key says too.
void TestSyncAndRecommended() {
	Begin("sync and recommended channels");

	const auto silent = Parse(uR"(
[lists.os]
members = [1]

[presets.work]
list_order = [ { list = "os" } ]
)"_q);
	CHECK(silent.ok());
	CHECK(silent.warnings.empty());
	CHECK(!silent.settings.sync.sendAfterSave);
	CHECK(!silent.settings.suggestions.recommendedChannels);

	const auto on = Parse(uR"(
[sync]
send_after_save_p = true

[suggestions]
recommended_channels_p = true

[lists.os]
members = [1]

[presets.work]
list_order = [ { list = "os" } ]
)"_q);
	CHECK(on.ok());
	CHECK(on.warnings.empty());
	CHECK(on.settings.sync.sendAfterSave);
	CHECK(on.settings.suggestions.recommendedChannels);

	// Written out as false, which has to read as false rather than as "said
	// nothing" - the two agree here, but only by accident of the default.
	const auto off = Parse(uR"(
[sync]
send_after_save_p = false

[suggestions]
recommended_channels_p = false
)"_q);
	CHECK(off.ok());
	CHECK(off.warnings.empty());
	CHECK(!off.settings.sync.sendAfterSave);
	CHECK(!off.settings.suggestions.recommendedChannels);

	// Anything that is not a boolean is a warning and the default, like every
	// other flag in the file. Quoted is the mistake worth naming: "yes" is what
	// the key looks like it should take, and TOML has no idea what it means.
	const auto wrong = Parse(uR"(
[sync]
send_after_save_p = "yes"

[suggestions]
recommended_channels_p = "on"
)"_q);
	CHECK(wrong.ok());
	CHECK(!wrong.settings.sync.sendAfterSave);
	CHECK(!wrong.settings.suggestions.recommendedChannels);
	CHECK(WarnsAbout(wrong, u"'send_after_save_p' should be true or false"_q));
	CHECK(WarnsAbout(
		wrong,
		u"'recommended_channels_p' should be true or false"_q));

	// And a [sync] that is not a table at all leaves the defaults standing,
	// exactly as [suggestions] does.
	const auto notATable = Parse(u"sync = 1\n"_q);
	CHECK(notATable.ok());
	CHECK(!notATable.settings.sync.sendAfterSave);
	CHECK(WarnsAbout(notATable, u"'sync' should be a table"_q));
}

// [playback]: the private-chat voice queue key. On unless the file says
// otherwise, app-wide, and labelled for the sync review like the other tables
// users edit.
void TestPlayback() {
	Begin("playback");

	const auto silent = Parse(QString());
	CHECK(silent.ok());
	CHECK(silent.warnings.empty());
	CHECK(silent.settings.playback.privateChatQueue);

	const auto on = Parse(u"[playback]\nprivate_chat_queue_p = true\n"_q);
	CHECK(on.ok());
	CHECK(on.warnings.empty());
	CHECK(on.settings.playback.privateChatQueue);

	const auto off = Parse(u"[playback]\nprivate_chat_queue_p = false\n"_q);
	CHECK(off.ok());
	CHECK(off.warnings.empty());
	CHECK(!off.settings.playback.privateChatQueue);

	// An empty table says nothing, so the default stands in silence.
	const auto empty = Parse(u"[playback]\n"_q);
	CHECK(empty.ok());
	CHECK(empty.warnings.empty());
	CHECK(empty.settings.playback.privateChatQueue);

	const auto wrong = Parse(u"[playback]\nprivate_chat_queue_p = \"no\"\n"_q);
	CHECK(wrong.ok());
	CHECK(wrong.settings.playback.privateChatQueue);
	CHECK(WarnsAbout(
		wrong,
		u"'private_chat_queue_p' should be true or false"_q));

	const auto notATable = Parse(u"playback = false\n"_q);
	CHECK(notATable.ok());
	CHECK(notATable.settings.playback.privateChatQueue);
	CHECK(WarnsAbout(notATable, u"'playback' should be a table"_q));

	CHECK(Purple::SettingsScope(u"playback"_q, u"private_chat_queue_p"_q)
		== Purple::SettingScope::AppWide);
	CHECK(Purple::SettingsScope(QString(), u"playback"_q)
		== Purple::SettingScope::AppWide);

	const auto change = Purple::SummarizeConfigChange(
		"[playback]\nprivate_chat_queue_p = true\n",
		"[playback]\nprivate_chat_queue_p = false\n");
	CHECK(change.parsed);
	CHECK_EQ(int(change.entries.size()), 1);
	if (change.entries.size() == 1) {
		CHECK_EQ(change.entries[0].table, u"playback"_q);
		CHECK_EQ(change.entries[0].label, u"Playback"_q);
	}
}

void TestCallSnapshotSettings() {
	Begin("call snapshot settings");
	using Settings = Purple::CallSnapshotSettings;

	const auto defaults = Parse(u"[call_snapshot]\n"_q);
	CHECK(defaults.warnings.empty());
	CHECK(defaults.settings.callSnapshot == Settings());
	CHECK(defaults.settings.callSnapshot.quality == Settings::Quality::Both);
	CHECK(defaults.settings.callSnapshot.copy == true);
	CHECK(Parse(u"[call_snapshot]\nquality = 'best'\n"_q).settings.callSnapshot.quality
		== Settings::Quality::Best);
	CHECK(Parse(u"[call_snapshot]\nquality = 'both'\n"_q).settings.callSnapshot.quality
		== Settings::Quality::Both);

	const auto configured = Parse(u"[call_snapshot]\n"
		"self_p = false\nscreens_p = true\nquality = 'instant'\n"
		"labels_p = true\nformat = 'png'\nfolder = '~/Photos'\n"
		"copy_p = false\n"_q);
	const auto previous = configured.settings.callSnapshot;
	CHECK(configured.warnings.empty());
	CHECK(previous.self == false);
	CHECK(previous.screens == true);
	CHECK(previous.quality == Settings::Quality::Instant);
	CHECK(previous.labels == true);
	CHECK(previous.format == Settings::Format::Png);
	CHECK(previous.folder == u"~/Photos"_q);
	CHECK(previous.copy == false);

	auto invalid = Parse(u"[call_snapshot]\n"
		"self_p = 1\nscreens_p = 'false'\nquality = 'fast'\n"
		"labels_p = 1\nformat = 'gif'\nfolder = false\n"
		"copy_p = 1\n"_q);
	CHECK_EQ(invalid.warnings.size(), 7);
	invalid.settings.callSnapshot.keepLastValid(previous);
	CHECK(invalid.settings.callSnapshot == previous);
	auto missing = defaults.settings.callSnapshot;
	missing.keepLastValid(previous);
	CHECK(missing == Settings());
	CHECK(Purple::SettingsScope(QString(), u"call_snapshot"_q)
		== Purple::SettingScope::AppWide);
}

void TestHintSettings() {
	Begin("hint symbols and fill opacity");
	const auto parse = [](QString body) {
		return Parse(u"[hints]\n"_q + body);
	};
	const auto defaults = parse({});
	CHECK(defaults.settings.hints.opacityPercent == 80);
	CHECK(defaults.settings.hints.symbols);
	for (const auto value : { 60, 80, 100 }) {
		const auto result = parse(u"symbols_p = false\nbadge_opacity_percent = %1"_q.arg(value));
		CHECK(result.settings.hints.opacityPercent == value);
		CHECK(!result.settings.hints.symbols);
	}
	for (const auto value : { u"59"_q, u"101"_q, u"true"_q, u"'80'"_q }) {
		const auto invalid = parse(u"badge_opacity_percent = "_q + value);
		CHECK(!invalid.settings.hints.opacityPercent);
		CHECK(WarnsAbout(invalid, u"badge_opacity_percent"_q));
	}
	CHECK(WarnsAbout(parse(u"symbols_p = 1"_q), u"symbols_p"_q));
	CHECK(defaults.settings.hints.timeoutSeconds == 180);
	for (const auto value : { 0, 1, 180, 3600 }) {
		CHECK(parse(u"timeout_seconds = %1"_q.arg(value)).settings.hints.timeoutSeconds == value);
	}
	for (const auto value : { u"-1"_q, u"3601"_q, u"true"_q, u"'180'"_q }) {
		const auto invalid = parse(u"timeout_seconds = "_q + value);
		CHECK(invalid.settings.hints.timeoutSeconds == 180);
		CHECK(WarnsAbout(invalid, u"timeout_seconds"_q));
	}
}

void TestCopyMarkdownStructure() {
	const auto address = Purple::SettingAddress{
		u"copy"_q,
		u"markdown_structure_p"_q,
	};
	const auto defaults = Parse(QString());
	CHECK(defaults.settings.copyMarkdownStructure);
	CHECK(Purple::EffectiveSettingValue(defaults.settings, address).toBool());
	CHECK(Purple::SettingsScope(u"copy"_q, u"markdown_structure_p"_q)
		== Purple::SettingScope::AppWide);

	const auto disabled = Parse(u"[copy]\nmarkdown_structure_p = false\n"_q);
	CHECK(disabled.warnings.empty());
	CHECK(!disabled.settings.copyMarkdownStructure);
	CHECK(!Purple::EffectiveSettingValue(disabled.settings, address).toBool());

	const auto invalid = Parse(u"[copy]\nmarkdown_structure_p = 12\n"_q);
	CHECK(!invalid.warnings.empty());
	CHECK(invalid.settings.copyMarkdownStructure);
}

void TestTimePulse() {
	Begin("time pulse settings");
	using enum Purple::TimePulseLevel;
	const auto defaults = Parse(QString()).settings.timePulse;
	CHECK(defaults.enabled && defaults.label);
	using Boldness = Purple::TimePulseBoldness;
	CHECK(defaults.boldness == Boldness::Bold);
	CHECK(Purple::SettingsScope(u"time_pulse"_q, u"boldness"_q) == Purple::SettingScope::AppWide);
	for (const auto value : { Boldness::Subtle, Boldness::Normal, Boldness::Bold, Boldness::Intense }) {
		const auto name = Purple::TimePulseBoldnessName(value);
		const auto parsed = Parse(u"time_pulse.boldness = '%1'"_q.arg(name));
		CHECK(parsed.ok() && parsed.warnings.empty() && parsed.settings.timePulse.boldness == value);
		const auto appearance = Purple::TimePulseAppearanceFor(value);
		CHECK(appearance.peakOpacity(0.) == 0.);
		for (const auto level : { Gentle, Stronger }) {
			const auto next = (level == Gentle) ? Stronger : VeryStrong;
			CHECK(appearance.peakOpacity(defaults.look(level).strength)
				< appearance.peakOpacity(defaults.look(next).strength));
		}
		CHECK(appearance.peakOpacity(1.) <= 1.);
	}
	const auto wrongType = Parse(u"time_pulse.boldness = 3"_q);
	CHECK(wrongType.ok() && WarnsAbout(wrongType, u"boldness"_q));
	CHECK(wrongType.settings.timePulse.boldness == Boldness::Bold);
	CHECK_EQ(defaults.intervalSeconds, 300);
	CHECK_EQ(defaults.idleAfterSeconds, 120);
	CHECK_EQ(defaults.resetAfterSeconds, 300);
	CHECK(defaults.levelAt(1) == Gentle);
	CHECK(defaults.levelAt(2) == Stronger);
	CHECK(defaults.levelAt(5) == Gentle);
	CHECK(defaults.levelAt(6) == VeryStrong);
	CHECK(defaults.levelAt(7) == Gentle);
	CHECK(defaults.levelAt(12) == VeryStrong);
	CHECK_EQ(defaults.durationSeconds, 20);
	CHECK_EQ(defaults.shownSeconds(), 20);
	CHECK_EQ(defaults.look(Gentle).breaths, 1);
	CHECK_EQ(defaults.look(Stronger).breaths, 2);
	CHECK_EQ(defaults.look(VeryStrong).breaths, 3);
	CHECK(Purple::SettingsScope(u"time_pulse"_q, u"interval"_q) == Purple::SettingScope::AppWide);

	const auto changed = Parse(uR"toml(
		[time_pulse]
		enabled_p = false
		label_p = false
		interval = "1m"
		duration = "90s"
		idle_after = "45s"
		reset_after = "6m"
		cycle = ["very_strong", "gentle"]
		[time_pulse.levels.very_strong]
		color = "#aBcDeF"
		strength = 0.125
		breaths = 5
		[time_pulse.levels.stronger]
		strength = 1
	)toml"_q);
	CHECK(changed.ok() && changed.warnings.empty());
	const auto &pulse = changed.settings.timePulse;
	CHECK(!pulse.enabled && !pulse.label);
	CHECK_EQ(pulse.intervalSeconds, 60);
	CHECK_EQ(pulse.durationSeconds, 90);
	CHECK_EQ(pulse.shownSeconds(), 60);
	CHECK_EQ(pulse.idleAfterSeconds, 45);
	CHECK_EQ(pulse.resetAfterSeconds, 360);
	CHECK(pulse.levelAt(1) == VeryStrong && pulse.levelAt(2) == Gentle && pulse.levelAt(3) == VeryStrong);
	CHECK_EQ(pulse.look(VeryStrong).color, u"#aBcDeF"_q);
	CHECK(pulse.look(VeryStrong).strength == .125);
	CHECK_EQ(pulse.look(VeryStrong).breaths, 5);
	CHECK(pulse.look(Stronger).strength == 1.);
	CHECK(pulse.look(Gentle) == defaults.look(Gentle));

	const auto broken = Parse(uR"toml(
		[time_pulse]
		enabled_p = 1
		boldness = "loud"
		interval = "off"
		duration = "0s"
		idle_after = "0s"
		reset_after = 10
		label_p = "true"
		cycle = ["gentle", "unknown"]
		[time_pulse.levels.gentle]
		color = "#12345z"
		strength = nan
		breaths = 2.0
	)toml"_q);
	CHECK(broken.ok());
	CHECK(broken.settings.timePulse == defaults);
	CHECK_EQ(broken.warnings.size(), size_t(11));
	for (const auto &key : {u"enabled_p"_q, u"boldness"_q, u"interval"_q, u"duration"_q, u"idle_after"_q, u"reset_after"_q,
			u"label_p"_q, u"cycle"_q, u"color"_q, u"strength"_q, u"breaths"_q}) {
		CHECK(WarnsAbout(broken, key));
	}
	for (const auto &source : {u"time_pulse = false"_q, u"time_pulse.levels = []"_q,
			u"time_pulse.cycle = []"_q, u"time_pulse.levels.stronger = 12"_q}) {
		const auto parsed = Parse(source);
		CHECK(parsed.settings.timePulse == defaults);
		CHECK(!parsed.warnings.empty());
	}
}

void TestFloatingRoundSize() {
	Begin("floating round size");
	using Platform = Purple::FloatingRoundSizePlatform;
	const auto defaults = Parse(QString());
	CHECK_EQ(defaults.settings.playback.floatingRoundSizePixels, 0);
	CHECK_EQ(defaults.settings.playback.floatingRoundSizeMobilePercent, 0);
	const auto desktopOnly = Parse(u"[playback]\nfloating_round_size = '320px'"_q);
	CHECK(desktopOnly.warnings.empty());
	CHECK_EQ(desktopOnly.settings.playback.floatingRoundSizePixels, 320);
	CHECK_EQ(desktopOnly.settings.playback.floatingRoundSizeMobilePercent, 0);
	const auto mobileOnly = Parse(u"[playback]\nfloating_round_size_mobile = '31%'"_q);
	CHECK(mobileOnly.warnings.empty());
	CHECK_EQ(mobileOnly.settings.playback.floatingRoundSizePixels, 0);
	CHECK_EQ(mobileOnly.settings.playback.floatingRoundSizeMobilePercent, 31);
	for (const auto size : { 120, 480 }) {
		const auto next = Purple::SetFloatingRoundSize(QString(), u"test.toml"_q, Platform::Desktop, size);
		CHECK(next.error.isEmpty() && next.changed);
		CHECK_EQ(Parse(next.text).settings.playback.floatingRoundSizePixels, size);
	}
	for (const auto size : { 20, 95 }) {
		const auto next = Purple::SetFloatingRoundSize(QString(), u"test.toml"_q, Platform::Mobile, size);
		CHECK(next.error.isEmpty() && next.changed);
		CHECK_EQ(Parse(next.text).settings.playback.floatingRoundSizeMobilePercent, size);
	}
	const auto original = u"[playback]\nfloating_round_size = '320px' # desktop\n"
		"floating_round_size_mobile = '30%' # mobile\n"_q;
	const auto custom = Purple::SetFloatingRoundSize(original, u"test.toml"_q, Platform::Mobile, 90);
	CHECK(custom.error.isEmpty() && custom.changed);
	CHECK(custom.text.contains(u"floating_round_size = '320px' # desktop"_q));
	CHECK(custom.text.contains(u" # mobile"_q));
	CHECK_EQ(Parse(custom.text).settings.playback.floatingRoundSizeMobilePercent, 90);
	const auto reset = Purple::SetFloatingRoundSize(custom.text, u"test.toml"_q, Platform::Mobile, 0);
	CHECK(reset.error.isEmpty() && reset.changed);
	CHECK_EQ(Parse(reset.text).settings.playback.floatingRoundSizeMobilePercent, 0);
	CHECK_EQ(Parse(reset.text).settings.playback.floatingRoundSizePixels, 320);
	const auto invalid = Purple::SetFloatingRoundSize(original, u"test.toml"_q, Platform::Mobile, 96);
	CHECK(!invalid.error.isEmpty() && !invalid.changed && invalid.text == original);
	for (const auto &value : {u"119px"_q, u"481px"_q, u"80%"_q, u"+320px"_q}) {
		const auto parsed = Parse(u"[playback]\nfloating_round_size = '%1'"_q.arg(value));
		CHECK_EQ(parsed.settings.playback.floatingRoundSizePixels, 0);
		CHECK(WarnsAbout(parsed, u"'floating_round_size' should be"_q));
	}
	for (const auto &value : {u"19%"_q, u"96%"_q, u"320px"_q, u"30 %"_q}) {
		const auto parsed = Parse(u"[playback]\nfloating_round_size_mobile = '%1'"_q.arg(value));
		CHECK_EQ(parsed.settings.playback.floatingRoundSizeMobilePercent, 0);
		CHECK(WarnsAbout(parsed, u"'floating_round_size_mobile' should be"_q));
	}
	const auto number = Parse(u"[playback]\nfloating_round_size_mobile = 30"_q);
	CHECK_EQ(number.settings.playback.floatingRoundSizeMobilePercent, 0);
	CHECK(WarnsAbout(number, u"'floating_round_size_mobile' should be a string"_q));
	CHECK(Purple::SettingsScope(u"playback"_q, u"floating_round_size"_q) == Purple::SettingScope::AppWide);
	CHECK(Purple::SettingsScope(u"playback"_q, u"floating_round_size_mobile"_q) == Purple::SettingScope::AppWide);
}

// [playback] seek_step: one of four steps, 10 s unless the file says
// otherwise.
void TestPlaybackSeekStep() {
	Begin("playback seek step");

	CHECK_EQ(Parse(QString()).settings.playback.seekStepSeconds, 10);
	CHECK_EQ(Parse(u"[playback]\n"_q).settings.playback.seekStepSeconds, 10);
	for (const auto &[text, seconds] : std::vector<std::pair<QString, int>>{
			{ u"5s"_q, 5 },
			{ u"10s"_q, 10 },
			{ u"15s"_q, 15 },
			{ u"30s"_q, 30 },
		}) {
		const auto parsed = Parse(
			u"[playback]\nseek_step = \"%1\"\n"_q.arg(text));
		CHECK(parsed.ok());
		CHECK(parsed.warnings.empty());
		CHECK_EQ(parsed.settings.playback.seekStepSeconds, seconds);
	}
	for (const auto &text : { u"20s"_q, u"abc"_q, u"off"_q, u"1m"_q }) {
		const auto parsed = Parse(
			u"[playback]\nseek_step = \"%1\"\n"_q.arg(text));
		CHECK(parsed.ok());
		CHECK_EQ(parsed.settings.playback.seekStepSeconds, 10);
		CHECK(WarnsAbout(parsed, u"'seek_step' should be"_q));
	}
	const auto number = Parse(u"[playback]\nseek_step = 10\n"_q);
	CHECK_EQ(number.settings.playback.seekStepSeconds, 10);
	CHECK(WarnsAbout(number, u"'seek_step' should be a string"_q));

	// The other key is untouched by a seek step.
	const auto both = Parse(
		u"[playback]\nprivate_chat_queue_p = false\nseek_step = \"30s\"\n"_q);
	CHECK(both.warnings.empty());
	CHECK(!both.settings.playback.privateChatQueue);
	CHECK_EQ(both.settings.playback.seekStepSeconds, 30);
	CHECK(Purple::SettingsScope(u"playback"_q, u"seek_step"_q)
		== Purple::SettingScope::AppWide);
	for (const auto &[text, expected] : std::vector<std::pair<QString, Purple::VoiceContinuation>>{
		{u"resume_music"_q, Purple::VoiceContinuation::ResumeMusic},
		{u"unheard"_q, Purple::VoiceContinuation::Unheard},
		{u"all_following"_q, Purple::VoiceContinuation::AllFollowing},
	}) {
		const auto parsed = Parse(u"[playback]\nafter_voice = \"%1\"\nresume_music_after_voice_p = false\n"_q.arg(text));
		CHECK(parsed.ok());
		CHECK(parsed.warnings.empty());
		CHECK(parsed.settings.playback.afterVoice == expected);
		CHECK(!parsed.settings.playback.resumeMusicAfterVoice);
	}
	const auto voiceDefaults = Parse(u""_q);
	CHECK(voiceDefaults.settings.playback.afterVoice == Purple::VoiceContinuation::Unheard);
	CHECK(voiceDefaults.settings.playback.resumeMusicAfterVoice);
	for (const auto &text : {u"42"_q, u"\"bogus\""_q}) {
		const auto parsed = Parse(u"[playback]\nafter_voice = %1\n"_q.arg(text));
		CHECK(parsed.settings.playback.afterVoice == Purple::VoiceContinuation::Unheard);
		CHECK(WarnsAbout(parsed, u"'after_voice' should be"_q));
	}
	const auto badResume = Parse(u"[playback]\nresume_music_after_voice_p = 42\n"_q);
	CHECK(badResume.settings.playback.resumeMusicAfterVoice);
	CHECK(WarnsAbout(badResume, u"'resume_music_after_voice_p' should be"_q));
	CHECK(Purple::SettingsScope(u"playback"_q, u"after_voice"_q) == Purple::SettingScope::AppWide);
	CHECK(Purple::SettingsScope(u"playback"_q, u"resume_music_after_voice_p"_q) == Purple::SettingScope::AppWide);

}

// [recording]: every key of the media recording design's Settings section,
// with its default, its range and its warnings.
void TestRecording() {
	Begin("recording");

	const auto defaults = [](const Purple::Recording &value) {
		return value.keepAcrossChats
			&& value.background
			&& value.roundFloat
			&& (value.roundJournalSeconds == 1)
			&& (value.binKeepSeconds == 48 * 3600)
			&& value.keepDiscarded
			&& value.sendElsewhere
			&& value.callPause
			&& value.headset
			&& !value.headsetHoldStart
			&& (value.longNudgeSeconds == 30 * 60)
			&& value.previewTrim;
	};

	const auto silent = Parse(QString());
	CHECK(silent.ok());
	CHECK(silent.warnings.empty());
	CHECK(defaults(silent.settings.recording));

	const auto empty = Parse(u"[recording]\n"_q);
	CHECK(empty.ok());
	CHECK(empty.warnings.empty());
	CHECK(defaults(empty.settings.recording));

	using Flag = bool Purple::Recording::*;
	const auto flags = std::vector<std::pair<QString, Flag>>{
		{ u"keep_across_chats_p"_q, &Purple::Recording::keepAcrossChats },
		{ u"background_p"_q, &Purple::Recording::background },
		{ u"round_float_p"_q, &Purple::Recording::roundFloat },
		{ u"keep_discarded_p"_q, &Purple::Recording::keepDiscarded },
		{ u"send_elsewhere_p"_q, &Purple::Recording::sendElsewhere },
		{ u"call_pause_p"_q, &Purple::Recording::callPause },
		{ u"headset_p"_q, &Purple::Recording::headset },
		{ u"headset_hold_start_p"_q, &Purple::Recording::headsetHoldStart },
		{ u"preview_trim_p"_q, &Purple::Recording::previewTrim },
	};
	for (const auto &[key, member] : flags) {
		const auto fallback = Purple::Recording().*member;
		for (const auto value : { true, false }) {
			const auto parsed = Parse(u"[recording]\n%1 = %2\n"_q
				.arg(key, value ? u"true"_q : u"false"_q));
			CHECK(parsed.ok());
			CHECK(parsed.warnings.empty());
			CHECK_EQ(parsed.settings.recording.*member, value);
			// Only that key moved.
			auto expected = Purple::Recording();
			expected.*member = value;
			CHECK(defaults(expected) == defaults(parsed.settings.recording));
		}
		const auto wrong = Parse(u"[recording]\n%1 = \"yes\"\n"_q.arg(key));
		CHECK(wrong.ok());
		CHECK_EQ(wrong.settings.recording.*member, fallback);
		CHECK(WarnsAbout(wrong, u"'%1' should be true or false"_q.arg(key)));
		CHECK(Purple::SettingsScope(u"recording"_q, key)
			== Purple::SettingScope::AppWide);
	}

	const auto journal = [](const QString &text) {
		return Parse(u"[recording]\nround_journal = \"%1\"\n"_q.arg(text));
	};
	for (const auto &[text, seconds] : std::vector<std::pair<QString, int>>{
			{ u"off"_q, 0 },
			{ u"1s"_q, 1 },
			{ u"2s"_q, 2 },
			{ u"5s"_q, 5 },
		}) {
		const auto parsed = journal(text);
		CHECK(parsed.ok());
		CHECK(parsed.warnings.empty());
		CHECK_EQ(parsed.settings.recording.roundJournalSeconds, seconds);
	}
	for (const auto &text : { u"3s"_q, u"abc"_q, u"10s"_q }) {
		const auto parsed = journal(text);
		CHECK(parsed.ok());
		CHECK_EQ(parsed.settings.recording.roundJournalSeconds, 1);
		CHECK(WarnsAbout(parsed, u"'round_journal' should be"_q));
	}

	const auto keep = [](const QString &text) {
		return Parse(u"[recording]\nbin_keep = \"%1\"\n"_q.arg(text));
	};
	for (const auto &[text, seconds] : std::vector<std::pair<QString, int>>{
			{ u"12h"_q, 12 * 3600 },
			{ u"24h"_q, 24 * 3600 },
			{ u"48h"_q, 48 * 3600 },
			{ u"7d"_q, 7 * 86400 },
			{ u"168h"_q, 7 * 86400 },
			{ u"1h"_q, 3600 },
			{ u"90m"_q, 90 * 60 },
			{ u"off"_q, 0 },
		}) {
		const auto parsed = keep(text);
		CHECK(parsed.ok());
		CHECK(parsed.warnings.empty());
		CHECK_EQ(parsed.settings.recording.binKeepSeconds, seconds);
	}
	for (const auto &text : { u"59m"_q, u"30s"_q, u"soon"_q }) {
		const auto parsed = keep(text);
		CHECK(parsed.ok());
		CHECK_EQ(parsed.settings.recording.binKeepSeconds, 48 * 3600);
		CHECK(WarnsAbout(parsed, u"'bin_keep' should be"_q));
	}

	const auto nudge = [](const QString &text) {
		return Parse(u"[recording]\nlong_nudge = \"%1\"\n"_q.arg(text));
	};
	CHECK_EQ(nudge(u"off"_q).settings.recording.longNudgeSeconds, 0);
	CHECK(nudge(u"off"_q).warnings.empty());
	CHECK_EQ(nudge(u"10m"_q).settings.recording.longNudgeSeconds, 600);
	CHECK_EQ(nudge(u"1h"_q).settings.recording.longNudgeSeconds, 3600);
	CHECK_EQ(nudge(u"30s"_q).settings.recording.longNudgeSeconds, 1800);
	CHECK(WarnsAbout(nudge(u"30s"_q), u"'long_nudge' should be"_q));
	CHECK_EQ(nudge(u"later"_q).settings.recording.longNudgeSeconds, 1800);

	// The design's sample table, verbatim, reads without a warning.
	const auto sample = Parse(uR"([playback]
private_chat_queue_p = true
seek_step = "10s"

[recording]
keep_across_chats_p = true
background_p = true
round_float_p = true
round_journal = "1s"
bin_keep = "48h"
keep_discarded_p = true
send_elsewhere_p = true
call_pause_p = true
headset_p = true
headset_hold_start_p = false
long_nudge = "30m"
preview_trim_p = true
)"_q);
	CHECK(sample.ok());
	CHECK(sample.warnings.empty());
	CHECK(defaults(sample.settings.recording));

	const auto notATable = Parse(u"recording = true\n"_q);
	CHECK(notATable.ok());
	CHECK(defaults(notATable.settings.recording));
	CHECK(WarnsAbout(notATable, u"'recording' should be a table"_q));

	CHECK(Purple::SettingsScope(QString(), u"recording"_q)
		== Purple::SettingScope::AppWide);
	CHECK(Purple::SettingsScope(u"recording"_q, u"bin_keep"_q)
		== Purple::SettingScope::AppWide);

	const auto change = Purple::SummarizeConfigChange(
		"[recording]\nbin_keep = \"48h\"\n",
		"[recording]\nbin_keep = \"7d\"\n");
	CHECK(change.parsed);
	CHECK_EQ(int(change.entries.size()), 1);
	if (change.entries.size() == 1) {
		CHECK_EQ(change.entries[0].table, u"recording"_q);
		CHECK_EQ(change.entries[0].label, u"Recording"_q);
	}
}

void TestReservedHotkeys() {
	Begin("reserved hotkeys");

	// Ctrl+Shift+P is the spoiler shortcut every message field registers, as a
	// Qt::WidgetShortcut on the field itself. It therefore only joins the
	// contest while a field has focus, Qt calls the sequence ambiguous and
	// fires neither - so the key works until you click the composer, with
	// nothing in the log to say why. Warned about rather than silently
	// dropped: it is the user's key and it does work most of the time.
	const auto spoiler = Parse(uR"(
[lists.a]
kinds = ["private"]

[peek]
hotkey = "ctrl+shift+p"

[presets.work]
list_order = [ { list = "a" } ]
)"_q);
	CHECK(spoiler.ok());
	CHECK_EQ(int(spoiler.warnings.size()), 1);
	CHECK(spoiler.warnings.front().contains(u"spoiler"_q));
	CHECK_EQ(spoiler.settings.peek.hotkey, u"ctrl+shift+p"_q);

	// A preset's key is checked the same way, and spacing and case do not let
	// one slip past.
	const auto preset = Parse(uR"(
[lists.a]
kinds = ["private"]

[presets.work]
hotkey = "Ctrl + Shift + M"
list_order = [ { list = "a" } ]
)"_q);
	CHECK(preset.ok());
	CHECK_EQ(int(preset.warnings.size()), 1);
	CHECK(preset.warnings.front().contains(u"monospace"_q));

	// The default is not one of them any more, which was the bug: every fork
	// shipped with a peek key that died the moment you clicked the composer.
	const auto fresh = Parse(u"[presets.work]\nlist_order = []\n"_q);
	CHECK(fresh.ok());
	CHECK_EQ(fresh.settings.peek.hotkey, u"Ctrl+Shift+E"_q);
	for (const auto &warning : fresh.warnings) {
		CHECK(!warning.contains(u"message field"_q));
	}

	// And a key nobody claims says nothing at all.
	const auto fine = Parse(uR"(
[lists.a]
kinds = ["private"]

[peek]
hotkey = "Ctrl+Shift+E"

[presets.work]
hotkey = "Ctrl+Shift+W"
list_order = [ { list = "a" } ]
)"_q);
	CHECK(fine.ok());
	CHECK(fine.warnings.empty());
}

void TestStories() {
	Begin("stories");

	// Two vocabularies, because there are two questions. A preset can talk
	// about everybody; an entry is already a set of people, so "all" there
	// would be a category error and is not accepted.
	CHECK_EQ(
		int(*Purple::ParseStoryPolicy(u"  FOLLOW_UNSEEN "_q)),
		int(Purple::StoryPolicy::FollowUnseen));
	CHECK(!Purple::ParseStoryPolicy(u"unseen"_q).has_value());
	CHECK_EQ(
		Purple::StoryPolicyName(Purple::StoryPolicy::AllUnseen),
		u"all_unseen"_q);
	CHECK_EQ(
		int(*Purple::ParseStoryMode(u"Unseen"_q)),
		int(Purple::StoryMode::Unseen));
	CHECK(!Purple::ParseStoryMode(u"all"_q).has_value());
	CHECK(!Purple::ParseStoryMode(u"follow"_q).has_value());
	CHECK_EQ(Purple::StoryModeName(Purple::StoryMode::Never), u"never"_q);

	const auto result = Parse(uR"(
[lists.close]
members = [ 5 ]
[lists.rest]
kinds = ["channels"]

[presets.work]
stories = "follow_unseen"
list_order = [
  { list = "close", show_mode = "message", stories = "always" },
  { list = "rest" },
]
folders = [
  { name = "Music", stories = "never" },
  { name = "B" },
]
)"_q);
	CHECK(result.ok());
	CHECK(result.warnings.empty());

	const auto work = result.settings.preset(u"work"_q);
	CHECK(work != nullptr);
	CHECK_EQ(
		int(*work->stories),
		int(Purple::StoryPolicy::FollowUnseen));
	CHECK_EQ(
		int(*work->listOrder[0].stories),
		int(Purple::StoryMode::Always));
	CHECK(!work->listOrder[1].stories.has_value());

	const auto resolved = Purple::Resolve(result.settings, u"work"_q);
	CHECK(resolved.has_value());
	CHECK_EQ(int(resolved->stories), int(Purple::StoryPolicy::FollowUnseen));

	// The entry's mode rides along on the resolved list, so the strip does not
	// have to go back to the settings for it.
	CHECK_EQ(
		int(*resolved->lists[0].stories),
		int(Purple::StoryMode::Always));
	CHECK(!resolved->lists[1].stories.has_value());

	// Only the folders that said something are lifted out, so a preset that
	// said nothing about any of them tests one empty vector.
	CHECK_EQ(int(resolved->storyFolders.size()), 1);
	CHECK_EQ(resolved->storyFolders.front().name, u"Music"_q);
	CHECK_EQ(
		int(resolved->storyFolders.front().mode),
		int(Purple::StoryMode::Never));
	CHECK(Purple::StoryFolderList({}).empty());

	// A disabled folder says nothing about anything, stories included.
	auto disabled = work->folders;
	disabled[0].enabled = false;
	CHECK(Purple::StoryFolderList(disabled).empty());

	// Unset means Follow, so a preset written before any of this existed
	// behaves the way the default describes rather than the way "all" would.
	const auto quiet = Parse(u"[presets.b]\nlist_order = []\n"_q);
	CHECK(quiet.ok());
	CHECK(!quiet.settings.preset(u"b"_q)->stories.has_value());
	const auto fallback = Purple::Resolve(quiet.settings, u"b"_q);
	CHECK(fallback.has_value());
	CHECK_EQ(int(fallback->stories), int(Purple::StoryPolicy::Follow));

	// Both survive the state.toml round trip. The policy has to, or a broken
	// settings.toml would silently restore the strip to Follow; the entry mode
	// has to for the same reason `show' does.
	const auto cached = Purple::FromCache(
		Purple::ToCache(*resolved, result.settings));
	CHECK(cached.has_value());
	CHECK_EQ(int(cached->stories), int(Purple::StoryPolicy::FollowUnseen));
	CHECK_EQ(
		int(*cached->lists[0].stories),
		int(Purple::StoryMode::Always));
	CHECK(!cached->lists[1].stories.has_value());
	CHECK_EQ(int(cached->storyFolders.size()), 1);
	CHECK_EQ(
		int(cached->storyFolders.front().mode),
		int(Purple::StoryMode::Never));

	// enabled_p travels with it. Without this a folder switched off came back
	// switched on the moment the app fell back to its cached resolution.
	auto withDisabled = *resolved;
	withDisabled.folders[1].enabled = false;
	const auto round = Purple::FromCache(
		Purple::ToCache(withDisabled, result.settings));
	CHECK(round.has_value());
	CHECK(!Purple::FolderEnabled(round->folders[1]));
	CHECK(Purple::FolderEnabled(round->folders[0]));

	// A spelling from the wrong vocabulary warns and is ignored rather than
	// being taken for something else.
	const auto wrong = Parse(uR"(
[lists.a]
kinds = ["private"]

[presets.work]
stories = "sometimes"
list_order = [ { list = "a", stories = "follow" } ]
)"_q);
	CHECK(wrong.ok());
	CHECK_EQ(int(wrong.warnings.size()), 2);
	CHECK(!wrong.settings.preset(u"work"_q)->stories.has_value());
	CHECK(!wrong.settings.preset(u"work"_q)->listOrder[0].stories.has_value());
}

void TestRecent() {
	Begin("recent");

	// Off unless the file asks, and the narrow scope unless it says otherwise:
	// nothing a preset hides should start appearing because a key was added
	// with no `applies_to' beside it.
	const auto silent = Parse(u"[presets.work]\nlist_order = []\n"_q);
	CHECK(silent.ok());
	CHECK_EQ(silent.settings.recent.staySecondsAfterClose, 0);
	CHECK(silent.settings.recent.scope
		== Purple::RecentScope::AlreadyInView);

	const auto parsed = Parse(uR"(
[recent]
stay_visible_after_close = "2m"
applies_to = "any_open_chat"
)"_q);
	CHECK(parsed.ok());
	CHECK(parsed.warnings.empty());
	CHECK_EQ(parsed.settings.recent.staySecondsAfterClose, 120);
	CHECK(parsed.settings.recent.scope == Purple::RecentScope::AnyOpenChat);

	// The same duration spellings as [peek] auto_off, which is the point of
	// reusing ParseDuration rather than inventing a seconds-only key.
	const auto units = [](const QString &text) {
		const auto one = Parse(
			u"[recent]\nstay_visible_after_close = \"%1\"\n"_q.arg(text));
		return one.settings.recent.staySecondsAfterClose;
	};
	CHECK_EQ(units(u"90s"_q), 90);
	CHECK_EQ(units(u"1h"_q), 3600);
	CHECK_EQ(units(u"45"_q), 45);
	CHECK_EQ(units(u"off"_q), 0);

	// Unparseable leaves it off and says so, rather than guessing at a number.
	const auto broken = Parse(
		u"[recent]\nstay_visible_after_close = \"soon\"\n"_q);
	CHECK(broken.ok());
	CHECK_EQ(broken.settings.recent.staySecondsAfterClose, 0);
	CHECK_EQ(int(broken.warnings.size()), 1);

	// A misspelt scope keeps the narrow default rather than the widest one.
	const auto scope = Parse(uR"(
[recent]
stay_visible_after_close = "2m"
applies_to = "any_chat"
)"_q);
	CHECK(scope.ok());
	CHECK_EQ(int(scope.warnings.size()), 1);
	CHECK(scope.settings.recent.scope == Purple::RecentScope::AlreadyInView);

	CHECK(Purple::ParseRecentScope(u"  ANY_OPEN_CHAT  "_q)
		== Purple::RecentScope::AnyOpenChat);
	CHECK(Purple::ParseRecentScope(
		u"any_open_chat_except_in_folder"_q)
			== Purple::RecentScope::AnyOpenChatExceptInFolder);
	CHECK(!Purple::ParseRecentScope(QString()).has_value());

	// Round trip, so a warning can name back what it kept.
	for (const auto value : {
			Purple::RecentScope::AlreadyInView,
			Purple::RecentScope::AnyOpenChat,
			Purple::RecentScope::AnyOpenChatExceptInFolder }) {
		CHECK(Purple::ParseRecentScope(Purple::RecentScopeName(value))
			== value);
	}
}

void TestHideScope() {
	Begin("hide scope");

	// The default is the middle one: a "hide until" leaves the chat on its
	// folder tabs and stops it counting there. A file that says nothing gets it
	// without having to know the key exists.
	const auto silent = Parse(u"[presets.work]\nlist_order = []\n"_q);
	CHECK(silent.ok());
	CHECK(silent.settings.overrides.hideScope
		== Purple::HideScope::KeepInFolderUncounted);

	const auto parsed = Parse(uR"(
[overrides]
hide_scope = "hide_everywhere"
)"_q);
	CHECK(parsed.ok());
	CHECK(parsed.warnings.empty());
	CHECK(parsed.settings.overrides.hideScope
		== Purple::HideScope::Everywhere);

	const auto keep = Parse(
		u"[overrides]\nhide_scope = \"keep_in_folder\"\n"_q);
	CHECK(keep.ok());
	CHECK(keep.settings.overrides.hideScope
		== Purple::HideScope::KeepInFolder);

	// A misspelling keeps the default and says which one it kept, rather than
	// quietly picking the widest reading of a key about hiding things.
	const auto broken = Parse(
		u"[overrides]\nhide_scope = \"everywhere\"\n"_q);
	CHECK(broken.ok());
	CHECK_EQ(int(broken.warnings.size()), 1);
	CHECK(broken.settings.overrides.hideScope
		== Purple::HideScope::KeepInFolderUncounted);
	CHECK(WarnsAbout(broken, u"keep_in_folder_but_exclude_from_badge_count"_q));

	// Not a table at all is a warning too, not a parse failure.
	const auto wrong = Parse(u"overrides = true\n"_q);
	CHECK(wrong.ok());
	CHECK_EQ(int(wrong.warnings.size()), 1);
	CHECK(wrong.settings.overrides.hideScope
		== Purple::HideScope::KeepInFolderUncounted);

	CHECK(Purple::ParseHideScope(u"  HIDE_EVERYWHERE  "_q)
		== Purple::HideScope::Everywhere);
	CHECK(!Purple::ParseHideScope(QString()).has_value());

	// Round trip, so a warning can name back what it kept.
	for (const auto value : {
			Purple::HideScope::Everywhere,
			Purple::HideScope::KeepInFolderUncounted,
			Purple::HideScope::KeepInFolder }) {
		CHECK(Purple::ParseHideScope(Purple::HideScopeName(value)) == value);
	}
}

void TestScheduleTarget() {
	Begin("schedule target");

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};
	const auto rule = [](
			std::vector<int> days,
			int from,
			int till,
			const QString &preset) {
		auto result = Purple::ScheduleRule();
		result.days = std::move(days);
		result.from = from;
		result.till = till;
		result.preset = preset;
		return result;
	};
	const auto target = [](
			const Purple::Schedule &schedule,
			const QDateTime &when) {
		const auto result = Purple::ScheduleTarget(schedule, when);
		return result ? *result : u"<nothing>"_q;
	};

	// A schedule with no rules drives nothing. It must not read as "wants
	// Normal", or an empty section would override every other way of choosing.
	auto schedule = Purple::Schedule();
	CHECK_EQ(target(schedule, at(1, 10, 0)), u"<nothing>"_q);

	schedule.rules.push_back(rule({ 1, 2, 3, 4, 5 }, 9 * 60, 17 * 60, u"work"_q));
	CHECK_EQ(target(schedule, at(1, 10, 0)), u"work"_q);

	// Half-open: the start belongs to the window, the end does not, so
	// neighbouring windows cannot both claim the moment they meet.
	CHECK_EQ(target(schedule, at(1, 9, 0)), u"work"_q);
	CHECK_EQ(target(schedule, at(1, 8, 59)), u"normal"_q);
	CHECK_EQ(target(schedule, at(1, 16, 59)), u"work"_q);
	CHECK_EQ(target(schedule, at(1, 17, 0)), u"normal"_q);

	// Saturday is not listed.
	CHECK_EQ(target(schedule, at(6, 10, 0)), u"normal"_q);

	// Switching the whole schedule off is not the same as it wanting Normal:
	// it stops driving, and whatever is active stays.
	schedule.enabled = false;
	CHECK_EQ(target(schedule, at(1, 10, 0)), u"<nothing>"_q);
	schedule.enabled = true;

	// A window crossing midnight belongs to the day it starts on.
	auto night = Purple::Schedule();
	night.rules.push_back(rule({ 1 }, 22 * 60, 6 * 60, u"sleep"_q));
	CHECK_EQ(target(night, at(1, 22, 0)), u"sleep"_q);
	CHECK_EQ(target(night, at(1, 23, 59)), u"sleep"_q);
	CHECK_EQ(target(night, at(2, 5, 59)), u"sleep"_q);
	CHECK_EQ(target(night, at(2, 6, 0)), u"normal"_q);

	// ... and not to the morning of the day it is listed for, which is the
	// trap: Monday 02:00 is the tail of a Sunday window, not of Monday's.
	CHECK_EQ(target(night, at(1, 2, 0)), u"normal"_q);
	night.rules[0].days = { 7 };
	CHECK_EQ(target(night, at(1, 2, 0)), u"sleep"_q);

	// First match wins in file order, and a disabled rule is not a match.
	auto several = Purple::Schedule();
	several.rules.push_back(rule({ 1 }, 9 * 60, 17 * 60, u"first"_q));
	several.rules.push_back(rule({ 1 }, 9 * 60, 17 * 60, u"second"_q));
	CHECK_EQ(target(several, at(1, 10, 0)), u"first"_q);
	several.rules[0].enabled = false;
	CHECK_EQ(target(several, at(1, 10, 0)), u"second"_q);

	// The rule behind that answer, for a screen that has to say which window it
	// is in rather than only which preset it wants.
	const auto now = Purple::ScheduleRuleNow(several, at(1, 10, 0));
	CHECK(now != nullptr);
	CHECK_EQ(now->preset, u"second"_q);
	CHECK_EQ(now->till, 17 * 60);
	CHECK(now == &several.rules[1]);
	CHECK(!Purple::ScheduleRuleNow(several, at(6, 10, 0)));
	several.enabled = false;
	CHECK(!Purple::ScheduleRuleNow(several, at(1, 10, 0)));
}

void TestScheduleOutside() {
	Begin("schedule outside");

	// Nothing said: the fallback is what every file written before the key
	// existed meant, so an old settings.toml keeps behaving the same way.
	const auto plain = Parse(uR"(
[presets.work]
list_order = []

[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(plain.ok());
	CHECK_EQ(plain.settings.schedule.outside, u"normal"_q);

	const auto named = Parse(uR"(
[presets.work]
list_order = []

[presets.home]
list_order = []

[schedule]
outside = "home"

[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(named.ok());
	CHECK(!WarnsAbout(named, u"outside"_q));
	CHECK_EQ(named.settings.schedule.outside, u"home"_q);

	// A name nothing backs cannot be skipped the way a rule can - something has
	// to be wanted outside the windows - so it says so and takes normal.
	const auto ghost = Parse(uR"(
[schedule]
outside = "ghost"
)"_q);
	CHECK(ghost.ok());
	CHECK(WarnsAbout(ghost, u"does not exist, using normal"_q));
	CHECK(WarnsAbout(ghost, u"[schedule] outside: preset 'ghost'"_q));
	CHECK_EQ(ghost.settings.schedule.outside, u"normal"_q);

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};
	const auto target = [](
			const Purple::Schedule &schedule,
			const QDateTime &when) {
		const auto result = Purple::ScheduleTarget(schedule, when);
		return result ? *result : u"<nothing>"_q;
	};
	const auto &schedule = named.settings.schedule;
	CHECK_EQ(target(schedule, at(1, 10, 0)), u"work"_q);
	CHECK_EQ(target(schedule, at(1, 17, 0)), u"home"_q);
	CHECK_EQ(target(schedule, at(6, 10, 0)), u"home"_q);

	// The boundary rule, restated with an outside preset that is not Normal.
	// Nine o'clock is a window starting and takes over whatever is running;
	// five o'clock is a window ending, so it lands only on a preset the
	// schedule itself put there. Getting this wrong is what a client testing
	// `target != normal' would do: it would read Home as a start and undo a
	// preset the user chose by hand.
	using Source = Purple::PresetSource;
	CHECK(Purple::ScheduleApplies(schedule, u"work"_q, Source::Manual));
	CHECK(Purple::ScheduleApplies(schedule, u"work"_q, Source::Schedule));
	CHECK(!Purple::ScheduleApplies(schedule, u"home"_q, Source::Manual));
	CHECK(Purple::ScheduleApplies(schedule, u"home"_q, Source::Schedule));

	// Focus outranks both directions.
	CHECK(!Purple::ScheduleApplies(schedule, u"work"_q, Source::Focus));
	CHECK(!Purple::ScheduleApplies(schedule, u"home"_q, Source::Focus));

	// And with the default outside the rule is exactly what it always was.
	const auto normal = plain.settings.schedule;
	CHECK(Purple::ScheduleApplies(normal, u"work"_q, Source::Manual));
	CHECK(!Purple::ScheduleApplies(normal, u"normal"_q, Source::Manual));
	CHECK(Purple::ScheduleApplies(normal, u"normal"_q, Source::Schedule));
}

void TestSchedulePauseUntil() {
	Begin("schedule pause until");

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};
	const auto seconds = [](const QDateTime &when) {
		return int64(when.toSecsSinceEpoch());
	};

	auto paused = Purple::State();
	paused.schedulePaused = true;
	paused.schedulePausedUntil = seconds(at(1, 10, 0));
	CHECK(!Purple::ScheduleUnpauseDue(paused, seconds(at(1, 9, 59))));
	CHECK(Purple::ScheduleUnpauseDue(paused, seconds(at(1, 10, 0))));
	CHECK(Purple::ScheduleUnpauseDue(paused, seconds(at(2, 10, 0))));

	// Zero is "until I say otherwise" and no clock reaches it.
	auto openEnded = Purple::State();
	openEnded.schedulePaused = true;
	CHECK(!Purple::ScheduleUnpauseDue(openEnded, seconds(at(7, 23, 59))));

	// A deadline left behind by a pause that was already lifted is not a
	// reason to do anything, so nothing has to remember to clear it in order.
	auto running = Purple::State();
	running.schedulePausedUntil = seconds(at(1, 9, 0));
	CHECK(!Purple::ScheduleUnpauseDue(running, seconds(at(1, 10, 0))));

	const auto settings = Parse(uR"(
[presets.work]
list_order = []

[presets.home]
list_order = []

[schedule]
outside = "home"

[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(settings.ok());
	const auto &schedule = settings.settings.schedule;

	// The tick both clients run, written out in the order they run it: expire
	// the pause first, then decide by the ordinary boundary rule. That order is
	// what makes an expiry catch up in the same tick rather than sitting on the
	// old preset until the next window edge.
	const auto tick = [&](Purple::State &state, const QDateTime &now) {
		if (Purple::ScheduleUnpauseDue(state, seconds(now))) {
			state.schedulePaused = false;
			state.schedulePausedUntil = 0;
		}
		if (state.schedulePaused) {
			return;
		}
		const auto target = Purple::ScheduleTarget(schedule, now);
		if (!target || *target == state.scheduleTarget) {
			return;
		}
		state.scheduleTarget = *target;
		if (Purple::ScheduleApplies(schedule, *target, state.activeSource)) {
			state.activePreset = *target;
			state.activeSource = Purple::PresetSource::Schedule;
		}
	};

	auto state = Purple::State();
	state.activePreset = u"home"_q;
	state.activeSource = Purple::PresetSource::Schedule;
	state.scheduleTarget = u"home"_q;
	state.schedulePaused = true;
	state.schedulePausedUntil = seconds(at(1, 10, 0));

	// Inside the pause the schedule drives nothing, even mid-window.
	tick(state, at(1, 9, 30));
	CHECK(state.schedulePaused);
	CHECK_EQ(state.activePreset, u"home"_q);
	CHECK_EQ(state.scheduleTarget, u"home"_q);

	// At the deadline the pause goes and the window it slept through is caught
	// up on at once - one tick, not two.
	tick(state, at(1, 10, 0));
	CHECK(!state.schedulePaused);
	CHECK_EQ(state.schedulePausedUntil, int64(0));
	CHECK_EQ(state.activePreset, u"work"_q);
	CHECK_EQ(state.scheduleTarget, u"work"_q);

	// And the same pause with no deadline is still paused a week later.
	auto open = Purple::State();
	open.activePreset = u"home"_q;
	open.activeSource = Purple::PresetSource::Schedule;
	open.scheduleTarget = u"home"_q;
	open.schedulePaused = true;
	tick(open, at(1, 10, 0));
	tick(open, at(7, 10, 0));
	CHECK(open.schedulePaused);
	CHECK_EQ(open.activePreset, u"home"_q);

	// A preset chosen by hand while paused survives the expiry, because the
	// catch-up is a window ENDING only when it aims at `outside'. Here it aims
	// at work, a window starting, so it takes over - and the mirror case, the
	// five o'clock end, leaves a hand-chosen preset alone.
	auto manual = Purple::State();
	manual.activePreset = u"work"_q;
	manual.activeSource = Purple::PresetSource::Manual;
	manual.scheduleTarget = u"work"_q;
	manual.schedulePaused = true;
	manual.schedulePausedUntil = seconds(at(1, 17, 0));
	tick(manual, at(1, 17, 0));
	CHECK(!manual.schedulePaused);
	CHECK_EQ(manual.scheduleTarget, u"home"_q);
	CHECK_EQ(manual.activePreset, u"work"_q);
	CHECK(manual.activeSource == Purple::PresetSource::Manual);
}

// The schedule tick both clients used to carry in C++, now one function. The
// hand-written tick above still stands beside it on purpose: it is the shape
// the policy had, and these checks are what say the shape did not change.
void TestScheduleStep() {
	Begin("schedule step");

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};
	const auto seconds = [](const QDateTime &when) {
		return int64(when.toSecsSinceEpoch());
	};
	const auto parsed = Parse(uR"(
[presets.work]
list_order = []

[presets.home]
list_order = []

[schedule]
outside = "home"

[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(parsed.ok());
	const auto &settings = parsed.settings;
	const auto device = Purple::DeviceIdentity();
	const auto step = [&](
			const Purple::State &state,
			const QDateTime &now) {
		return Purple::ScheduleStep(settings, state, now, device);
	};
	const auto running = [&](
			const QString &preset,
			Purple::PresetSource source,
			const QString &target) {
		auto result = Purple::State();
		result.activePreset = preset;
		result.activeSource = source;
		result.scheduleTarget = target;
		return result;
	};
	using Source = Purple::PresetSource;

	// A pause with a deadline that has passed lifts itself AND catches up on
	// the boundary it slept through, in one step. Two steps would leave the
	// preset wherever the pause found it until something ticked again.
	auto expired = running(u"home"_q, Source::Schedule, u"home"_q);
	expired.schedulePaused = true;
	expired.schedulePausedUntil = seconds(at(1, 10, 0));
	const auto lifted = step(expired, at(1, 10, 0));
	CHECK(lifted.has_value());
	CHECK(lifted->unpaused);
	CHECK(lifted->applied);
	CHECK_EQ(lifted->target, u"work"_q);
	CHECK(!lifted->state.schedulePaused);
	CHECK_EQ(lifted->state.schedulePausedUntil, int64(0));
	CHECK_EQ(lifted->state.activePreset, u"work"_q);
	CHECK(lifted->state.activeSource == Source::Schedule);
	CHECK_EQ(lifted->state.scheduleTarget, u"work"_q);

	// A pause with no deadline is "until I say otherwise" and no clock reaches
	// it; a pause that has not run out yet holds the same way. Neither writes.
	auto open = running(u"home"_q, Source::Schedule, u"home"_q);
	open.schedulePaused = true;
	CHECK(!step(open, at(1, 10, 0)).has_value());
	CHECK(!step(open, at(7, 23, 59)).has_value());

	auto early = expired;
	CHECK(!step(early, at(1, 9, 59)).has_value());

	// An unpause with no boundary to catch up on is still a step: two fields
	// were cleared and somebody has to write them. `unpaused' is what a caller
	// whose own ticking is conditioned on the pause reloads on.
	auto quiet = running(u"work"_q, Source::Schedule, u"work"_q);
	quiet.schedulePaused = true;
	quiet.schedulePausedUntil = seconds(at(1, 10, 0));
	const auto cleared = step(quiet, at(1, 10, 0));
	CHECK(cleared.has_value());
	CHECK(cleared->unpaused);
	CHECK(!cleared->applied);
	CHECK(!cleared->state.schedulePaused);

	// The target the line reports on such a step is the one already recorded:
	// the schedule wants what it wanted, and nothing moved.
	CHECK_EQ(cleared->target, u"work"_q);
	CHECK_EQ(cleared->kept, u"work"_q);
	CHECK(cleared->keptSource == Source::Schedule);

	// A window OPENING is a positive instruction and overrides a preset chosen
	// by hand.
	const auto opening = step(
		running(u"home"_q, Source::Manual, u"home"_q),
		at(1, 9, 0));
	CHECK(opening.has_value());
	CHECK(opening->applied);
	CHECK(!opening->unpaused);
	CHECK_EQ(opening->target, u"work"_q);
	CHECK_EQ(opening->state.activePreset, u"work"_q);
	CHECK(opening->state.activeSource == Source::Schedule);

	// A window ENDING only means the reason for the running preset has passed,
	// which is no reason to undo something asked for. The target still moves -
	// that is what stops it firing again every tick - but the preset does not.
	const auto endingByHand = step(
		running(u"work"_q, Source::Manual, u"work"_q),
		at(1, 17, 0));
	CHECK(endingByHand.has_value());
	CHECK(!endingByHand->applied);
	CHECK_EQ(endingByHand->target, u"home"_q);
	CHECK_EQ(endingByHand->kept, u"work"_q);
	CHECK(endingByHand->keptSource == Source::Manual);
	CHECK_EQ(endingByHand->state.activePreset, u"work"_q);
	CHECK(endingByHand->state.activeSource == Source::Manual);
	CHECK_EQ(endingByHand->state.scheduleTarget, u"home"_q);

	// ... and it does land on a preset the schedule itself put there.
	const auto endingItsOwn = step(
		running(u"work"_q, Source::Schedule, u"work"_q),
		at(1, 17, 0));
	CHECK(endingItsOwn.has_value());
	CHECK(endingItsOwn->applied);
	CHECK_EQ(endingItsOwn->state.activePreset, u"home"_q);
	CHECK(endingItsOwn->state.activeSource == Source::Schedule);

	// Focus is left alone in BOTH directions - it is the more immediate signal
	// - though the target is still recorded, so leaving focus has something to
	// compare against. See FocusStep().
	const auto overFocusOpening = step(
		running(u"focus"_q, Source::Focus, u"home"_q),
		at(1, 9, 0));
	CHECK(overFocusOpening.has_value());
	CHECK(!overFocusOpening->applied);
	CHECK_EQ(overFocusOpening->kept, u"focus"_q);
	CHECK(overFocusOpening->keptSource == Source::Focus);
	CHECK_EQ(overFocusOpening->state.activePreset, u"focus"_q);
	CHECK(overFocusOpening->state.activeSource == Source::Focus);
	CHECK_EQ(overFocusOpening->state.scheduleTarget, u"work"_q);

	const auto overFocusEnding = step(
		running(u"focus"_q, Source::Focus, u"work"_q),
		at(1, 17, 0));
	CHECK(overFocusEnding.has_value());
	CHECK(!overFocusEnding->applied);
	CHECK_EQ(overFocusEnding->state.activePreset, u"focus"_q);
	CHECK_EQ(overFocusEnding->state.scheduleTarget, u"home"_q);

	// It settles rather than looping: fed back the state it just produced, at
	// the same moment, there is nothing left to write. This is the property the
	// whole "act on the change, not on the value" design exists for, and the
	// one a client polling every thirty seconds would notice first.
	CHECK(!step(opening->state, at(1, 9, 0)).has_value());
	CHECK(!step(opening->state, at(1, 10, 0)).has_value());
	CHECK(!step(lifted->state, at(1, 10, 0)).has_value());
	CHECK(!step(endingByHand->state, at(1, 17, 0)).has_value());
	CHECK(!step(overFocusOpening->state, at(1, 9, 0)).has_value());

	// A schedule that drives nothing writes nothing, whatever is running. It
	// must not read as "wants Normal" here any more than it does in
	// ScheduleTarget().
	const auto silent = Parse(uR"(
[presets.work]
list_order = []
)"_q);
	CHECK(silent.ok());
	CHECK(!Purple::ScheduleStep(
		silent.settings,
		running(u"work"_q, Source::Manual, QString()),
		at(1, 10, 0),
		device).has_value());
}

// The one line every screen draws about the schedule, which was decided twice
// and in two different shapes: the desktop drew seven cases and Android eight,
// and the eighth - "there are rules, but none of them are this device's" - is
// the one a phone holding the laptop's schedule sees every day.
void TestScheduleStatus() {
	Begin("schedule status");

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week, and
	// weekday 8 is the Monday after it.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};
	const auto seconds = [](const QDateTime &when) {
		return int64(when.toSecsSinceEpoch());
	};
	using Kind = Purple::ScheduleStatusKind;
	const auto anywhere = Purple::DeviceIdentity();
	const auto idle = Purple::State();

	// Work with lunch nested inside it, and a night window crossing midnight.
	const auto parsed = Parse(uR"(
[presets.work]
list_order = []

[presets.lunch]
list_order = []

[presets.home]
list_order = []

[presets.night]
list_order = []

[schedule]
outside = "home"

[[schedule.rules]]
days   = ["mon", "tue"]
from   = "09:00"
to     = "17:00"
preset = "work"

[[schedule.rules]]
days   = ["mon"]
from   = "12:00"
to     = "13:00"
preset = "lunch"

[[schedule.rules]]
days   = ["fri"]
from   = "22:00"
to     = "06:00"
preset = "night"
)"_q);
	CHECK(parsed.ok());
	const auto week = [&](const QDateTime &when) {
		return Purple::ScheduleStatusNow(parsed.settings, idle, when, anywhere);
	};

	// Before the first window: what runs is `outside', and the next window
	// opens later today - which is the case the bare "09:00" wording is for.
	const auto early = week(at(1, 8, 0));
	CHECK(early.kind == Kind::OutsideWindow);
	CHECK_EQ(early.outside, u"home"_q);
	CHECK_EQ(early.preset, QString());
	CHECK_EQ(early.till, -1);
	CHECK_EQ(early.nextStart, seconds(at(1, 9, 0)));
	CHECK_EQ(early.nextPreset, u"work"_q);
	CHECK_EQ(early.pausedUntil, int64(0));

	// Inside one: the preset, the minute it ends and what takes over then, so
	// the whole "work until 17:00, then home" sentence is here already. The
	// next start is filled in too, and inside a window it can be a rule nested
	// in the one running - lunch, at noon.
	const auto working = week(at(1, 9, 30));
	CHECK(working.kind == Kind::InsideWindow);
	CHECK_EQ(working.preset, u"work"_q);
	CHECK_EQ(working.till, 17 * 60);
	CHECK_EQ(working.outside, u"home"_q);
	CHECK_EQ(working.nextStart, seconds(at(1, 12, 0)));
	CHECK_EQ(working.nextPreset, u"lunch"_q);

	// The narrowest window covering the moment is the one reported, the same
	// rule ScheduleRuleNow follows - and from inside lunch the next start is on
	// another day, because Monday has nothing left to open.
	const auto lunch = week(at(1, 12, 30));
	CHECK(lunch.kind == Kind::InsideWindow);
	CHECK_EQ(lunch.preset, u"lunch"_q);
	CHECK_EQ(lunch.till, 13 * 60);
	CHECK_EQ(lunch.nextStart, seconds(at(2, 9, 0)));
	CHECK_EQ(lunch.nextPreset, u"work"_q);

	// A window that crosses midnight is still the window it started in, and it
	// ends at a `till' smaller than its `from'.
	const auto night = week(at(5, 23, 0));
	CHECK(night.kind == Kind::InsideWindow);
	CHECK_EQ(night.preset, u"night"_q);
	CHECK_EQ(night.till, 6 * 60);
	const auto small = week(at(6, 2, 0));
	CHECK(small.kind == Kind::InsideWindow);
	CHECK_EQ(small.preset, u"night"_q);

	// ... and the search for the next one wraps past Sunday to get back to
	// Monday morning rather than running off the end of the week.
	CHECK_EQ(night.nextStart, seconds(at(8, 9, 0)));
	CHECK_EQ(night.nextPreset, u"work"_q);
	const auto saturday = week(at(6, 7, 0));
	CHECK(saturday.kind == Kind::OutsideWindow);
	CHECK_EQ(saturday.nextStart, seconds(at(8, 9, 0)));

	// The other way a week wraps: today's occurrence has been and gone, so the
	// rule's turn comes round in seven days rather than not at all.
	const auto only = Parse(uR"(
[presets.work]
list_order = []

[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(only.ok());
	const auto after = Purple::ScheduleStatusNow(
		only.settings,
		idle,
		at(1, 18, 0),
		anywhere);
	CHECK(after.kind == Kind::OutsideWindow);
	CHECK_EQ(after.outside, Purple::NormalPreset());
	CHECK_EQ(after.nextStart, seconds(at(8, 9, 0)));
	CHECK_EQ(after.nextPreset, u"work"_q);

	// A pause is what is true about a schedule that is held off, whatever the
	// windows say, and the two shapes of it are told apart by the deadline.
	auto held = Purple::State();
	held.schedulePaused = true;
	const auto open = Purple::ScheduleStatusNow(
		parsed.settings,
		held,
		at(1, 9, 30),
		anywhere);
	CHECK(open.kind == Kind::Paused);
	CHECK_EQ(open.pausedUntil, int64(0));

	// The outside preset comes back under a pause as well: it is a fact about
	// the file, not about what is running, and a row showing it must not blink
	// out while the schedule is held.
	CHECK_EQ(open.outside, u"home"_q);

	auto until = held;
	until.schedulePausedUntil = seconds(at(1, 14, 0));
	const auto deadline = Purple::ScheduleStatusNow(
		parsed.settings,
		until,
		at(1, 9, 30),
		anywhere);
	CHECK(deadline.kind == Kind::PausedUntil);
	CHECK_EQ(deadline.pausedUntil, seconds(at(1, 14, 0)));

	// A deadline that has passed is not a pause at all. The tick lifts it on
	// its next pass; saying "paused until 14:00" at half past two in the
	// meantime would be reading the file out rather than answering the
	// question.
	const auto lapsed = Purple::ScheduleStatusNow(
		parsed.settings,
		until,
		at(1, 14, 30),
		anywhere);
	CHECK(lapsed.kind == Kind::InsideWindow);
	CHECK_EQ(lapsed.preset, u"work"_q);
	CHECK_EQ(lapsed.pausedUntil, int64(0));

	// Switched off in the file, which outranks the windows and is outranked by
	// a live pause.
	const auto stopped = Parse(uR"(
[presets.work]
list_order = []

[schedule]
enabled_p = false
outside   = "work"

[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(stopped.ok());
	const auto off = Purple::ScheduleStatusNow(
		stopped.settings,
		idle,
		at(1, 9, 30),
		anywhere);
	CHECK(off.kind == Kind::Off);
	CHECK_EQ(off.outside, u"work"_q);
	CHECK_EQ(off.nextStart, int64(0));

	// A file that says nothing about a schedule. Deliberately not narrowed to
	// this device's rulesets, so a ruleset being written for the phone still
	// counts as a schedule on the laptop - see NoneHere below.
	const auto silent = Parse(uR"(
[presets.work]
list_order = []
)"_q);
	CHECK(silent.ok());
	CHECK(Purple::ScheduleStatusNow(
		silent.settings,
		idle,
		at(1, 9, 30),
		anywhere).kind == Kind::NotConfigured);

	// A [schedule] section that only moves the outside preset says nothing
	// about a schedule either: nothing ever runs, so there is no line to draw
	// about it. This is the desktop's ScheduleConfigured() answer, kept.
	const auto bare = Parse(uR"(
[presets.home]
list_order = []

[schedule]
outside = "home"
)"_q);
	CHECK(bare.ok());
	CHECK(Purple::ScheduleStatusNow(
		bare.settings,
		idle,
		at(1, 9, 30),
		anywhere).kind == Kind::NotConfigured);

	// A ruleset with nothing in it is a schedule with no rules - the file has
	// been started rather than left unwritten.
	const auto empty = Parse(uR"(
[presets.work]
list_order = []

[[schedule.rulesets]]
name = "weekdays"
)"_q);
	CHECK(empty.ok());
	const auto none = Purple::ScheduleStatusNow(
		empty.settings,
		idle,
		at(1, 9, 30),
		anywhere);
	CHECK(none.kind == Kind::NoRules);
	CHECK_EQ(none.nextStart, int64(0));
	CHECK_EQ(none.nextPreset, QString());

	// Rules, but every one of them in a ruleset for some other device. A
	// different thing to be told from "no rules", and the answer this laptop
	// gives about the phone's schedule.
	const auto elsewhere = Parse(uR"(
[presets.work]
list_order = []

[presets.night]
list_order = []

[[schedule.rulesets]]
name    = "phone"
device  = "mobile"
outside = "night"

[[schedule.rulesets.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(elsewhere.ok());
	const auto here = Purple::ScheduleStatusNow(
		elsewhere.settings,
		idle,
		at(1, 9, 30),
		anywhere);
	CHECK(here.kind == Kind::NoneHere);
	CHECK_EQ(here.nextStart, int64(0));

	// The outside a ruleset this device does not run names is not this
	// device's: the key stands, which is what the row above the line shows.
	CHECK_EQ(here.outside, Purple::NormalPreset());

	// The same file on the device it was written for, which is also where the
	// ruleset's own `outside' overrides the key.
	const auto phone = Purple::ScheduleStatusNow(
		elsewhere.settings,
		idle,
		at(1, 9, 30),
		Device(u"pixel-1"_q, u"android"_q, u"mobile"_q));
	CHECK(phone.kind == Kind::InsideWindow);
	CHECK_EQ(phone.preset, u"work"_q);
	CHECK_EQ(phone.outside, u"night"_q);
	CHECK_EQ(phone.nextStart, seconds(at(8, 9, 0)));
}

// The OS focus policy, which was written twice and agreed everywhere but the
// missed-window case below - where the desktop copy simply had no such rule.
void TestFocusStep() {
	Begin("focus step");

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};

	// The same schedule as above - work inside the Monday window, home outside
	// it - because half of what leaving focus does is a schedule decision.
	const auto config = [](const QString &exitPreset, bool enabled) {
		return uR"(
[presets.work]
list_order = []

[presets.home]
list_order = []

[presets.deep]
list_order = []

[schedule]
outside = "home"

[[schedule.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"

[focus_sync]
enabled_p    = %1
enter_preset = "deep"
exit_preset  = "%2"
)"_q.arg(enabled ? u"true"_q : u"false"_q, exitPreset);
	};
	const auto restoring = Parse(config(u"previous"_q, true));
	const auto naming = Parse(config(u"home"_q, true));
	const auto off = Parse(config(u"previous"_q, false));
	CHECK(restoring.ok());
	CHECK(restoring.settings.focusSync.enabled);
	CHECK(naming.ok());
	CHECK(off.ok());
	CHECK(!off.settings.focusSync.enabled);

	const auto device = Purple::DeviceIdentity();
	const auto step = [&](
			const Purple::Settings &settings,
			const Purple::State &state,
			bool active,
			const std::optional<QString> &enterTarget,
			const QDateTime &now) {
		return Purple::FocusStep(
			settings,
			state,
			active,
			enterTarget,
			now,
			device);
	};
	const auto holding = [](
			const QString &preset,
			Purple::PresetSource source,
			const QString &previous,
			Purple::PresetSource previousSource,
			const QString &target) {
		// A running focus session, as the enter half leaves it.
		auto result = Purple::State();
		result.activePreset = preset;
		result.activeSource = source;
		result.previousPreset = previous;
		result.previousSource = previousSource;
		result.scheduleTarget = target;
		result.focusActive = true;
		result.focusSeen = true;
		return result;
	};
	using Source = Purple::PresetSource;
	using Change = Purple::FocusChange;

	// The names the clients put in a log line or a JSON field, pinned because
	// they are a wire format on Android and a grep target on the desktop.
	CHECK_EQ(Purple::FocusChangeName(Change::None), u"none"_q);
	CHECK_EQ(Purple::FocusChangeName(Change::Entered), u"entered"_q);
	CHECK_EQ(Purple::FocusChangeName(Change::Kept), u"kept"_q);
	CHECK_EQ(Purple::FocusChangeName(Change::Restored), u"restored"_q);
	CHECK_EQ(Purple::FocusChangeName(Change::Exited), u"exited"_q);
	CHECK_EQ(Purple::FocusChangeName(Change::Schedule), u"schedule"_q);

	// Entering: what was running and why is remembered, so leaving can put both
	// back, and what the schedule wanted right then comes back for the caller
	// to keep until the session ends.
	auto before = Purple::State();
	before.activePreset = u"work"_q;
	before.activeSource = Source::Schedule;
	before.scheduleTarget = u"work"_q;
	const auto entered = step(
		restoring.settings,
		before,
		true,
		std::nullopt,
		at(1, 10, 0));
	CHECK(entered.has_value());
	CHECK(entered->change == Change::Entered);
	CHECK_EQ(entered->state.activePreset, u"deep"_q);
	CHECK(entered->state.activeSource == Source::Focus);
	CHECK_EQ(entered->state.previousPreset, u"work"_q);
	CHECK(entered->state.previousSource == Source::Schedule);
	CHECK(entered->state.focusActive);
	CHECK(entered->state.focusSeen);
	CHECK(entered->enterTarget.has_value());
	CHECK_EQ(*entered->enterTarget, u"work"_q);

	// No edge, so nothing happens - which is what makes a preset chosen by hand
	// mid-session stand until focus itself changes.
	CHECK(!step(
		restoring.settings,
		entered->state,
		true,
		entered->enterTarget,
		at(1, 11, 0)).has_value());

	// Leaving with exit_preset = "previous": the preset AND the reason go back,
	// so a window the schedule had opened still closes at its own boundary.
	const auto restored = step(
		restoring.settings,
		entered->state,
		false,
		entered->enterTarget,
		at(1, 11, 0));
	CHECK(restored.has_value());
	CHECK(restored->change == Change::Restored);
	CHECK_EQ(restored->state.activePreset, u"work"_q);
	CHECK(restored->state.activeSource == Source::Schedule);
	CHECK_EQ(restored->state.previousPreset, QString());
	CHECK(restored->state.previousSource == Source::Manual);
	CHECK(!restored->state.focusSeen);
	CHECK(!restored->state.focusActive);
	CHECK(!restored->enterTarget.has_value());
	CHECK(!step(
		restoring.settings,
		restored->state,
		false,
		std::nullopt,
		at(1, 11, 0)).has_value());

	// Leaving onto a preset named outright. Nothing put it there but the file,
	// so it is the user's until something moves it - Manual, not Schedule.
	const auto exited = step(
		naming.settings,
		holding(u"deep"_q, Source::Focus, u"work"_q, Source::Schedule, u"work"_q),
		false,
		u"work"_q,
		at(1, 11, 0));
	CHECK(exited.has_value());
	CHECK(exited->change == Change::Exited);
	CHECK_EQ(exited->state.activePreset, u"home"_q);
	CHECK(exited->state.activeSource == Source::Manual);

	// A preset chosen by hand mid-session is not focus's to take back: the
	// session ends and the choice outlives it.
	const auto kept = step(
		restoring.settings,
		holding(u"home"_q, Source::Manual, u"work"_q, Source::Schedule, u"work"_q),
		false,
		u"work"_q,
		at(1, 11, 0));
	CHECK(kept.has_value());
	CHECK(kept->change == Change::Kept);
	CHECK_EQ(kept->state.activePreset, u"home"_q);
	CHECK(kept->state.activeSource == Source::Manual);
	CHECK(!kept->state.focusSeen);

	// Focus sync switched off while it holds a preset hands that preset back.
	// Leaving it in force would be a preset nothing on screen explains and
	// nothing left running would ever lift.
	const auto handedBack = step(
		off.settings,
		holding(u"deep"_q, Source::Focus, u"work"_q, Source::Schedule, u"work"_q),
		true,
		u"work"_q,
		at(1, 11, 0));
	CHECK(handedBack.has_value());
	CHECK(handedBack->change == Change::Restored);
	CHECK_EQ(handedBack->state.activePreset, u"work"_q);
	CHECK(handedBack->state.activeSource == Source::Schedule);
	CHECK(!handedBack->state.focusSeen);

	// With sync off and nothing imposed there is only the stale flag to clear,
	// once, and then nothing at all.
	auto stale = Purple::State();
	stale.activePreset = u"home"_q;
	stale.focusSeen = true;
	const auto forgotten = step(
		off.settings,
		stale,
		false,
		std::nullopt,
		at(1, 11, 0));
	CHECK(forgotten.has_value());
	CHECK(forgotten->change == Change::None);
	CHECK(!forgotten->state.focusSeen);
	CHECK_EQ(forgotten->state.activePreset, u"home"_q);
	CHECK(!step(
		off.settings,
		forgotten->state,
		false,
		std::nullopt,
		at(1, 11, 0)).has_value());

	// The flag itself moving is a write even when no edge is acted on, because
	// on a client where this call is what records it, that write is the point.
	const auto noted = step(
		off.settings,
		forgotten->state,
		true,
		std::nullopt,
		at(1, 11, 0));
	CHECK(noted.has_value());
	CHECK(noted->change == Change::None);
	CHECK(noted->state.focusActive);

	// The missed window. A boundary that passed while focus held the preset was
	// recorded by the schedule tick and never applied, so restoring the
	// pre-focus preset would leave the tick nothing to do and the window would
	// be missed until the next boundary. Five o'clock passed during the
	// session, so `schedule_target' has already moved to home while the entry
	// target still says work.
	const auto missedEnd = holding(
		u"deep"_q,
		Source::Focus,
		u"work"_q,
		Source::Schedule,
		u"home"_q);
	const auto caughtUp = step(
		restoring.settings,
		missedEnd,
		false,
		u"work"_q,
		at(1, 18, 0));
	CHECK(caughtUp.has_value());
	CHECK(caughtUp->change == Change::Schedule);
	CHECK_EQ(caughtUp->state.activePreset, u"home"_q);
	CHECK(caughtUp->state.activeSource == Source::Schedule);
	CHECK_EQ(caughtUp->state.scheduleTarget, u"home"_q);
	CHECK_EQ(caughtUp->state.previousPreset, QString());

	// Same shape the other way round: a window that OPENED during the session
	// overrides even a pre-focus preset chosen by hand, exactly as the tick
	// would have. Focus began before nine over a manual Home.
	const auto missedStart = holding(
		u"deep"_q,
		Source::Focus,
		u"home"_q,
		Source::Manual,
		u"work"_q);
	const auto opened = step(
		restoring.settings,
		missedStart,
		false,
		u"home"_q,
		at(1, 10, 0));
	CHECK(opened.has_value());
	CHECK(opened->change == Change::Schedule);
	CHECK_EQ(opened->state.activePreset, u"work"_q);
	CHECK(opened->state.activeSource == Source::Schedule);

	// ... and the window that closed during the session still does NOT undo a
	// pre-focus preset chosen by hand, because it is the pre-focus source that
	// decides. Here that is Manual, so five o'clock leaves it alone.
	const auto byHand = holding(
		u"deep"_q,
		Source::Focus,
		u"work"_q,
		Source::Manual,
		u"home"_q);
	const auto stillMine = step(
		restoring.settings,
		byHand,
		false,
		u"work"_q,
		at(1, 18, 0));
	CHECK(stillMine.has_value());
	CHECK(stillMine->change == Change::Restored);
	CHECK_EQ(stillMine->state.activePreset, u"work"_q);
	CHECK(stillMine->state.activeSource == Source::Manual);

	// Nothing remembers the entry target - after a restart, say - so there is
	// no way to know a boundary passed, and leaving restores exactly as it
	// would have without the rule.
	const auto blind = step(
		restoring.settings,
		missedEnd,
		false,
		std::nullopt,
		at(1, 18, 0));
	CHECK(blind.has_value());
	CHECK(blind->change == Change::Restored);
	CHECK_EQ(blind->state.activePreset, u"work"_q);
	CHECK(blind->state.activeSource == Source::Schedule);
	CHECK_EQ(blind->state.scheduleTarget, u"home"_q);

	// A paused schedule has no opinion to catch up on either, so the same
	// session restores rather than moving.
	auto whilePaused = missedEnd;
	whilePaused.schedulePaused = true;
	const auto held = step(
		restoring.settings,
		whilePaused,
		false,
		u"work"_q,
		at(1, 18, 0));
	CHECK(held.has_value());
	CHECK(held->change == Change::Restored);
	CHECK_EQ(held->state.activePreset, u"work"_q);
}

void TestRulesets() {
	Begin("schedule rulesets");

	const auto parsed = Parse(RulesetsExample());
	CHECK(parsed.ok());
	const auto &schedule = parsed.settings.schedule;

	// The flat array is still read as the flat array, and it is ALSO the first
	// ruleset: everything downstream then has one shape to work with, and a
	// file that never heard of rulesets resolves through the same path.
	CHECK_EQ(schedule.rules.size(), size_t(1));
	CHECK_EQ(schedule.rulesets.size(), size_t(4));
	CHECK(schedule.rulesets[0].implicit());
	CHECK_EQ(schedule.rulesets[0].name, u"rules"_q);
	CHECK_EQ(schedule.rulesets[0].device, u"any"_q);
	CHECK(schedule.rulesets[0].mode == Purple::RulesetMode::Enabled);
	CHECK(!schedule.rulesets[0].outside.has_value());
	CHECK_EQ(schedule.rulesets[0].rules.size(), size_t(1));

	CHECK(!schedule.rulesets[1].implicit());
	CHECK_EQ(schedule.rulesets[1].name, u"phone"_q);
	CHECK_EQ(schedule.rulesets[1].device, u"mobile"_q);
	CHECK(schedule.rulesets[1].mode == Purple::RulesetMode::Enabled);
	CHECK_EQ(schedule.rulesets[1].outside.value_or(QString()), u"home"_q);
	CHECK_EQ(schedule.rulesets[1].sourceIndex, 0);
	CHECK_EQ(schedule.rulesets[1].rules.size(), size_t(1));
	CHECK_EQ(schedule.rulesets[1].rules[0].from, 8 * 60);

	CHECK(schedule.rulesets[2].mode == Purple::RulesetMode::Always);
	CHECK_EQ(schedule.rulesets[2].device, u"any"_q);
	CHECK_EQ(schedule.rulesets[3].device, u"mac-3f9a"_q);
	CHECK_EQ(schedule.rulesets[3].sourceIndex, 2);

	// A rule inside a ruleset is addressed within that ruleset, so a broken
	// rule in one cannot move the addresses in another.
	CHECK_EQ(schedule.rulesets[1].rules[0].sourceIndex, 0);
	CHECK_EQ(schedule.rulesets[2].rules[0].sourceIndex, 0);

	// A ruleset with no name is no use to anything that has to edit it, and one
	// whose name is already taken would make the address ambiguous. Both are
	// skipped, named by the position a person can count to in the file.
	const auto broken = Parse(uR"(
[presets.work]
list_order = []

[[schedule.rulesets]]
device = "mobile"

[[schedule.rulesets]]
name = "phone"

[[schedule.rulesets]]
name = "PHONE"

[[schedule.rulesets]]
name   = "odd"
device = ""
mode   = "sometimes"
)"_q);
	CHECK(broken.ok());
	CHECK(WarnsAbout(broken, u"schedule ruleset 1: needs a 'name'"_q));
	CHECK(WarnsAbout(
		broken,
		u"schedule ruleset 3: another ruleset is already called 'PHONE'"_q));
	CHECK_EQ(broken.settings.schedule.rulesets.size(), size_t(2));
	CHECK_EQ(broken.settings.schedule.rulesets[0].name, u"phone"_q);

	const auto &odd = broken.settings.schedule.rulesets[1];
	CHECK_EQ(odd.name, u"odd"_q);
	CHECK_EQ(odd.device, u"any"_q);
	CHECK(WarnsAbout(broken, u"'device' is empty, applying it to every"_q));

	// A mode nobody can read switches the ruleset OFF rather than on: running
	// rules whose reason cannot be read back is the worse way to be wrong.
	CHECK(odd.mode == Purple::RulesetMode::Disabled);
	CHECK(WarnsAbout(broken, u"'mode' should be \"disabled\""_q));

	// A ruleset's outside is checked like any other preset reference, and when
	// it names nothing it falls back to the schedule's rather than to normal.
	const auto ghost = Parse(uR"(
[presets.work]
list_order = []

[[schedule.rulesets]]
name    = "phone"
outside = "ghost"
)"_q);
	CHECK(ghost.ok());
	CHECK(WarnsAbout(ghost, u"outside: preset 'ghost' does not exist"_q));
	CHECK(!ghost.settings.schedule.rulesets[0].outside.has_value());
}

void TestActiveSchedule() {
	Begin("active schedule");

	const auto parsed = Parse(RulesetsExample());
	CHECK(parsed.ok());
	const auto &schedule = parsed.settings.schedule;
	const auto phone = Device(u"pixel-11ff"_q, u"android"_q, u"mobile"_q);
	const auto laptop = Device(u"mac-3f9a"_q, u"macos"_q, u"desktop"_q);
	const auto other = Device(u"win-0001"_q, u"windows"_q, u"desktop"_q);

	CHECK_EQ(Purple::RulesetSpecificity(schedule.rulesets[0]), 0);
	CHECK_EQ(Purple::RulesetSpecificity(schedule.rulesets[1]), 1);
	CHECK_EQ(Purple::RulesetSpecificity(schedule.rulesets[3]), 3);
	CHECK(Purple::RulesetAppliesTo(schedule.rulesets[1], phone));
	CHECK(!Purple::RulesetAppliesTo(schedule.rulesets[1], laptop));
	CHECK(Purple::RulesetAppliesTo(schedule.rulesets[3], laptop));
	CHECK(!Purple::RulesetAppliesTo(schedule.rulesets[3], other));

	// On the phone the mobile ruleset REPLACES the flat one rather than piling
	// on top of it - that is what makes "one file, refined per device" work -
	// while the `always' ruleset comes along whatever won.
	const auto onPhone = Purple::ActiveSchedule(schedule, phone);
	CHECK_EQ(onPhone.chosen.size(), size_t(2));
	CHECK_EQ(onPhone.chosen[0]->name, u"phone"_q);
	CHECK_EQ(onPhone.chosen[1]->name, u"quiet"_q);
	CHECK_EQ(onPhone.rules.size(), size_t(2));
	CHECK_EQ(onPhone.rules[0]->from, 8 * 60);
	CHECK_EQ(onPhone.outside, u"home"_q);

	// The laptop's own ruleset is the most specific thing it has, so the flat
	// rules go the same way the phone's did.
	const auto onLaptop = Purple::ActiveSchedule(schedule, laptop);
	CHECK_EQ(onLaptop.chosen.size(), size_t(2));
	CHECK_EQ(onLaptop.chosen[0]->name, u"the laptop"_q);
	CHECK_EQ(onLaptop.chosen[1]->name, u"quiet"_q);
	CHECK_EQ(onLaptop.outside, u"normal"_q);

	// A device nothing was written for keeps the flat rules, which is exactly
	// what the file meant before any of this existed.
	const auto onOther = Purple::ActiveSchedule(schedule, other);
	CHECK_EQ(onOther.chosen.size(), size_t(2));
	CHECK(onOther.chosen[0]->implicit());
	CHECK_EQ(onOther.chosen[1]->name, u"quiet"_q);
	CHECK_EQ(onOther.rules.size(), size_t(2));
	CHECK_EQ(onOther.rules[0]->from, 9 * 60);
	CHECK_EQ(onOther.outside, u"normal"_q);

	// And a caller with no identity to offer sees only what asked for no device
	// in particular - the same answer as a file written before rulesets.
	const auto nowhere = Purple::ActiveSchedule(
		schedule,
		Purple::DeviceIdentity());
	CHECK_EQ(nowhere.chosen.size(), size_t(2));
	CHECK(nowhere.chosen[0]->implicit());

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};
	const auto target = [&](
			const Purple::DeviceIdentity &device,
			const QDateTime &when) {
		const auto result = Purple::ScheduleTarget(schedule, when, device);
		return result ? *result : u"<nothing>"_q;
	};

	// Eight in the morning: the phone is working, and the desktop that only has
	// the flat rules is between windows - so it takes the outside preset even
	// though a rule covering the moment is right there in the file, because it
	// is a rule for somebody else's device.
	CHECK_EQ(target(phone, at(1, 8, 0)), u"work"_q);
	CHECK_EQ(target(other, at(1, 8, 0)), u"normal"_q);
	CHECK_EQ(target(laptop, at(1, 8, 0)), u"normal"_q);

	// Ten o'clock: everybody is working, each by its own rule, and the laptop
	// by the one written for it.
	CHECK_EQ(target(phone, at(1, 10, 0)), u"work"_q);
	CHECK_EQ(target(other, at(1, 10, 0)), u"work"_q);
	CHECK_EQ(target(laptop, at(1, 10, 30)), u"home"_q);

	// Six in the evening, and the phone's own outside is what it goes back to.
	CHECK_EQ(target(phone, at(1, 18, 0)), u"home"_q);
	CHECK_EQ(target(other, at(1, 18, 0)), u"normal"_q);

	// The `always' ruleset runs on all of them, at an hour none of the rest
	// covers.
	CHECK_EQ(target(phone, at(1, 23, 0)), u"home"_q);
	CHECK_EQ(target(other, at(1, 23, 0)), u"home"_q);
	CHECK_EQ(target(laptop, at(1, 23, 0)), u"home"_q);

	// The rule behind the answer, for a screen that has to name the window.
	const auto rule = Purple::ScheduleRuleNow(schedule, at(1, 8, 30), phone);
	CHECK(rule != nullptr);
	CHECK_EQ(rule->till, 18 * 60);
	CHECK(!Purple::ScheduleRuleNow(schedule, at(1, 8, 30), other));

	// The boundary rule reads the outside this device settled on, not the one
	// at the top of the file.
	using Source = Purple::PresetSource;
	CHECK(!Purple::ScheduleApplies(onPhone, u"home"_q, Source::Manual));
	CHECK(Purple::ScheduleApplies(onPhone, u"home"_q, Source::Schedule));
	CHECK(Purple::ScheduleApplies(onPhone, u"normal"_q, Source::Manual));
	CHECK(!Purple::ScheduleApplies(onOther, u"normal"_q, Source::Manual));
	CHECK(Purple::ScheduleApplies(onOther, u"home"_q, Source::Manual));

	// A ruleset switched off is written down and not run, and one for a device
	// nobody is holding is simply never chosen.
	const auto off = Parse(uR"(
[presets.work]
list_order = []

[[schedule.rulesets]]
name = "phone"
mode = "disabled"

[[schedule.rulesets.rules]]
days   = ["mon"]
from   = "09:00"
to     = "17:00"
preset = "work"
)"_q);
	CHECK(off.ok());
	CHECK_EQ(off.settings.schedule.rulesets.size(), size_t(1));
	const auto quiet = Purple::ActiveSchedule(off.settings.schedule, phone);
	CHECK(quiet.chosen.empty());
	CHECK(quiet.rules.empty());

	// Nothing at all rather than the outside preset: a file that describes only
	// other people's devices must not drive this one.
	CHECK(!Purple::ScheduleTarget(off.settings.schedule, at(1, 10, 0), phone));
}

void TestDevices() {
	Begin("devices");

	const auto parsed = Parse(uR"(
[devices]
"mac-3f9a"   = "Work laptop"
"pixel-11ff" = "Phone"
bare         = 7
)"_q);
	CHECK(parsed.ok());
	CHECK_EQ(parsed.settings.devices.size(), size_t(2));
	CHECK(parsed.settings.device(u"mac-3f9a"_q) != nullptr);
	CHECK_EQ(parsed.settings.device(u"MAC-3F9A"_q)->label, u"Work laptop"_q);
	CHECK(!parsed.settings.device(u"nothing"_q));
	CHECK(WarnsAbout(parsed, u"'bare' should be a name in quotes"_q));
}

void TestResolvedCache() {
	Begin("resolved cache");

	const auto parsed = Parse(Presets());
	const auto work = Purple::Resolve(parsed.settings, u"work"_q);
	const auto cache = Purple::ToCache(*work, parsed.settings);
	CHECK(cache.valid());
	CHECK_EQ(cache.preset, u"work"_q);
	CHECK_EQ(cache.lists.size(), work->lists.size());

	// It survives the trip through state.toml, which is the point: a settings
	// file that stops parsing between runs must not reshuffle the chat list.
	const auto text = Purple::SerializeState([&] {
		auto state = Purple::State();
		state.activePreset = u"work"_q;
		state.resolvedCache = cache;
		return state;
	}());
	const auto reloaded = Purple::ParseState(text, u"state.toml"_q);
	const auto restored = Purple::FromCache(reloaded.resolvedCache);
	CHECK(restored.has_value());
	CHECK_EQ(restored->preset, u"work"_q);
	CHECK_EQ(Mode(restored->list(u"private"_q)->show),
		Mode(Purple::ShowMode::Always));
	CHECK(!restored->list(u"private"_q)->notify);
	CHECK_EQ(Mode(restored->list(u"channels"_q)->show),
		Mode(Purple::ShowMode::Never));
	CHECK_EQ(Mode(restored->list(u"colleagues"_q)->show),
		Mode(Purple::ShowMode::Mention));
	CHECK_EQ(int(restored->folders.size()), 1);

	// include_in_main_view_p survives the cache, since a broken settings.toml
	// must not quietly start hiding the chats a folder was pulling in.
	auto folders = std::vector<Purple::PresetFolder>{
		{ .name = u"Work"_q },
		{ .name = u"Family"_q, .include = Purple::FolderInclude::All },
		{ .name = u"Loud"_q, .include = Purple::FolderInclude::None },
	};
	CHECK_EQ(Purple::ExemptFolderList(folders).size(), size_t(1));
	CHECK_EQ(Purple::ExemptFolderList(folders).front().name, u"Family"_q);
	CHECK(Purple::ExemptFolderList({}).empty());

	// notify and include_in_main_view are independent: a folder can be silenced
	// without being pulled in, and pulled in without being silenced.
	folders.push_back({ .name = u"Noise"_q, .notify = false });
	folders.push_back({ .name = u"Loud2"_q, .notify = true });
	CHECK_EQ(Purple::SilencedFolderNames(folders).size(), size_t(1));
	CHECK_EQ(Purple::SilencedFolderNames(folders).front(), u"Noise"_q);
	CHECK_EQ(Purple::ExemptFolderList(folders).size(), size_t(1));
	CHECK(Purple::SilencedFolderNames({}).empty());

	// badge_p is its own axis: a folder can be pulled in, silenced and quiet
	// independently, and only an explicit false makes it quiet.
	CHECK(Purple::QuietFolderNames(folders).empty());
	folders.push_back({ .name = u"Hush"_q, .badge = false });
	folders.push_back({ .name = u"Counted"_q, .badge = true });
	CHECK_EQ(Purple::QuietFolderNames(folders).size(), size_t(1));
	CHECK_EQ(Purple::QuietFolderNames(folders).front(), u"Hush"_q);
	CHECK(Purple::QuietFolderNames({}).empty());

	// "pinned" and a mode ride along on the exempt entry, so the one walk in
	// History::purpleExemptFolderMode() has everything it needs.
	folders.push_back({
		.name = u"Music"_q,
		.showMode = Purple::ShowMode::Message,
		.include = Purple::FolderInclude::Pinned,
	});
	folders.push_back({ .name = u"Alone"_q });
	const auto exempt = Purple::ExemptFolderList(folders);
	CHECK_EQ(exempt.size(), size_t(2));
	CHECK_EQ(exempt.back().name, u"Music"_q);
	CHECK_EQ(int(exempt.back().include), int(Purple::FolderInclude::Pinned));
	CHECK_EQ(Mode(exempt.back().showMode), Mode(Purple::ShowMode::Message));
	CHECK_EQ(int(exempt.front().include), int(Purple::FolderInclude::All));
	CHECK(!exempt.front().showMode.has_value());

	auto withFolders = *work;
	withFolders.folders = folders;
	const auto cachedFolders = Purple::FromCache(
		Purple::ToCache(withFolders, parsed.settings));
	CHECK(cachedFolders.has_value());
	CHECK_EQ(cachedFolders->exemptFolders.size(), size_t(2));
	CHECK_EQ(cachedFolders->exemptFolders.front().name, u"Family"_q);
	CHECK_EQ(cachedFolders->exemptFolders.back().name, u"Music"_q);
	CHECK_EQ(
		int(cachedFolders->exemptFolders.back().include),
		int(Purple::FolderInclude::Pinned));
	CHECK_EQ(
		Mode(cachedFolders->exemptFolders.back().showMode),
		Mode(Purple::ShowMode::Message));
	CHECK_EQ(cachedFolders->silencedFolders.size(), size_t(1));
	CHECK_EQ(cachedFolders->silencedFolders.front(), u"Noise"_q);
	CHECK_EQ(cachedFolders->quietFolders.size(), size_t(1));
	CHECK_EQ(cachedFolders->quietFolders.front(), u"Hush"_q);
	CHECK_EQ(int(cachedFolders->folders.size()), 9);

	// The marker survives too, so a broken reload does not take the whole
	// folder strip away along with everything else it cannot read.
	auto everyFolder = *work;
	everyFolder.folders = { { .name = Purple::AllFoldersName() } };
	const auto cachedAll = Purple::FromCache(
		Purple::ToCache(everyFolder, parsed.settings));
	CHECK(cachedAll.has_value());
	CHECK_EQ(int(cachedAll->folders.size()), 1);
	CHECK(Purple::IsAllFolders(cachedAll->folders[0]));

	// Normal caches nothing - there is no resolution to remember.
	const auto normal = Purple::Resolve(parsed.settings, u"normal"_q);
	CHECK(!Purple::ToCache(*normal, parsed.settings).valid());
	CHECK(!Purple::FromCache(Purple::ResolvedCache()).has_value());
}

// The file a reload replaces settings.toml with in the E4 shape: it parses, it
// defines lists of its own, and it has neither the running preset nor any list
// that preset names. An import from Saved Messages, a sync apply, a History
// restore or a hand edit can all land exactly this.
[[nodiscard]] QString DroppedPresetFile() {
	return uR"(
[lists.os]
title = "OS"
members = [ 1234567890 ]

[lists.emergency]
members = [ 111222333 ]

[lists.private]
kinds = ["private"]

[lists.groups]
kinds = ["groups"]

[lists.channels]
kinds = ["channels"]

[lists.bots]
kinds = ["bots"]
)"_q;
}

// What a gate does with a reload: the resolution it would write to state.toml,
// read back the way the next launch reads it.
[[nodiscard]] Purple::ResolvedCache CacheThroughState(
		const Purple::Resolved &resolved,
		const Purple::Settings &settings) {
	auto state = Purple::State();
	state.activePreset = resolved.preset;
	state.resolvedCache = Purple::ToCache(resolved, settings);
	const auto text = Purple::SerializeState(state);
	return Purple::ParseState(text, u"state.toml"_q).resolvedCache;
}

void TestCacheFallbackKeepsLists() {
	Begin("cache fallback keeps lists");

	// The baseline: one list holding every non-private kind, let through by
	// the only preset. Private chats are what it hides.
	const auto baseline = Parse(uR"(
[lists.nonprivate]
kinds = ["groups", "channels", "bots"]

[presets.work]
list_order = [ { list = "nonprivate", show_mode = "always", notify_p = true } ]
)"_q);
	CHECK(baseline.ok());
	const auto work = Purple::Resolve(baseline.settings, u"work"_q);
	CHECK(work.has_value());
	CHECK(work->listSnapshot.empty());
	CHECK(Purple::SnapshotListsInUse(baseline.settings, *work).empty());

	const auto cache = CacheThroughState(*work, baseline.settings);
	CHECK_EQ(cache.listDefs.size(), size_t(1));
	CHECK_EQ(cache.listDefs.front().name, u"nonprivate"_q);
	CHECK_EQ(cache.listDefs.front().kinds.size(), size_t(3));

	// The cache read back is the cache written, field for field, so a client
	// comparing what it would write against what it holds skips the write.
	CHECK(cache == Purple::ToCache(*work, baseline.settings));

	// The replacement parses and drops both the preset and its list, so the
	// gate falls back to the cache.
	const auto dropped = Parse(DroppedPresetFile());
	CHECK(dropped.ok());
	CHECK(!Purple::Resolve(dropped.settings, u"work"_q).has_value());
	CHECK(!dropped.settings.list(u"nonprivate"_q));
	const auto restored = Purple::FromCache(cache);
	CHECK(restored.has_value());
	CHECK_EQ(restored->listSnapshot.size(), size_t(1));

	// What was shown stays shown and audible: before the snapshot, a group, a
	// channel and a bot each fell through here to hidden and silenced, which
	// with every private chat already hidden emptied the chat list.
	const auto check = [&](
			const Purple::Settings &settings,
			const Purple::Resolved &resolved,
			Purple::ChatKind kind) {
		return Purple::Visible(settings, resolved, 500, kind);
	};
	for (const auto kind : {
			Purple::ChatKind::Group,
			Purple::ChatKind::Channel,
			Purple::ChatKind::Bot }) {
		const auto visible = check(dropped.settings, *restored, kind);
		CHECK_EQ(Mode(visible.show), Mode(Purple::ShowMode::Always));
		CHECK(visible.notify);
	}

	// And what was hidden stays hidden: the snapshot restores what the list
	// meant, not more. The new file's own [lists.private] is not in the
	// running order, so it claims nothing either.
	const auto privateChat = check(
		dropped.settings,
		*restored,
		Purple::ChatKind::Private);
	CHECK_EQ(Mode(privateChat.show), Mode(Purple::ShowMode::Never));
	CHECK(!privateChat.notify);

	// The picker is told which lists are running from the snapshot.
	CHECK_EQ(
		Purple::SnapshotListsInUse(dropped.settings, *restored),
		(std::vector<QString>{ u"nonprivate"_q }));
	CHECK(Purple::LookupList(dropped.settings, *restored, u"nonprivate"_q));
	CHECK(!Purple::LookupList(dropped.settings, *restored, u"nothing"_q));

	// The equality the desktop gate decides with includes the snapshot. With
	// it left out, the first fallback reload would compare equal to the
	// resolution the old file produced, the gate would keep that one - which
	// has no snapshot - and everything the dropped list let through would go.
	auto withoutSnapshot = *restored;
	withoutSnapshot.listSnapshot.clear();
	CHECK(withoutSnapshot == *work);
	CHECK(!(*restored == *work));
	CHECK(!(*restored == withoutSnapshot));

	// The snapshot carries forward. The next reload - an inert edit, a
	// relaunch - writes the cache from the restored resolution against a file
	// that still lacks the list, and the definitions must survive that.
	const auto again = CacheThroughState(*restored, dropped.settings);
	CHECK(again == cache);
	const auto twice = Purple::FromCache(again);
	CHECK(twice.has_value());
	{
		const auto visible = check(
			dropped.settings,
			*twice,
			Purple::ChatKind::Group);
		CHECK_EQ(Mode(visible.show), Mode(Purple::ShowMode::Always));
		CHECK(visible.notify);
	}

	// A list the new file still defines answers from the file: membership
	// comes from settings.toml whenever settings.toml has the list.
	const auto narrowed = Parse(uR"(
[lists.nonprivate]
kinds = ["groups"]
)"_q);
	CHECK(narrowed.ok());
	CHECK(!Purple::Resolve(narrowed.settings, u"work"_q).has_value());
	CHECK_EQ(
		Mode(check(
			narrowed.settings,
			*restored,
			Purple::ChatKind::Group).show),
		Mode(Purple::ShowMode::Always));
	CHECK_EQ(
		Mode(check(
			narrowed.settings,
			*restored,
			Purple::ChatKind::Channel).show),
		Mode(Purple::ShowMode::Never));
	CHECK(Purple::SnapshotListsInUse(narrowed.settings, *restored).empty());

	// And the next cache takes the live definition rather than keeping the
	// old copy, so the file's version is what a later drop falls back to.
	const auto relive = CacheThroughState(*restored, narrowed.settings);
	CHECK_EQ(relive.listDefs.size(), size_t(1));
	CHECK(relive.listDefs.front().kinds
		== (std::vector<Purple::ChatKind>{ Purple::ChatKind::Group }));

	// A cache written before the snapshot existed still loads, and behaves
	// exactly as it always did: names only, so nothing the dropped list held
	// gets through. This is the old state.toml from the E4 evidence.
	const auto older = Purple::ParseState(uR"(
active_preset = "work"

[resolved_cache]
preset = "work"
view_name = "Work"
hide_everywhere = false
hide_archive = true
stories = "follow"
lists = [
  { list = "nonprivate", show = "always", notify = true },
]
)"_q, u"state.toml"_q);
	CHECK_EQ(older.activePreset, u"work"_q);
	CHECK(older.resolvedCache.valid());
	CHECK(older.resolvedCache.listDefs.empty());
	const auto fromOlder = Purple::FromCache(older.resolvedCache);
	CHECK(fromOlder.has_value());
	CHECK(fromOlder->listSnapshot.empty());
	CHECK_EQ(
		Mode(check(
			dropped.settings,
			*fromOlder,
			Purple::ChatKind::Group).show),
		Mode(Purple::ShowMode::Never));
	CHECK(Purple::SnapshotListsInUse(dropped.settings, *fromOlder).empty());

	// Nothing defines the name, so writing it back adds no definition: there
	// is nothing to snapshot, and a name that claims nothing claims nothing
	// either way.
	CHECK(Purple::ToCache(*fromOlder, dropped.settings).listDefs.empty());

	// Normal has no lists and nothing to say to the picker.
	const auto normal = Purple::Resolve(dropped.settings, u"normal"_q);
	CHECK(Purple::SnapshotListsInUse(dropped.settings, *normal).empty());
}

void TestCacheSnapshotViewsAndMembers() {
	Begin("cache snapshot views and members");

	// Members rather than kinds this time, and a view: the predicates other
	// than Visible() look lists up too, and every one of them has to reach the
	// snapshot.
	const auto baseline = Parse(uR"(
[lists.team]
title = "Team"
members = [ 10, 20 ]

[lists.people]
kinds = ["private"]

[lists.quiet]
members = [ 40 ]

[presets.work]
list_order = [
  { list = "team", show_mode = "always" },
  { list = "quiet", show_mode = "never", notify_p = false },
]

[[presets.work.views]]
name       = "Focus"
list_order = [
  { list = "team" },
  { list = "people", show_mode = "always" },
]
)"_q);
	CHECK(baseline.ok());
	const auto work = Purple::Resolve(baseline.settings, u"work"_q);
	CHECK(work.has_value());

	// Every list the order or a view names is in the snapshot, each once, in
	// order of first mention.
	const auto cache = CacheThroughState(*work, baseline.settings);
	auto names = std::vector<QString>();
	for (const auto &list : cache.listDefs) {
		names.push_back(list.name);
	}
	CHECK_EQ(names, (std::vector<QString>{
		u"team"_q,
		u"quiet"_q,
		u"people"_q,
	}));
	CHECK_EQ(cache.listDefs.front().title, u"Team"_q);
	CHECK_EQ(
		cache.listDefs.front().members,
		(std::vector<Purple::PeerIdValue>{ 10, 20 }));

	const auto dropped = Parse(DroppedPresetFile());
	const auto restored = Purple::FromCache(cache);
	CHECK(restored.has_value());
	CHECK_EQ(int(restored->views.size()), 1);
	const auto &view = restored->views[0];

	// The view still holds its members and its kind.
	CHECK(Purple::ViewHolds(
		dropped.settings,
		*restored,
		view,
		10,
		Purple::ChatKind::Group));
	CHECK(Purple::ViewHolds(
		dropped.settings,
		*restored,
		view,
		77,
		Purple::ChatKind::Private));
	CHECK(!Purple::ViewHolds(
		dropped.settings,
		*restored,
		view,
		77,
		Purple::ChatKind::Channel));

	// The names written down by hand are still named outright, and one
	// written down to be hidden still is not.
	CHECK(Purple::NamedExplicitly(dropped.settings, *restored, 20));
	CHECK(!Purple::NamedExplicitly(dropped.settings, *restored, 40));
	CHECK(!Purple::NamedExplicitly(dropped.settings, *restored, 77));

	// The decider is the list that held the chat, not the fall-through.
	const auto decided = Purple::MatchList(
		dropped.settings,
		*restored,
		20,
		Purple::ChatKind::Private);
	CHECK(decided != nullptr);
	CHECK_EQ(decided ? decided->list : QString(), u"team"_q);
	const auto hidden = Purple::Visible(
		dropped.settings,
		*restored,
		40,
		Purple::ChatKind::Private);
	CHECK_EQ(Mode(hidden.show), Mode(Purple::ShowMode::Never));
	CHECK(!hidden.notify);

	// The view's list counts for the picker too, after the main order's.
	CHECK_EQ(
		Purple::SnapshotListsInUse(dropped.settings, *restored),
		(std::vector<QString>{ u"team"_q, u"quiet"_q, u"people"_q }));

	// The same file without its snapshot - the old behaviour - shows the view
	// emptying, which is what the lookup through LookupList() prevents.
	auto bare = *restored;
	bare.listSnapshot.clear();
	CHECK(!Purple::ViewHolds(
		dropped.settings,
		bare,
		bare.views[0],
		10,
		Purple::ChatKind::Group));
	CHECK(!Purple::NamedExplicitly(dropped.settings, bare, 20));
}

void TestCacheSnapshotFreshness() {
	Begin("cache snapshot freshness");

	// The desktop gate writes the cache only when the resolution changes, and
	// adding a chat to a list does not change it: the resolution holds the
	// names, the file holds the members. A snapshot that missed that edit
	// would drop the new chat the day the file drops the list.
	const auto before = Parse(uR"(
[lists.team]
members = [ 10 ]

[presets.work]
list_order = [ { list = "team", show_mode = "always" } ]
)"_q);
	const auto after = Parse(uR"(
[lists.team]
members = [ 10, 30 ]

[presets.work]
list_order = [ { list = "team", show_mode = "always" } ]
)"_q);
	CHECK(before.ok() && after.ok());
	const auto first = Purple::Resolve(before.settings, u"work"_q);
	const auto second = Purple::Resolve(after.settings, u"work"_q);
	CHECK(first.has_value() && second.has_value());

	// The membership edit leaves the resolution as it was, which is why the
	// gate takes its early return...
	CHECK(*first == *second);

	// ...and moves the cache, which is how it can tell it still owes a write.
	const auto stored = CacheThroughState(*first, before.settings);
	const auto fresh = Purple::ToCache(*second, after.settings);
	CHECK(!(fresh == stored));

	// A settings change that moved nothing the cache holds - a comment, a list
	// the preset does not name - owes nothing.
	const auto unrelated = Parse(uR"(
# a comment
[lists.team]
members = [ 10 ]

[lists.other]
members = [ 99 ]

[presets.work]
list_order = [ { list = "team", show_mode = "always" } ]
)"_q);
	CHECK(Purple::ToCache(*first, unrelated.settings) == stored);

	// With the write made, the file dropping the list keeps the new chat.
	const auto dropped = Parse(DroppedPresetFile());
	const auto written = Purple::State{
		.activePreset = u"work"_q,
		.resolvedCache = fresh,
	};
	const auto reread = Purple::ParseState(
		Purple::SerializeState(written),
		u"state.toml"_q);
	const auto restored = Purple::FromCache(reread.resolvedCache);
	CHECK(restored.has_value());
	const auto added = Purple::Visible(
		dropped.settings,
		*restored,
		30,
		Purple::ChatKind::Private);
	CHECK_EQ(Mode(added.show), Mode(Purple::ShowMode::Always));
	CHECK(added.notify);

	// Without it, the stale snapshot loses exactly that chat.
	const auto stale = Purple::FromCache(stored);
	CHECK_EQ(
		Mode(Purple::Visible(
			dropped.settings,
			*stale,
			30,
			Purple::ChatKind::Private).show),
		Mode(Purple::ShowMode::Never));
	CHECK_EQ(
		Mode(Purple::Visible(
			dropped.settings,
			*stale,
			10,
			Purple::ChatKind::Private).show),
		Mode(Purple::ShowMode::Always));
}

void TestCacheListDefsRoundTrip() {
	Begin("cache list_defs round trip");

	// Names and titles come from the user's file, so they can hold anything a
	// TOML string can: quotes, backslashes, tabs, newlines, and control
	// characters the file could only have written escaped. Any of them
	// written raw would make state.toml unreadable, and an unreadable
	// state.toml comes back as Normal.
	auto cache = Purple::ResolvedCache();
	cache.preset = u"work"_q;
	cache.viewName = u"Work"_q;
	cache.lists = {
		{ .list = u"say \"hi\"\tnow"_q, .show = Purple::ShowMode::Always },
		{ .list = u"empty"_q, .notify = false },
	};
	cache.listDefs = {
		{
			.name = u"say \"hi\"\tnow"_q,
			.title = u"Back\\slash\nand \x01 bell \x7f"_q,
			.members = { 10, -1001234567890, 9007199254740993 },
			.kinds = { Purple::ChatKind::Bot, Purple::ChatKind::Private },
		},
		// An empty list is a real definition - a placeholder filled in from
		// the chat menu later - and has to come back as one, not vanish.
		{ .name = u"empty"_q },
	};
	auto state = Purple::State();
	state.activePreset = u"work"_q;
	state.resolvedCache = cache;
	const auto text = Purple::SerializeState(state);
	CHECK(text.contains(u"[[resolved_cache.list_defs]]"_q));
	const auto reread = Purple::ParseState(text, u"state.toml"_q);

	// The file still parses - the preset would be lost otherwise - and every
	// field comes back as it went in.
	CHECK_EQ(reread.activePreset, u"work"_q);
	CHECK(reread.resolvedCache == cache);
	CHECK_EQ(reread.resolvedCache.listDefs.size(), size_t(2));
	if (reread.resolvedCache.listDefs.size() == 2) {
		const auto &first = reread.resolvedCache.listDefs[0];
		CHECK_EQ(first.name, u"say \"hi\"\tnow"_q);
		CHECK_EQ(first.title, u"Back\\slash\nand \x01 bell \x7f"_q);
		CHECK_EQ(first.members, (std::vector<Purple::PeerIdValue>{
			10,
			-1001234567890,
			9007199254740993,
		}));
		CHECK(first.kinds == (std::vector<Purple::ChatKind>{
			Purple::ChatKind::Bot,
			Purple::ChatKind::Private,
		}));
		const auto &second = reread.resolvedCache.listDefs[1];
		CHECK_EQ(second.name, u"empty"_q);
		CHECK(second.title.isEmpty());
		CHECK(second.members.empty());
		CHECK(second.kinds.empty());
	}

	// A table with no name is skipped, and so is a kind this build cannot
	// spell, on the terms of everything else read from state.toml.
	const auto odd = Purple::ParseState(uR"(
active_preset = "work"

[resolved_cache]
preset = "work"
lists = [ { list = "a", notify = true } ]

[[resolved_cache.list_defs]]
title = "no name"
members = [ 1 ]

[[resolved_cache.list_defs]]
name = "a"
members = [ 2, "three" ]
kinds = ["groups", "robots"]
)"_q, u"state.toml"_q);
	CHECK_EQ(odd.resolvedCache.listDefs.size(), size_t(1));
	if (!odd.resolvedCache.listDefs.empty()) {
		const auto &a = odd.resolvedCache.listDefs.front();
		CHECK_EQ(a.name, u"a"_q);
		CHECK_EQ(a.members, (std::vector<Purple::PeerIdValue>{ 2 }));
		CHECK(a.kinds
			== (std::vector<Purple::ChatKind>{ Purple::ChatKind::Group }));
	}

	// The cache compares on the snapshot as well, or a membership-only edit
	// would look like nothing to write.
	auto moved = cache;
	moved.listDefs[1].members.push_back(5);
	CHECK(!(moved == cache));
}

void TestLastSeenKeys() {
	Begin("last seen keys");

	// A file that says nothing gets the documented defaults: the reason line
	// on, the trade offered, and the three durations the plan settled on.
	const auto silent = Parse(u"[presets.work]\nlist_order = []\n"_q);
	CHECK(silent.ok());
	CHECK(silent.settings.lastSeen.reasons);
	CHECK(silent.settings.lastSeen.trade);
	CHECK_EQ(silent.settings.lastSeen.tradeHoldSeconds, 10);
	CHECK_EQ(silent.settings.lastSeen.tradeRememberSeconds, 24 * 3600);
	CHECK_EQ(silent.settings.lastSeen.tradeCooldownSeconds, 5 * 60);

	const auto parsed = Parse(uR"(
[last_seen]
reasons_p = false
trade_p = false
trade_hold = "30s"
trade_remember = "2h"
trade_cooldown = "90s"
)"_q);
	CHECK(parsed.ok());
	CHECK(parsed.warnings.empty());
	CHECK(!parsed.settings.lastSeen.reasons);
	CHECK(!parsed.settings.lastSeen.trade);
	CHECK_EQ(parsed.settings.lastSeen.tradeHoldSeconds, 30);
	CHECK_EQ(parsed.settings.lastSeen.tradeRememberSeconds, 2 * 3600);
	CHECK_EQ(parsed.settings.lastSeen.tradeCooldownSeconds, 90);

	// The same duration spellings as [peek] auto_off and [recent], which is
	// the point of reusing ParseDuration rather than inventing seconds keys.
	const auto hold = [](const QString &text) {
		return Parse(u"[last_seen]\ntrade_hold = \"%1\"\n"_q.arg(text))
			.settings.lastSeen.tradeHoldSeconds;
	};
	CHECK_EQ(hold(u"45"_q), 45);
	CHECK_EQ(hold(u"2m"_q), 120);
	CHECK_EQ(hold(u"1h"_q), 3600);
	CHECK_EQ(hold(u"off"_q), 0);

	// Unparseable keeps the default and says so, rather than guessing.
	const auto broken = Parse(u"[last_seen]\ntrade_remember = \"soon\"\n"_q);
	CHECK(broken.ok());
	CHECK_EQ(broken.settings.lastSeen.tradeRememberSeconds, 24 * 3600);
	CHECK_EQ(int(broken.warnings.size()), 1);

	const auto wrongType = Parse(u"last_seen = 3\n"_q);
	CHECK(wrongType.ok());
	CHECK(WarnsAbout(wrongType, u"'last_seen' should be a table"_q));
	CHECK(wrongType.settings.lastSeen.reasons);
}

void TestLastSeenReasons() {
	Begin("last seen reasons");

	using Reason = Purple::LastSeenReason;
	using Shape = Purple::LastSeenShape;

	// An exact was_online explains itself, so there is nothing to append -
	// and it stays nothing even if a by_me flag rode along, which would be the
	// server describing a coarsening that did not happen.
	CHECK(Purple::ReasonFor(Shape::Exact, false) == Reason::None);
	CHECK(Purple::ReasonFor(Shape::Exact, true) == Reason::None);

	// Coarse because of our own rules is the one case with something to offer.
	CHECK(Purple::ReasonFor(Shape::Coarse, true) == Reason::ByMe);

	// Coarse and not by us is their setting, and nothing to say about it.
	CHECK(Purple::ReasonFor(Shape::Coarse, false) == Reason::HiddenByThem);

	// userStatusEmpty - "a long time ago". Inactivity and a block look
	// identical here and the server does not say which, so the fork never
	// infers a block from it whatever else it was handed.
	CHECK(Purple::ReasonFor(Shape::LongAgo, false) == Reason::None);
	CHECK(Purple::ReasonFor(Shape::LongAgo, true) == Reason::None);

	// The order is the wire format: Android hands these across JNI as ints,
	// and a tidy-up that reordered them would move every status one along.
	CHECK_EQ(int(Shape::Exact), 0);
	CHECK_EQ(int(Shape::Coarse), 1);
	CHECK_EQ(int(Shape::LongAgo), 2);
}

void TestLastSeenTrades() {
	Begin("last seen trades");

	auto state = Purple::State();
	const auto now = int64(1788000000);
	CHECK(!Purple::RememberedTrade(state, 7, now, 24 * 3600).has_value());
	CHECK(Purple::TradeAllowed(state, 7, now, 300));

	Purple::RememberTrade(state, 7, now - 60, now - 300);
	CHECK_EQ(state.lastSeenTrades.size(), size_t(1));

	const auto remembered = Purple::RememberedTrade(state, 7, now, 24 * 3600);
	CHECK(remembered.has_value());
	CHECK_EQ(remembered->peer, int64(7));
	CHECK_EQ(remembered->readAtUnix, now - 60);
	CHECK_EQ(remembered->wasOnlineUnix, now - 300);

	// Older than trade_remember is dropped rather than shown as older and
	// older news, and staleness is decided at read time - so shortening the
	// key stops showing it without touching the file.
	CHECK(!Purple::RememberedTrade(state, 7, now, 30).has_value());
	CHECK(!Purple::RememberedTrade(state, 7, now, 0).has_value());
	CHECK(!Purple::RememberedTrade(state, 8, now, 24 * 3600).has_value());

	// One record per person: a second trade replaces the first, so the list is
	// bounded by who you have traded with and not by how often.
	Purple::RememberTrade(state, 7, now, now - 10);
	CHECK_EQ(state.lastSeenTrades.size(), size_t(1));
	CHECK_EQ(state.lastSeenTrades[0].wasOnlineUnix, now - 10);

	// One trade per person per cooldown.
	CHECK(!Purple::TradeAllowed(state, 7, now, 300));
	CHECK(!Purple::TradeAllowed(state, 7, now + 299, 300));
	CHECK(Purple::TradeAllowed(state, 7, now + 300, 300));
	CHECK(Purple::TradeAllowed(state, 8, now, 300));
	CHECK(Purple::TradeAllowed(state, 7, now, 0));

	// A record with no peer or no read time is not a trade at all.
	Purple::RememberTrade(state, 0, now, now);
	Purple::RememberTrade(state, 9, 0, now);
	CHECK_EQ(state.lastSeenTrades.size(), size_t(1));

	// Round trip through state.toml, alongside an override so the array of
	// tables and the inline array can be proved to coexist.
	state.activePreset = u"work"_q;
	state.overrides.push_back({
		.peer = 42,
		.kind = Purple::OverrideKind::Show,
		.untilUnix = now + 3600,
		.startedUnix = now,
		.preset = u"work"_q,
	});
	Purple::RememberTrade(state, 11, now - 5, 0);
	const auto text = Purple::SerializeState(state);
	CHECK(text.contains(u"[[last_seen_trades]]"_q));
	const auto reloaded = Purple::ParseState(text, u"state.toml"_q);
	CHECK_EQ(reloaded.overrides.size(), size_t(1));
	CHECK(reloaded.lastSeenTrades == state.lastSeenTrades);

	// A trade whose hold ran out without an exact status is still worth
	// writing down: it is what the cooldown counts.
	CHECK_EQ(reloaded.lastSeenTrades[1].peer, int64(11));
	CHECK_EQ(reloaded.lastSeenTrades[1].wasOnlineUnix, int64(0));

	// Pruning is the caller's to run, because the serialiser has neither a
	// clock nor the settings that say how long a read stays worth showing.
	CHECK(!Purple::PruneLastSeenTrades(state, now, 3600));
	auto stale = state;
	CHECK(Purple::PruneLastSeenTrades(stale, now + 7200, 3600));
	CHECK(stale.lastSeenTrades.empty());
}

void TestTradeCooldownLeft() {
	Begin("trade cooldown left");

	auto state = Purple::State();
	const auto now = int64(1788000000);
	const auto left = [&](int64 when, int cooldown = 300) {
		return Purple::TradeCooldownLeft(state, 7, when, cooldown);
	};

	// Nothing remembered, no cooldown to serve.
	CHECK_EQ(left(now), 0);

	Purple::RememberTrade(state, 7, now, now - 10);
	CHECK_EQ(left(now), 300);
	CHECK_EQ(left(now + 120), 180);
	CHECK_EQ(left(now + 299), 1);

	// The instant it runs out, and every instant after.
	CHECK_EQ(left(now + 300), 0);
	CHECK_EQ(left(now + 9000), 0);

	// The yes/no and the countdown are the same answer asked twice, which is
	// the whole reason TradeAllowed is written in terms of this.
	for (const auto at : { now, now + 299, now + 300, now + 301 }) {
		CHECK_EQ(Purple::TradeAllowed(state, 7, at, 300), !left(at));
	}

	// A cooldown of zero is off, an unknown person owes nothing, and peer 0 is
	// not a person - all three the same answers TradeAllowed gives.
	CHECK_EQ(left(now, 0), 0);
	CHECK_EQ(Purple::TradeCooldownLeft(state, 8, now, 300), 0);
	CHECK_EQ(Purple::TradeCooldownLeft(state, 0, now, 300), 0);
	CHECK(!Purple::TradeAllowed(state, 0, now, 300));

	// A read stamped in the future is a clock that moved backwards, not a
	// cooldown that lasts as long as the jump did.
	CHECK_EQ(left(now - 5000), 0);
	CHECK(Purple::TradeAllowed(state, 7, now - 5000, 300));

	// The cooldown counts attempts rather than answers: a trade whose hold ran
	// out with no exact status still holds it open.
	auto timedOut = Purple::State();
	Purple::RememberTrade(timedOut, 9, now, 0);
	CHECK_EQ(Purple::TradeCooldownLeft(timedOut, 9, now + 60, 300), 240);
}

void TestLastSeenNote() {
	Begin("last seen note");

	using Line = Purple::LastSeenLine;
	using Reason = Purple::LastSeenReason;
	using Shape = Purple::LastSeenShape;

	auto settings = Purple::Settings();
	auto state = Purple::State();
	const auto now = int64(1788000000);
	const auto note = [&](
			Reason reason,
			Shape shape = Shape::Coarse,
			int64 when = 0) {
		return Purple::LastSeenNoteNow(
			settings,
			state,
			7,
			reason,
			shape,
			when ? when : now);
	};

	// Coarse because of our own rules, with both switches on: the offer, and a
	// tap that opens it.
	const auto tail = note(Reason::ByMe);
	CHECK(tail.line == Line::ByMeTail);
	CHECK(tail.tappable);
	CHECK_EQ(tail.wasOnlineUnix, int64(0));
	CHECK_EQ(tail.cooldownLeftSeconds, 0);

	// Coarse because of theirs, and coarse with no reason the client could
	// name: nothing true to add either way.
	CHECK(note(Reason::HiddenByThem).line == Line::Plain);
	CHECK(!note(Reason::HiddenByThem).tappable);
	CHECK(note(Reason::None).line == Line::Plain);
	CHECK(!note(Reason::None).tappable);

	// An exact time explains itself, so there is nothing to add even when the
	// reason says otherwise. "A long time ago" is not explained either, and
	// that holds even if a caller pairs it with a ByMe the mapping would never
	// have produced: it is not a coarsening, so there is nobody to blame it on.
	CHECK(note(Reason::ByMe, Shape::Exact).line == Line::Plain);
	CHECK(!note(Reason::ByMe, Shape::Exact).tappable);
	CHECK(note(Reason::None, Shape::LongAgo).line == Line::Plain);
	CHECK(!note(Reason::None, Shape::LongAgo).tappable);
	CHECK(note(Reason::ByMe, Shape::LongAgo).line == Line::Plain);
	CHECK(!note(Reason::ByMe, Shape::LongAgo).tappable);

	// reasons_p takes the tail away, and the tap with it - the tap belongs to
	// a line that is no longer drawn.
	settings.lastSeen.reasons = false;
	CHECK(note(Reason::ByMe).line == Line::Plain);
	CHECK(!note(Reason::ByMe).tappable);
	settings.lastSeen.reasons = true;

	// trade_p removes the feature's explanation and action together.
	settings.lastSeen.trade = false;
	CHECK(note(Reason::ByMe).line == Line::Plain);
	CHECK(!note(Reason::ByMe).tappable);
	settings.lastSeen.trade = true;

	// A remembered read replaces the coarse phrase outright, and carries both
	// halves of the sentence the client writes.
	Purple::RememberTrade(state, 7, now - 60, now - 900);
	const auto remembered = note(Reason::ByMe);
	CHECK(remembered.line == Line::Remembered);
	CHECK(remembered.tappable);
	CHECK_EQ(remembered.wasOnlineUnix, now - 900);
	CHECK_EQ(remembered.readAtUnix, now - 60);

	// The cooldown is counted from the read whatever the line says, because it
	// is the sheet's number and the sheet is what a tap opens.
	CHECK_EQ(remembered.cooldownLeftSeconds, 240);
	CHECK_EQ(note(Reason::ByMe, Shape::Coarse, now + 239).cooldownLeftSeconds, 1);
	CHECK_EQ(note(Reason::ByMe, Shape::Coarse, now + 240).cooldownLeftSeconds, 0);

	// Not gated on reasons_p: this is not the fork explaining a status, it is
	// the fork showing what a trade the user asked for came back with. The tap
	// follows the line rather than the switch, which is what makes a second
	// trade reachable at all.
	settings.lastSeen.reasons = false;
	CHECK(note(Reason::ByMe).line == Line::Remembered);
	CHECK(note(Reason::ByMe).tappable);
	settings.lastSeen.reasons = true;

	// Disabling future peeks keeps a remembered result visible, but inert.
	settings.lastSeen.trade = false;
	const auto disabled = note(Reason::ByMe);
	CHECK(disabled.line == Line::Remembered);
	CHECK(!disabled.tappable);
	CHECK_EQ(disabled.wasOnlineUnix, now - 900);
	CHECK_EQ(disabled.readAtUnix, now - 60);
	settings.lastSeen.trade = true;

	// Shown whatever the reason has become, since it is a moment that was
	// really read - but tappable only while there is something left to trade
	// for. They have changed their own privacy since.
	CHECK(note(Reason::HiddenByThem).line == Line::Remembered);
	CHECK(!note(Reason::HiddenByThem).tappable);
	CHECK(note(Reason::None).line == Line::Remembered);
	CHECK(!note(Reason::None).tappable);

	// An exact status outranks the memory: the app already has the real time,
	// and it is a fresher one than the trade brought back.
	CHECK(note(Reason::None, Shape::Exact).line == Line::Plain);
	CHECK(!note(Reason::None, Shape::Exact).tappable);
	CHECK_EQ(note(Reason::None, Shape::Exact).wasOnlineUnix, int64(0));

	// "A long time ago" does NOT outrank it. What gates the remembered line is
	// the age of the memory, not the shape of the status underneath: a read is
	// still a real moment that was really read, and their status having gone
	// quiet since is when it is worth the most, because it is now the only
	// moment anybody has.
	const auto quiet = note(Reason::None, Shape::LongAgo);
	CHECK(quiet.line == Line::Remembered);
	CHECK_EQ(quiet.wasOnlineUnix, now - 900);
	CHECK_EQ(quiet.readAtUnix, now - 60);
	CHECK_EQ(quiet.cooldownLeftSeconds, 240);

	// Not tappable, and trade_p being on is not enough to make it so: the
	// reason for "a long time ago" is None, so the tap rule that already covers
	// a reason gone from ByMe covers this too. They have gone quiet or shut us
	// out, and neither is something the other half of a trade buys back.
	CHECK(settings.lastSeen.trade);
	CHECK(!quiet.tappable);

	// And not gated on reasons_p either, for the same reason no remembered line
	// is: it is the answer to a question the user asked out loud.
	settings.lastSeen.reasons = false;
	CHECK(note(Reason::None, Shape::LongAgo).line == Line::Remembered);
	CHECK(!note(Reason::None, Shape::LongAgo).tappable);
	settings.lastSeen.reasons = true;

	// The memory's own age is the whole of the gate. One second inside the
	// window it is still shown over "a long time ago"; one second outside, the
	// line is Plain - there is no tail to fall back to, because there is
	// nothing about "a long time ago" to explain.
	const auto lastMoment = now - 60 + settings.lastSeen.tradeRememberSeconds;
	CHECK(note(Reason::None, Shape::LongAgo, lastMoment - 1).line
		== Line::Remembered);
	CHECK(note(Reason::None, Shape::LongAgo, lastMoment).line == Line::Plain);

	// No memory at all and nothing to say about the status: Plain either way
	// the explanations are switched.
	auto blank = Purple::State();
	const auto nothing = [&](Shape shape) {
		return Purple::LastSeenNoteNow(
			settings,
			blank,
			7,
			Reason::None,
			shape,
			now);
	};
	CHECK(nothing(Shape::LongAgo).line == Line::Plain);
	CHECK(!nothing(Shape::LongAgo).tappable);
	CHECK_EQ(nothing(Shape::LongAgo).cooldownLeftSeconds, 0);
	settings.lastSeen.reasons = false;
	CHECK(nothing(Shape::LongAgo).line == Line::Plain);
	CHECK(!nothing(Shape::LongAgo).tappable);
	settings.lastSeen.reasons = true;

	// Past trade_remember the record stops being news and the line falls back
	// to the tail, offer and all.
	const auto later = now + settings.lastSeen.tradeRememberSeconds;
	CHECK(note(Reason::ByMe, Shape::Coarse, later).line == Line::ByMeTail);
	CHECK(note(Reason::ByMe, Shape::Coarse, later).tappable);
	CHECK_EQ(note(Reason::ByMe, Shape::Coarse, later).cooldownLeftSeconds, 0);

	// A trade whose hold ran out with no exact status is not a moment to show,
	// so the line is the tail again - but it is still an attempt, so the
	// cooldown it started is still running.
	auto timedOut = Purple::State();
	Purple::RememberTrade(timedOut, 7, now, 0);
	const auto after = Purple::LastSeenNoteNow(
		settings,
		timedOut,
		7,
		Reason::ByMe,
		Shape::Coarse,
		now + 60);
	CHECK(after.line == Line::ByMeTail);
	CHECK(after.tappable);
	CHECK_EQ(after.wasOnlineUnix, int64(0));
	CHECK_EQ(after.cooldownLeftSeconds, 240);
}

[[nodiscard]] Purple::Event Ev(
		int64 ms,
		Purple::EventKind kind,
		Purple::PeerIdValue dialog = 0,
		const QString &preset = QString()) {
	auto result = Purple::Event();
	result.unixMs = ms;
	result.kind = kind;
	result.dialogId = dialog;
	result.preset = preset;
	return result;
}

void TestScreenTimeSettings() {
	Begin("screen time settings");

	// Off, and with the plan's thresholds, until the file says otherwise:
	// nothing should start keeping a log of what you looked at because a
	// version number moved.
	const auto silent = Parse(u"[presets.work]\nlist_order = []\n"_q);
	CHECK(silent.ok());
	CHECK(!silent.settings.screenTime.enabled);
	CHECK_EQ(silent.settings.screenTime.actionSpanSeconds, 3);
	CHECK_EQ(silent.settings.screenTime.activeGapSeconds, 30);
	CHECK_EQ(silent.settings.screenTime.idleAfterSeconds, 60);
	CHECK_EQ(silent.settings.screenTime.retentionDays, 90);
	CHECK(silent.settings.screenTime.budgets.empty());

	const auto parsed = Parse(uR"(
[presets.work]
list_order = []

[screen_time]
enabled_p = true
action_span = "5s"
active_gap = "20s"
idle_after = "2m"
retention_days = 30

[[screen_time.budgets]]
target = "chat:7"
per_day = "30m"
mode = "hard"
snooze = "10m"
snoozes_per_day = 1

[[screen_time.budgets]]
target = "kind:groups"
per_day = "2h"

[[screen_time.budgets]]
target = "preset:work"
per_day = "1h"
mode = "soft"

[[screen_time.budgets]]
target = "all"
per_day = "4h"
)"_q);
	CHECK(parsed.ok());
	CHECK(!WarnsAbout(parsed, u"screen_time"_q));
	const auto &screen = parsed.settings.screenTime;
	CHECK(screen.enabled);
	CHECK_EQ(screen.actionSpanSeconds, 5);
	CHECK_EQ(screen.activeGapSeconds, 20);
	CHECK_EQ(screen.idleAfterSeconds, 120);
	CHECK_EQ(screen.retentionDays, 30);
	CHECK_EQ(screen.budgets.size(), size_t(4));

	CHECK(screen.budgets[0].kind == Purple::BudgetTarget::Chat);
	CHECK_EQ(screen.budgets[0].chat, int64(7));
	CHECK_EQ(screen.budgets[0].perDaySeconds, 30 * 60);
	CHECK(screen.budgets[0].mode == Purple::BudgetMode::Hard);
	CHECK_EQ(screen.budgets[0].snoozeSeconds, 600);
	CHECK_EQ(screen.budgets[0].snoozesPerDay, 1);

	// Everything not said takes the default: soft, five minutes, twice.
	CHECK(screen.budgets[1].kind == Purple::BudgetTarget::Kind);
	CHECK(screen.budgets[1].chatKind == Purple::ScreenTimeKind::Group);
	CHECK(screen.budgets[1].mode == Purple::BudgetMode::Soft);
	CHECK_EQ(screen.budgets[1].snoozeSeconds, 5 * 60);
	CHECK_EQ(screen.budgets[1].snoozesPerDay, 2);

	CHECK(screen.budgets[2].kind == Purple::BudgetTarget::Preset);
	CHECK_EQ(screen.budgets[2].preset, u"work"_q);
	CHECK(screen.budgets[3].kind == Purple::BudgetTarget::All);
	CHECK_EQ(screen.budgets[3].perDaySeconds, 4 * 3600);

	// A budget nobody can act on is skipped with a warning, and the ones
	// around it are unaffected - the same rule every list in the file follows.
	const auto broken = Parse(uR"(
[[screen_time.budgets]]
target = "chat:not-a-number"
per_day = "30m"

[[screen_time.budgets]]
target = "sideways"
per_day = "30m"

[[screen_time.budgets]]
target = "kind:postcards"
per_day = "30m"

[[screen_time.budgets]]
target = "all"
per_day = "soon"

[[screen_time.budgets]]
per_day = "30m"

[[screen_time.budgets]]
target = "all"
per_day = "10m"
)"_q);
	CHECK(broken.ok());
	CHECK_EQ(broken.settings.screenTime.budgets.size(), size_t(1));
	CHECK_EQ(broken.settings.screenTime.budgets[0].perDaySeconds, 600);
	CHECK_EQ(int(broken.warnings.size()), 5);

	const auto days = Parse(u"[screen_time]\nretention_days = -1\n"_q);
	CHECK_EQ(days.settings.screenTime.retentionDays, 90);
	CHECK_EQ(int(days.warnings.size()), 1);

	// The four real kind spellings are the ones a list already uses, so
	// `kind:groups' in a budget and `kinds = ["groups"]' in a list agree.
	CHECK(Purple::ParseScreenTimeKind(u"groups"_q)
		== Purple::ScreenTimeKind::Group);
	CHECK(Purple::ParseScreenTimeKind(u" GROUP "_q)
		== Purple::ScreenTimeKind::Group);
	CHECK(Purple::ParseScreenTimeKind(u"elsewhere"_q)
		== Purple::ScreenTimeKind::Elsewhere);
	CHECK(!Purple::ParseScreenTimeKind(u"postcards"_q).has_value());
	CHECK(Purple::ScreenTimeKindFor(Purple::ChatKind::Bot)
		== Purple::ScreenTimeKind::Bot);
	for (const auto value : {
			Purple::ScreenTimeKind::Private,
			Purple::ScreenTimeKind::Group,
			Purple::ScreenTimeKind::Channel,
			Purple::ScreenTimeKind::Bot,
			Purple::ScreenTimeKind::Elsewhere }) {
		CHECK(Purple::ParseScreenTimeKind(Purple::ScreenTimeKindName(value))
			== value);
	}
	for (const auto value : {
			Purple::BudgetMode::Soft,
			Purple::BudgetMode::Hard }) {
		CHECK(Purple::ParseBudgetMode(Purple::BudgetModeName(value)) == value);
	}
}

void TestScreenTimeLog() {
	Begin("screen time log");

	auto event = Purple::Event();
	event.unixMs = 1788000000000;
	event.kind = Purple::EventKind::Open;
	event.dialogId = -100500;
	event.chatKind = Purple::ScreenTimeKind::Channel;
	event.preset = u"deep work"_q;
	event.action = QString();
	event.hidden = true;

	const auto line = Purple::FormatEvent(event);
	CHECK_EQ(line.count(QChar('\t')), 6);
	const auto back = Purple::ParseEventLine(line);
	CHECK(back.has_value());
	CHECK(*back == event);

	// A tab in a name the user typed is flattened rather than escaped: a line
	// that cannot be split takes the rest of the history with it.
	auto tabbed = event;
	tabbed.preset = u"deep\twork"_q;
	const auto flattened = Purple::ParseEventLine(
		Purple::FormatEvent(tabbed));
	CHECK(flattened.has_value());
	CHECK_EQ(flattened->preset, u"deep work"_q);

	// Every kind round-trips by name, so a log written by one build reads in
	// another.
	for (const auto kind : {
			Purple::EventKind::Open,
			Purple::EventKind::Close,
			Purple::EventKind::Action,
			Purple::EventKind::Idle,
			Purple::EventKind::Resume,
			Purple::EventKind::Preset,
			Purple::EventKind::Foreground,
			Purple::EventKind::Background }) {
		CHECK(Purple::ParseEventKind(Purple::EventKindName(kind)) == kind);
	}

	// A line that cannot be read is skipped, not fought over: the log is
	// append-only and a truncated last line after a crash is expected.
	CHECK(!Purple::ParseEventLine(QString()).has_value());
	CHECK(!Purple::ParseEventLine(u"nonsense"_q).has_value());
	CHECK(!Purple::ParseEventLine(
		u"abc\topen\t0\tprivate\t\t\t0"_q).has_value());
	CHECK(!Purple::ParseEventLine(
		u"1788000000000\tsideways\t0\tprivate\t\t\t0"_q).has_value());

	// Six fields is the shape this had before `hidden' existed, and it still
	// reads - history is the whole point of keeping raw events.
	const auto older = Purple::ParseEventLine(
		u"1788000000000\topen\t5\tprivate\twork\t"_q);
	CHECK(older.has_value());
	CHECK(!older->hidden);
	CHECK_EQ(older->dialogId, int64(5));

	const auto log = u"%1\nnot an event at all\n\n%2\n"_q
		.arg(Purple::FormatEvent(event))
		.arg(Purple::FormatEvent(tabbed));
	CHECK_EQ(Purple::ParseEventLog(log).size(), size_t(2));
}

void TestScreenTimeSessions() {
	Begin("screen time sessions");

	const auto settings = Purple::ScreenTime();
	const auto t0 = int64(1788000000000);
	const auto s = [](int seconds) { return int64(seconds) * 1000; };
	using Kind = Purple::EventKind;

	// A lone action counts only its own span. The rest of the session is
	// reading, which is time but not active time.
	auto events = std::vector<Purple::Event>{
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + s(10), Kind::Action, 5, u"work"_q),
		Ev(t0 + s(60), Kind::Close, 5, u"work"_q),
	};
	auto sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions.size(), size_t(1));
	CHECK_EQ(sessions[0].totalMs(), s(60));
	CHECK_EQ(sessions[0].activeMs, s(3));
	CHECK_EQ(sessions[0].dialogId, int64(5));
	CHECK_EQ(sessions[0].preset, u"work"_q);

	// Two actions inside active_gap: the whole gap counts, plus the last
	// action's own span. This is what makes a conversation read as one stretch
	// of active time rather than as a row of three-second spikes.
	events = {
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + s(10), Kind::Action, 5, u"work"_q),
		Ev(t0 + s(30), Kind::Action, 5, u"work"_q),
		Ev(t0 + s(60), Kind::Close, 5, u"work"_q),
	};
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions.size(), size_t(1));
	CHECK_EQ(sessions[0].activeMs, s(23));

	// Outside the gap they are two lone actions again.
	events[2].unixMs = t0 + s(50);
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions[0].activeMs, s(6));

	// Active time never outruns the session it is inside: send and close
	// immediately and you were active for the moment you were there.
	events = {
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + s(10), Kind::Action, 5, u"work"_q),
		Ev(t0 + s(11), Kind::Close, 5, u"work"_q),
	};
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions[0].activeMs, s(1));

	// Idle pauses the session, and the pause is stamped back to where the
	// input actually stopped - idle_after before the recorder noticed - so a
	// changed threshold re-derives the same log differently.
	events = {
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + s(120), Kind::Idle, 5, u"work"_q),
		Ev(t0 + s(200), Kind::Resume, 5, u"work"_q),
		Ev(t0 + s(260), Kind::Close, 5, u"work"_q),
	};
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions.size(), size_t(1));
	CHECK_EQ(sessions[0].idleMs, s(140));
	CHECK_EQ(sessions[0].totalMs(), s(120));

	auto slower = settings;
	slower.idleAfterSeconds = 30;
	sessions = Purple::DeriveSessions(events, slower);
	CHECK_EQ(sessions[0].idleMs, s(110));
	CHECK_EQ(sessions[0].totalMs(), s(150));

	// An idle nobody resumed from runs to the end of the session.
	events.erase(events.begin() + 2);
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions[0].idleMs, s(200));
	CHECK_EQ(sessions[0].totalMs(), s(60));

	// A preset event cuts the session in two, so every second of it has
	// exactly one preset - and the chat carries across the cut.
	events = {
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + s(10), Kind::Action, 5, u"work"_q),
		Ev(t0 + s(60), Kind::Preset, 0, u"home"_q),
		Ev(t0 + s(120), Kind::Close, 5, u"home"_q),
	};
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions.size(), size_t(2));
	CHECK_EQ(sessions[0].preset, u"work"_q);
	CHECK_EQ(sessions[0].totalMs(), s(60));
	CHECK_EQ(sessions[0].activeMs, s(3));
	CHECK_EQ(sessions[1].preset, u"home"_q);
	CHECK_EQ(sessions[1].dialogId, int64(5));
	CHECK_EQ(sessions[1].totalMs(), s(60));
	CHECK_EQ(sessions[1].activeMs, int64(0));

	// Going to the background ends the session - a chat you cannot see is not
	// screen time - and coming back does not start one on its own.
	events = {
		Ev(t0, Kind::Foreground),
		Ev(t0 + s(1), Kind::Open, 5, u"work"_q),
		Ev(t0 + s(31), Kind::Background),
		Ev(t0 + s(61), Kind::Foreground),
		Ev(t0 + s(61), Kind::Open, 5, u"work"_q),
		Ev(t0 + s(91), Kind::Close, 5, u"work"_q),
	};
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions.size(), size_t(2));
	CHECK_EQ(sessions[0].totalMs(), s(30));
	CHECK_EQ(sessions[1].totalMs(), s(30));

	// An Open with nothing closed before it is the ordinary case on a phone,
	// and a session still open at the end of the log ends where the log does.
	events = {
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + s(20), Kind::Open, 6, u"work"_q),
		Ev(t0 + s(50), Kind::Action, 6, u"work"_q),
	};
	sessions = Purple::DeriveSessions(events, settings);
	CHECK_EQ(sessions.size(), size_t(2));
	CHECK_EQ(sessions[0].dialogId, int64(5));
	CHECK_EQ(sessions[0].totalMs(), s(20));
	CHECK_EQ(sessions[1].dialogId, int64(6));
	CHECK_EQ(sessions[1].totalMs(), s(30));

	CHECK(Purple::DeriveSessions({}, settings).empty());
}

void TestScreenTimePeeks() {
	Begin("screen time peeks");

	const auto t0 = int64(1788000000000);
	const auto s = [](int seconds) { return int64(seconds) * 1000; };
	const auto m = [&](int minutes) { return s(minutes * 60); };
	using Kind = Purple::EventKind;

	// The pair reads back off a line like every other kind, which is what lets
	// a log written by one app be read by the other.
	CHECK_EQ(Purple::EventKindName(Kind::Peek), u"peek"_q);
	CHECK_EQ(Purple::EventKindName(Kind::PeekEnd), u"peek_end"_q);
	CHECK(Purple::ParseEventKind(u"peek"_q) == Kind::Peek);
	CHECK(Purple::ParseEventKind(u"peek_end"_q) == Kind::PeekEnd);
	CHECK(Purple::ParseEventLine(
		Purple::FormatEvent(Ev(t0, Kind::Peek))) == Ev(t0, Kind::Peek));

	// Four peeks and twenty-three minutes, which is the line this is for.
	auto events = std::vector<Purple::Event>{
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + m(1), Kind::Peek),
		Ev(t0 + m(6), Kind::PeekEnd),
		Ev(t0 + m(20), Kind::Peek),
		Ev(t0 + m(30), Kind::PeekEnd),
		Ev(t0 + m(40), Kind::Peek),
		Ev(t0 + m(45), Kind::PeekEnd),
		Ev(t0 + m(50), Kind::Peek),
		Ev(t0 + m(53), Kind::PeekEnd),
		Ev(t0 + m(60), Kind::Close, 5, u"work"_q),
	};
	auto peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks.size(), size_t(4));
	CHECK_EQ(peeks[0].startMs, t0 + m(1));
	CHECK_EQ(peeks[0].endMs, t0 + m(6));
	auto usage = Purple::PeekUsageIn(peeks, t0, t0 + m(60));
	CHECK_EQ(usage.count, 4);
	CHECK_EQ(usage.totalMs, m(23));

	// Peeking is not the same question as the time spent in hidden chats: the
	// sessions are untouched by either event, because the same chat was in
	// front of you throughout.
	const auto sessions = Purple::DeriveSessions(events, Purple::ScreenTime());
	CHECK_EQ(sessions.size(), size_t(1));
	CHECK_EQ(sessions[0].totalMs(), m(60));

	// A peek still running at the end of the log ends at the last thing we
	// know happened, exactly as an unfinished session does.
	events = {
		Ev(t0, Kind::Open, 5, u"work"_q),
		Ev(t0 + m(1), Kind::Peek),
		Ev(t0 + m(11), Kind::Action, 5, u"work"_q),
	};
	peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks.size(), size_t(1));
	CHECK_EQ(peeks[0].endMs, t0 + m(11));

	// An app killed while a peek ran leaves a run with no end in the log, and
	// the deadline the Peek carried is what stops it swallowing the hours the
	// app spent dead.
	const auto peekAt = [&](int64 ms, int64 deadline) {
		auto result = Ev(ms, Kind::Peek);
		result.action = QString::number(deadline);
		return result;
	};
	events = {
		Ev(t0, Kind::Open, 5, u"work"_q),
		peekAt(t0 + m(1), t0 + m(6)),
		Ev(t0 + m(2), Kind::Background),
		Ev(t0 + m(400), Kind::Foreground),
	};
	peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks.size(), size_t(1));
	CHECK_EQ(peeks[0].endMs, t0 + m(6));

	// A deadline the log never reached is no bound at all: the run still ends
	// at the last thing we know happened.
	events = {
		peekAt(t0, t0 + m(60)),
		Ev(t0 + m(10), Kind::Foreground),
	};
	peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks[0].endMs, t0 + m(10));

	// An extension moves it, and the later deadline is the one that binds -
	// which is why a Peek is written whenever the deadline moves and not only
	// when a peek starts.
	events = {
		peekAt(t0, t0 + m(5)),
		peekAt(t0 + m(4), t0 + m(9)),
		Ev(t0 + m(400), Kind::Foreground),
	};
	peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks.size(), size_t(1));
	CHECK_EQ(peeks[0].startMs, t0);
	CHECK_EQ(peeks[0].endMs, t0 + m(9));

	// A peek with no clock on it carries no deadline and is bounded by nothing,
	// which is right: that one really does run until somebody stops it.
	events = {
		Ev(t0, Kind::Peek),
		Ev(t0 + m(400), Kind::Foreground),
	};
	peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks[0].endMs, t0 + m(400));

	// An end says so whatever the deadline said: a peek stopped by hand ended
	// when it was stopped, and one extended past its deadline ran past it.
	events = {
		peekAt(t0, t0 + m(5)),
		Ev(t0 + m(2), Kind::PeekEnd),
		Ev(t0 + m(400), Kind::Foreground),
	};
	peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks.size(), size_t(1));
	CHECK_EQ(peeks[0].endMs, t0 + m(2));

	// A second Peek with no end between them is the app having been restarted
	// while the same peek ran, so it carries on rather than counting twice.
	events = {
		Ev(t0, Kind::Peek),
		Ev(t0 + m(5), Kind::Peek),
		Ev(t0 + m(10), Kind::PeekEnd),
	};
	peeks = Purple::DerivePeeks(events);
	CHECK_EQ(peeks.size(), size_t(1));
	CHECK_EQ(peeks[0].startMs, t0);
	CHECK_EQ(peeks[0].endMs, t0 + m(10));

	// An end with nothing open is what the tail of a pruned log looks like.
	peeks = Purple::DerivePeeks({ Ev(t0, Kind::PeekEnd) });
	CHECK(peeks.empty());
	CHECK(Purple::DerivePeeks({}).empty());

	// Out of order in the file, in order here: the log is appended to from
	// more than one place.
	peeks = Purple::DerivePeeks({
		Ev(t0 + m(10), Kind::PeekEnd),
		Ev(t0, Kind::Peek),
	});
	CHECK_EQ(peeks.size(), size_t(1));
	CHECK_EQ(peeks[0].startMs, t0);

	// A peek across the edge of a window counts in both, with the part that
	// fell inside each - the way a chat left open across midnight does.
	peeks = { Purple::PeekRun{ t0 - m(2), t0 + m(3) } };
	usage = Purple::PeekUsageIn(peeks, t0, t0 + m(60));
	CHECK_EQ(usage.count, 1);
	CHECK_EQ(usage.totalMs, m(3));
	usage = Purple::PeekUsageIn(peeks, t0 - m(60), t0);
	CHECK_EQ(usage.count, 1);
	CHECK_EQ(usage.totalMs, m(2));

	// Half-open at both ends, so two neighbouring windows cannot both claim
	// the moment they meet: a peek that ended exactly as the window opened is
	// the window before's.
	peeks = { Purple::PeekRun{ t0 - m(5), t0 } };
	usage = Purple::PeekUsageIn(peeks, t0, t0 + m(60));
	CHECK_EQ(usage.count, 0);
	CHECK_EQ(usage.totalMs, int64(0));

	// One with no length at all - a tap taken back inside the same
	// millisecond - still counts as a peek, because it was one.
	peeks = { Purple::PeekRun{ t0, t0 } };
	usage = Purple::PeekUsageIn(peeks, t0, t0 + m(60));
	CHECK_EQ(usage.count, 1);
	CHECK_EQ(usage.totalMs, int64(0));
	usage = Purple::PeekUsageIn(peeks, t0 - m(60), t0);
	CHECK_EQ(usage.count, 0);

	// An empty window is an empty answer rather than a negative one.
	usage = Purple::PeekUsageIn(peeks, t0 + m(60), t0);
	CHECK_EQ(usage.count, 0);
	CHECK_EQ(usage.totalMs, int64(0));
}

void TestScreenTimeTotals() {
	Begin("screen time totals");

	// UTC rather than the machine's zone: a day boundary is a local-time
	// question, and a test that asked the machine would answer differently in
	// two places.
	const auto zone = QTimeZone::utc();
	const auto at = [&](int year, int month, int day, int hour, int minute) {
		return QDateTime(QDate(year, month, day), QTime(hour, minute), zone)
			.toMSecsSinceEpoch();
	};
	const auto minutes = [](int count) { return int64(count) * 60 * 1000; };

	auto first = Purple::Session();
	first.startMs = at(2026, 8, 31, 10, 0);
	first.endMs = at(2026, 8, 31, 10, 30);
	first.dialogId = 1;
	first.chatKind = Purple::ScreenTimeKind::Private;
	first.preset = u"work"_q;
	first.activeMs = minutes(10);

	auto second = Purple::Session();
	second.startMs = at(2026, 9, 1, 10, 30);
	second.endMs = at(2026, 9, 1, 11, 30);
	second.dialogId = 2;
	second.chatKind = Purple::ScreenTimeKind::Group;
	second.preset = u"home"_q;
	second.activeMs = minutes(20);
	second.hidden = true;

	const auto sessions = std::vector<Purple::Session>{ first, second };
	const auto from = at(2026, 8, 31, 0, 0);
	const auto to = at(2026, 9, 2, 0, 0);

	const auto totals = Purple::RangeTotals(sessions, from, to);
	CHECK_EQ(totals.totalMs, minutes(90));
	CHECK_EQ(totals.activeMs, minutes(30));

	// Time in a chat the preset was hiding is part of the total, not on top
	// of it - it is the "while peeking" number.
	CHECK_EQ(totals.hiddenMs, minutes(60));
	CHECK_EQ(totals.chats.size(), size_t(2));
	CHECK_EQ(totals.chats[0].dialogId, int64(2));
	CHECK_EQ(totals.chats[0].totalMs, minutes(60));
	CHECK_EQ(totals.chats[1].dialogId, int64(1));
	CHECK_EQ(totals.kinds.size(), size_t(2));
	CHECK(totals.kinds[0].chatKind == Purple::ScreenTimeKind::Group);
	CHECK_EQ(totals.presets.size(), size_t(2));
	CHECK_EQ(totals.presets[0].preset, u"home"_q);
	CHECK_EQ(totals.presets[1].preset, u"work"_q);

	// Days: the month boundary falls between the two, so they never land in
	// one bucket however close together they are.
	auto buckets = Purple::Buckets(
		sessions,
		from,
		to,
		Purple::BucketUnit::Day,
		zone);
	CHECK_EQ(buckets.size(), size_t(2));
	CHECK_EQ(buckets[0].label, u"2026-08-31"_q);
	CHECK_EQ(buckets[0].totalMs, minutes(30));
	CHECK_EQ(buckets[1].label, u"2026-09-01"_q);
	CHECK_EQ(buckets[1].totalMs, minutes(60));
	CHECK_EQ(buckets[1].activeMs, minutes(20));

	buckets = Purple::Buckets(
		sessions,
		from,
		to,
		Purple::BucketUnit::Month,
		zone);
	CHECK_EQ(buckets.size(), size_t(2));
	CHECK_EQ(buckets[0].label, u"2026-08"_q);
	CHECK_EQ(buckets[0].totalMs, minutes(30));
	CHECK_EQ(buckets[1].label, u"2026-09"_q);
	CHECK_EQ(buckets[1].totalMs, minutes(60));

	// A week runs Monday to Monday whatever the range does, so the last day of
	// August and the first of September - a Monday and the Tuesday after it -
	// are the same week even though they are not the same month.
	buckets = Purple::Buckets(
		sessions,
		from,
		to,
		Purple::BucketUnit::Week,
		zone);
	CHECK_EQ(buckets.size(), size_t(1));
	CHECK_EQ(buckets[0].label, u"2026-W36"_q);
	CHECK_EQ(buckets[0].totalMs, minutes(90));

	// Hour of day folds every day in the range onto one clock, and splits a
	// session across the hour boundary it crosses rather than filing all of it
	// under the hour it began in.
	buckets = Purple::Buckets(
		sessions,
		from,
		to,
		Purple::BucketUnit::HourOfDay,
		zone);
	CHECK_EQ(buckets.size(), size_t(24));
	CHECK_EQ(buckets[10].label, u"10"_q);
	CHECK_EQ(buckets[10].totalMs, minutes(60));
	CHECK_EQ(buckets[11].totalMs, minutes(30));
	CHECK_EQ(buckets[9].totalMs, int64(0));

	// The heat map is the same split, kept apart by weekday: 2026-08-31 is a
	// Monday and the day after it a Tuesday.
	const auto heat = Purple::HeatMapFor(sessions, from, to, zone);
	CHECK_EQ(heat.total(1, 10), minutes(30));
	CHECK_EQ(heat.total(2, 10), minutes(30));
	CHECK_EQ(heat.total(2, 11), minutes(30));
	CHECK_EQ(heat.total(3, 10), int64(0));
	CHECK_EQ(heat.active(2, 10), minutes(10));
	CHECK_EQ(heat.total(0, 10), int64(0));
	CHECK_EQ(heat.total(8, 10), int64(0));

	// Against the range of the same length immediately before it, which is
	// what "up 100% on yesterday" means.
	const auto compare = Purple::Compare(
		sessions,
		at(2026, 9, 1, 0, 0),
		at(2026, 9, 2, 0, 0));
	CHECK_EQ(compare.current.totalMs, minutes(60));
	CHECK_EQ(compare.previous.totalMs, minutes(30));
	CHECK_EQ(compare.deltaMs, minutes(30));
	CHECK(compare.changePercent.has_value());
	CHECK_EQ(*compare.changePercent, 100);

	// Nothing to compare against is not zero percent: there is no percentage
	// change from nothing, and any number shown there would be invented.
	const auto alone = Purple::Compare(
		sessions,
		at(2026, 8, 31, 0, 0),
		at(2026, 9, 1, 0, 0));
	CHECK(!alone.changePercent.has_value());
	CHECK_EQ(alone.deltaMs, minutes(30));
}

void TestScreenTimeBudgets() {
	Begin("screen time budgets");

	const auto zone = QTimeZone::utc();
	const auto at = [&](int year, int month, int day, int hour, int minute) {
		return QDateTime(QDate(year, month, day), QTime(hour, minute), zone)
			.toMSecsSinceEpoch();
	};
	const auto parsed = Parse(uR"(
[presets.work]
list_order = []

[screen_time]
enabled_p = true

[[screen_time.budgets]]
target = "chat:7"
per_day = "30m"
mode = "hard"
snooze = "5m"
snoozes_per_day = 2

[[screen_time.budgets]]
target = "kind:groups"
per_day = "2h"

[[screen_time.budgets]]
target = "preset:work"
per_day = "1h"

[[screen_time.budgets]]
target = "chat:7"
per_day = "10m"
mode = "hard"
snoozes_per_day = 0
)"_q);
	CHECK(parsed.ok());
	CHECK(!WarnsAbout(parsed, u"screen_time"_q));
	const auto &screen = parsed.settings.screenTime;

	auto open = Ev(
		at(2026, 9, 1, 10, 0),
		Purple::EventKind::Open,
		7,
		u"work"_q);
	open.chatKind = Purple::ScreenTimeKind::Private;
	const auto events = std::vector<Purple::Event>{
		open,
		Ev(at(2026, 9, 1, 10, 40), Purple::EventKind::Close, 7, u"work"_q),
	};

	const auto ledger = Purple::BudgetLedger(
		events,
		screen,
		QDate(2026, 9, 1),
		zone);
	CHECK_EQ(ledger.size(), size_t(4));
	CHECK_EQ(ledger[0].index, 0);
	CHECK_EQ(ledger[0].spentMs, int64(40) * 60 * 1000);
	CHECK_EQ(ledger[0].perDayMs, int64(30) * 60 * 1000);
	CHECK(ledger[0].reached);

	// A budget for something else has spent nothing and is not reached.
	CHECK_EQ(ledger[1].spentMs, int64(0));
	CHECK(!ledger[1].reached);

	// The preset budget counts the same forty minutes, because the session ran
	// under it - one session can be inside several budgets at once.
	CHECK_EQ(ledger[2].spentMs, int64(40) * 60 * 1000);
	CHECK(!ledger[2].reached);

	// Another day sees nothing of it.
	const auto other = Purple::BudgetLedger(
		events,
		screen,
		QDate(2026, 9, 2),
		zone);
	CHECK_EQ(other[0].spentMs, int64(0));
	CHECK(!other[0].reached);

	// The cover is a hard budget's, and only while snoozes are left.
	CHECK(Purple::CoverAllowed(0, screen.budgets[0]));
	CHECK(Purple::CoverAllowed(1, screen.budgets[0]));
	CHECK(!Purple::CoverAllowed(2, screen.budgets[0]));

	// A soft budget never puts one up, and a hard one that offers no snooze is
	// absolute.
	CHECK(!Purple::CoverAllowed(0, screen.budgets[1]));
	CHECK(!Purple::CoverAllowed(0, screen.budgets[3]));

	// Retention drops what is past it and keeps the order of what is left. A
	// retention of zero keeps everything, like every other zero here.
	const auto now = at(2026, 9, 1, 12, 0);
	const auto day = int64(24) * 60 * 60 * 1000;
	const auto log = std::vector<Purple::Event>{
		Ev(now - 100 * day, Purple::EventKind::Open, 1),
		Ev(now - 89 * day, Purple::EventKind::Open, 2),
		Ev(now - day, Purple::EventKind::Open, 3),
	};
	const auto kept = Purple::Prune(log, now, 90);
	CHECK_EQ(kept.size(), size_t(2));
	CHECK_EQ(kept[0].dialogId, int64(2));
	CHECK_EQ(kept[1].dialogId, int64(3));
	CHECK_EQ(Purple::Prune(log, now, 0).size(), size_t(3));
}

void TestFormatSpan() {
	Begin("format span");

	const auto span = [](int64 seconds) {
		return Purple::FormatSpan(seconds * 1000);
	};

	// Nothing, less than nothing, and less than a second all read the same. A
	// negative span is a clock that moved rather than negative time, and a
	// bare "0" would be the one bar on a chart with no unit beside it.
	CHECK_EQ(Purple::FormatSpan(0), u"0 s"_q);
	CHECK_EQ(Purple::FormatSpan(-5000), u"0 s"_q);
	CHECK_EQ(Purple::FormatSpan(999), u"0 s"_q);

	// Seconds, but only below a minute.
	CHECK_EQ(span(48), u"48 s"_q);
	CHECK_EQ(span(59), u"59 s"_q);
	CHECK_EQ(span(60), u"1 m"_q);

	// Once there is a minute to report, the seconds are noise on a number
	// nobody compares that closely.
	CHECK_EQ(span(59 * 60 + 59), u"59 m"_q);
	CHECK_EQ(span(61), u"1 m"_q);

	// A unit that is zero is left out rather than padded, and the unit letter
	// beside every number is what keeps that unambiguous.
	CHECK_EQ(span(60 * 60), u"1 h"_q);
	CHECK_EQ(span(60 * 60 + 18 * 60), u"1 h 18 m"_q);
	CHECK_EQ(span(23 * 3600 + 59 * 60), u"23 h 59 m"_q);

	// The day unit, which is the whole point: a phone left alone over a
	// weekend used to report "51 h 2 m" and leave the reader to divide.
	CHECK_EQ(span(24 * 3600), u"1 d"_q);
	CHECK_EQ(span(97320), u"1 d 3 h 2 m"_q);
	CHECK_EQ(span(24 * 3600 + 120), u"1 d 2 m"_q);
	CHECK_EQ(span(48 * 3600), u"2 d"_q);
	CHECK_EQ(span(51 * 3600 + 120), u"2 d 3 h 2 m"_q);
}

void TestNestedWindows() {
	Begin("nested schedule windows");

	// 2026-08-17 is a Monday, so dayOfWeek() runs 1..7 across that week.
	const auto at = [](int weekday, int hour, int minute) {
		return QDateTime(
			QDate(2026, 8, 16 + weekday),
			QTime(hour, minute));
	};
	const auto rule = [](
			std::vector<int> days,
			int from,
			int till,
			const QString &preset) {
		auto result = Purple::ScheduleRule();
		result.days = std::move(days);
		result.from = from;
		result.till = till;
		result.preset = preset;
		return result;
	};
	const auto target = [](
			const Purple::Schedule &schedule,
			const QDateTime &when) {
		const auto result = Purple::ScheduleTarget(schedule, when);
		return result ? *result : u"<nothing>"_q;
	};

	// Lunch inside work. The narrower window wins whichever order the two are
	// written in, which is the whole point: nobody remembers which line of
	// their own file came first.
	auto schedule = Purple::Schedule();
	schedule.rules.push_back(rule({ 1 }, 8 * 60, 17 * 60, u"work"_q));
	schedule.rules.push_back(rule({ 1 }, 12 * 60, 14 * 60, u"lunch"_q));
	CHECK_EQ(target(schedule, at(1, 9, 0)), u"work"_q);
	CHECK_EQ(target(schedule, at(1, 13, 0)), u"lunch"_q);
	CHECK_EQ(target(schedule, at(1, 14, 0)), u"work"_q);
	CHECK_EQ(target(schedule, at(1, 17, 0)), u"normal"_q);

	auto reversed = Purple::Schedule();
	reversed.rules.push_back(rule({ 1 }, 12 * 60, 14 * 60, u"lunch"_q));
	reversed.rules.push_back(rule({ 1 }, 8 * 60, 17 * 60, u"work"_q));
	CHECK_EQ(target(reversed, at(1, 9, 0)), u"work"_q);
	CHECK_EQ(target(reversed, at(1, 13, 0)), u"lunch"_q);
	CHECK_EQ(target(reversed, at(1, 14, 0)), u"work"_q);

	// The far end of the nested window is a window STARTING, not one ending,
	// because the target moves to something that is not the outside preset.
	// So work resumes at two o'clock even after a preset chosen by hand during
	// lunch - which is the sequence the whole rule exists for.
	CHECK(Purple::ScheduleApplies(
		schedule,
		u"lunch"_q,
		Purple::PresetSource::Schedule));
	CHECK(Purple::ScheduleApplies(
		schedule,
		u"work"_q,
		Purple::PresetSource::Manual));

	// ... and five o'clock is still a window ending, so it leaves a manual
	// choice alone.
	CHECK(!Purple::ScheduleApplies(
		schedule,
		u"normal"_q,
		Purple::PresetSource::Manual));

	// Two rules with the same window really are the same statement twice, so
	// file order is the tie-break and nothing else changed.
	auto equal = Purple::Schedule();
	equal.rules.push_back(rule({ 1 }, 9 * 60, 17 * 60, u"first"_q));
	equal.rules.push_back(rule({ 1 }, 9 * 60, 17 * 60, u"second"_q));
	CHECK_EQ(target(equal, at(1, 10, 0)), u"first"_q);
	equal.rules[0].enabled = false;
	CHECK_EQ(target(equal, at(1, 10, 0)), u"second"_q);

	// A window crossing midnight is measured through it. Naively it would be a
	// negative length and the narrowest thing in any file, so the evening
	// window nested inside the night one would never win.
	auto night = Purple::Schedule();
	night.rules.push_back(rule({ 1 }, 22 * 60, 6 * 60, u"sleep"_q));
	night.rules.push_back(rule({ 1 }, 21 * 60, 23 * 60 + 30, u"evening"_q));
	CHECK_EQ(target(night, at(1, 23, 0)), u"evening"_q);
	CHECK_EQ(target(night, at(1, 23, 30)), u"sleep"_q);
	CHECK_EQ(target(night, at(2, 5, 0)), u"sleep"_q);

	// The same the other side of midnight: a five-hour morning window beats
	// the eight-hour night one it sits inside.
	night.rules.push_back(rule({ 2 }, 2 * 60, 7 * 60, u"early"_q));
	CHECK_EQ(target(night, at(2, 5, 0)), u"early"_q);
	CHECK_EQ(target(night, at(1, 23, 0)), u"evening"_q);

	// And across rulesets: a narrow rule in an `always' ruleset beats a wider
	// one in the tier that was chosen for this device, even though the chosen
	// tier's rules are merged first.
	const auto parsed = Parse(uR"(
[presets.work]
list_order = []

[presets.lunch]
list_order = []

[[schedule.rulesets]]
name   = "phone"
device = "mobile"

[[schedule.rulesets.rules]]
days   = ["mon"]
from   = "08:00"
to     = "17:00"
preset = "work"

[[schedule.rulesets]]
name = "everywhere"
mode = "always"

[[schedule.rulesets.rules]]
days   = ["mon"]
from   = "12:00"
to     = "14:00"
preset = "lunch"
)"_q);
	CHECK(parsed.ok());
	CHECK(!WarnsAbout(parsed, u"schedule"_q));
	const auto phone = Device(u"pixel-11ff"_q, u"android"_q, u"mobile"_q);
	const auto active = Purple::ActiveSchedule(parsed.settings.schedule, phone);
	CHECK_EQ(active.rules.size(), size_t(2));
	CHECK_EQ(active.rules[0]->preset, u"work"_q);

	const auto onPhone = [&](const QDateTime &when) {
		const auto result = Purple::ScheduleTarget(
			parsed.settings.schedule,
			when,
			phone);
		return result ? *result : u"<nothing>"_q;
	};
	CHECK_EQ(onPhone(at(1, 9, 0)), u"work"_q);
	CHECK_EQ(onPhone(at(1, 13, 0)), u"lunch"_q);
	CHECK_EQ(onPhone(at(1, 14, 0)), u"work"_q);

	const auto now = Purple::ScheduleRuleNow(
		parsed.settings.schedule,
		at(1, 13, 0),
		phone);
	CHECK(now != nullptr);
	CHECK_EQ(now->preset, u"lunch"_q);
	CHECK_EQ(now->from, 12 * 60);
}

void TestPersianKeyboardToEnglish() {
	Begin("PersianKeyboardToEnglish");
	const auto source = u"ضصثقفغعهخحجچشسیبلاتنمکگظطزرذدپو.ًٌٍَُِّْ][}{|ؤئيإأآة»«:؛كٓژٰ‌ٔء<>؟٬٫﷼٪×،)(ـ۱۲۳۴۵۶۷۸۹۰"_q;
	const auto expected = u"qwertyuiop[]asdfghjkl;'zxcvbnm,.QWERTYUIOP{}|ASDFGHJKL:\"ZXCVBNM<>?@#$%^&()_1234567890"_q;
	CHECK_EQ(source.size(), 85);
	CHECK_EQ(Purple::PersianKeyboardToEnglish(source), expected);
	for (auto i = 0; i != source.size(); ++i) {
		CHECK_EQ(Purple::PersianKeyboardToEnglish(source.mid(i, 1)), expected.mid(i, 1));
	}
	CHECK_EQ(Purple::PersianKeyboardToEnglish(u"یي کك ۰١ ‌"_q), u"dD ;Z 0١ B"_q);
	CHECK_EQ(Purple::PersianKeyboardToEnglish(u"🙂 é 😀 \n"_q), u"🙂 é 😀 \n"_q);
	CHECK_EQ(Purple::PersianKeyboardToEnglish(u"Pass-ضی‌۹!?42"_q), u"Pass-qdB9!?42"_q);
}

[[nodiscard]] Purple::ConfigHeadKind ConfigKind(
		const Purple::ConfigClassification &result,
		const QString &key) {
	for (const auto &outcome : result.heads) {
		if (outcome.head.key == key) {
			return outcome.kind;
		}
	}
	return Purple::ConfigHeadKind::Invalid;
}

void TestConfigVersions() {
	Begin("config versions");
	const auto a = Purple::MakeConfigVersion("A", {});
	CHECK(a.has_value());
	CHECK_EQ(a->key, u"1."_q + Purple::SettingsFingerprint("A"));
	CHECK(a->parents.empty());
	CHECK(a->lineage.empty());
	CHECK(Purple::IsConfigVersionKey(a->key));
	CHECK(!Purple::IsConfigVersionKey(u"01."_q
		+ Purple::SettingsFingerprint("A")));
	CHECK(!Purple::IsConfigVersionKey(u"1.01:abc"_q));
	CHECK(!Purple::IsConfigVersionKey(a->key.toUpper()));

	const auto b = Purple::MakeConfigVersion("B", { *a });
	const auto reverted = Purple::MakeConfigVersion("A", { *b });
	CHECK(b.has_value());
	CHECK(reverted.has_value());
	CHECK_EQ(reverted->key, u"3."_q + Purple::SettingsFingerprint("A"));
	CHECK(reverted->key != a->key);
	CHECK(reverted->lineage == std::vector<QString>({ b->key, a->key }));
	const auto other = Purple::MakeConfigVersion("C", { *a });
	const auto merged = Purple::MakeConfigVersion("D", { *b, *other });
	CHECK(merged.has_value());
	CHECK(merged->parents == std::vector<QString>({ b->key, other->key }));
	CHECK(merged->lineage == std::vector<QString>({ b->key, other->key, a->key }));
	const auto deduped = Purple::MakeConfigVersion("D", { *b, *b });
	CHECK(deduped->parents == std::vector<QString>({ b->key }));
	CHECK(Purple::MakeConfigVersion("D", { *b, *b, *b }).has_value());
	CHECK(!Purple::MakeConfigVersion("D", { *a, *b, *other }));
	const auto malformed = Purple::ConfigVersion{ u"1.bad"_q, {}, {} };
	CHECK(!Purple::MakeConfigVersion("D", { malformed }));

	auto chain = *a;
	for (auto index = 0; index != 70; ++index) {
		const auto next = Purple::MakeConfigVersion(
			QByteArray::number(index), { chain });
		CHECK(next.has_value());
		CHECK_EQ(next->lineage.front(), chain.key);
		CHECK(next->lineage.size() <= 64);
		chain = *next;
	}
	CHECK_EQ(chain.lineage.size(), 64);
	CHECK(std::find(chain.lineage.begin(), chain.lineage.end(), a->key)
		== chain.lineage.end());
	const auto distant = Purple::MakeConfigVersion("D", { chain, *other });
	CHECK(distant.has_value());
	CHECK_EQ(distant->lineage.size(), 64);
	CHECK(std::find(distant->lineage.begin(), distant->lineage.end(),
		other->key) != distant->lineage.end());
	const auto reversed = Purple::MakeConfigVersion("D", { *other, chain });
	CHECK_EQ(reversed->lineage.front(), chain.key);
}

void TestConfigClassification() {
	Begin("config classification");
	const auto a = *Purple::MakeConfigVersion("A", {});
	const auto b = *Purple::MakeConfigVersion("B", { a });
	const auto c = *Purple::MakeConfigVersion("C", { a });
	const auto revert = *Purple::MakeConfigVersion("A", { b });
	const auto stranger = *Purple::MakeConfigVersion("X", {});
	const auto sameUnrelated = *Purple::MakeConfigVersion("B", {});
	const auto afterEquivalent = *Purple::MakeConfigVersion(
		"Y", { sameUnrelated });
	const auto fpA = Purple::SettingsFingerprint("A");
	const auto fpB = Purple::SettingsFingerprint("B");
	auto state = Purple::ConfigSyncState();
	state.space = u"space"_q;
	state.install = u"mine"_q;
	state.base = a.key;
	state.baseLineage = a.lineage;
	const auto head = [&](const Purple::ConfigVersion &version,
			const QString &writer, uint64_t seq = 1) {
		return Purple::ConfigHead{
			u"space"_q, writer, seq, version.key, version.lineage };
	};
	const auto classify = [&](const QString &fp,
			std::vector<Purple::ConfigHead> heads) {
		return Purple::ClassifyConfig(fp, state, heads);
	};
	CHECK(ConfigKind(classify(fpA, { head(a, u"other"_q) }), a.key)
		== Purple::ConfigHeadKind::Stale);
	CHECK(ConfigKind(classify(fpA, { head(b, u"other"_q) }), b.key)
		== Purple::ConfigHeadKind::Ahead);
	CHECK(ConfigKind(classify(fpA, { head(stranger, u"other"_q) }),
		stranger.key) == Purple::ConfigHeadKind::Unrelated);
	state.base = b.key;
	state.baseLineage = b.lineage;
	CHECK(ConfigKind(classify(fpB, { head(a, u"other"_q) }), a.key)
		== Purple::ConfigHeadKind::Stale);
	CHECK(ConfigKind(classify(fpB, { head(revert, u"other"_q) }),
		revert.key) == Purple::ConfigHeadKind::Ahead);
	state.base = a.key;
	state.baseLineage = a.lineage;
	CHECK(ConfigKind(classify(fpB, { head(c, u"other"_q) }), c.key)
		== Purple::ConfigHeadKind::Concurrent);
	state.pending = b.key;
	CHECK(ConfigKind(classify(fpB, { head(revert, u"other"_q) }),
		revert.key) == Purple::ConfigHeadKind::Ahead);
	state.pending.clear();
	CHECK(ConfigKind(classify(fpB, { head(b, u"other"_q) }), b.key)
		== Purple::ConfigHeadKind::Same);
	CHECK(ConfigKind(classify(fpB, { head(stranger, u"other"_q) }),
		stranger.key) == Purple::ConfigHeadKind::Unrelated);
	CHECK(ConfigKind(classify(fpB, { head(sameUnrelated, u"other"_q) }),
		sameUnrelated.key) == Purple::ConfigHeadKind::Same);
	state.equiv.push_back(sameUnrelated.key);
	CHECK(ConfigKind(classify(fpA, { head(sameUnrelated, u"other"_q) }),
		sameUnrelated.key) == Purple::ConfigHeadKind::Stale);
	CHECK(ConfigKind(classify(fpA, { head(afterEquivalent, u"other"_q) }),
		afterEquivalent.key) == Purple::ConfigHeadKind::Ahead);
	state.equiv.clear();

	const auto split = classify(fpA, {
		head(b, u"first"_q), head(c, u"second"_q) });
	CHECK(split.split);
	CHECK_EQ(split.heads.size(), 2);
	const auto localMatch = classify(fpB, {
		head(b, u"first"_q), head(c, u"second"_q) });
	CHECK(!localMatch.split);
	CHECK(ConfigKind(localMatch, b.key) == Purple::ConfigHeadKind::Same);
	CHECK(ConfigKind(localMatch, c.key) == Purple::ConfigHeadKind::Concurrent);
	CHECK_EQ(localMatch.heads.size(), 2);
	const auto dominated = classify(fpA, {
		head(a, u"first"_q), head(b, u"second"_q) });
	CHECK(!dominated.split);
	CHECK(ConfigKind(dominated, a.key) == Purple::ConfigHeadKind::Stale);
	CHECK(ConfigKind(dominated, b.key) == Purple::ConfigHeadKind::Ahead);
	state.seenSeq[u"second"_q] = 1;
	CHECK_EQ(classify(fpA, { head(b, u"second"_q) }).heads.size(), 0);
	state.seenSeq.clear();
	CHECK_EQ(classify(fpA, { head(b, u"mine"_q) }).heads.size(), 0);
	auto foreign = head(b, u"other"_q);
	foreign.space = u"different"_q;
	CHECK_EQ(classify(fpA, { foreign }).heads.size(), 0);
	auto invalid = head(b, u"other"_q);
	invalid.lineage = { u"garbage"_q };
	CHECK(ConfigKind(classify(fpA, { invalid }), b.key)
		== Purple::ConfigHeadKind::Invalid);
	const auto higherInvalid = classify(fpA, {
		head(b, u"other"_q, 4),
		Purple::ConfigHead{ u"space"_q, u"other"_q, 5,
			u"broken"_q, {} } });
	CHECK_EQ(higherInvalid.heads.size(), 1);
	CHECK(higherInvalid.heads.front().kind == Purple::ConfigHeadKind::Invalid);
	CHECK_EQ(higherInvalid.heads.front().head.seq, 5);
	const auto forkedSeq = classify(fpA, {
		head(b, u"other"_q, 5), head(c, u"other"_q, 5) });
	CHECK_EQ(forkedSeq.heads.size(), 1);
	CHECK(forkedSeq.heads.front().kind == Purple::ConfigHeadKind::Invalid);
	CHECK(!forkedSeq.split);
	CHECK(!classify(u"bad"_q, { head(b, u"other"_q) }).inputValid);
	state.base = u"bad"_q;
	CHECK(!classify(fpA, { head(b, u"other"_q) }).inputValid);
	state.base = a.key;
	state.equiv.push_back(u"bad"_q);
	CHECK(!classify(fpA, { head(b, u"other"_q) }).inputValid);
}

[[nodiscard]] std::vector<QString> HeadKeys(
		const std::vector<Purple::ConfigHead> &heads) {
	auto result = std::vector<QString>();
	for (const auto &head : heads) {
		result.push_back(head.key);
	}
	return result;
}

[[nodiscard]] std::vector<QString> HeadInstalls(
		const std::vector<Purple::ConfigHead> &heads) {
	auto result = std::vector<QString>();
	for (const auto &head : heads) {
		result.push_back(head.install);
	}
	return result;
}

void TestConfigSyncPlanner() {
	Begin("config sync planner");
	using Verdict = Purple::ConfigSyncVerdict;
	const auto a = *Purple::MakeConfigVersion("A", {});
	const auto b = *Purple::MakeConfigVersion("B", { a });
	const auto c = *Purple::MakeConfigVersion("C", { a });
	const auto revert = *Purple::MakeConfigVersion("A", { b });
	const auto stranger = *Purple::MakeConfigVersion("X", {});
	const auto sameUnrelated = *Purple::MakeConfigVersion("B", {});
	const auto fpA = Purple::SettingsFingerprint("A");
	const auto fpB = Purple::SettingsFingerprint("B");
	const auto fpEdited = Purple::SettingsFingerprint("A edited");
	const auto head = [](const Purple::ConfigVersion &version,
			const QString &writer, uint64_t seq = 1) {
		return Purple::ConfigHead{
			u"space"_q, writer, seq, version.key, version.lineage };
	};

	auto preview = Purple::ConfigSyncState();
	preview.space = u"space"_q;
	const auto plan = [&](const QString &fp,
			const Purple::ConfigSyncState &state,
			std::vector<Purple::ConfigHead> heads) {
		return Purple::PlanConfigSync(fp, state, heads);
	};
	const auto empty = plan(fpA, preview, {});
	CHECK(empty.verdict == Verdict::Empty);
	CHECK(empty.classification.inputValid);
	CHECK(empty.offered.empty());
	CHECK(empty.same.empty());
	auto elsewhere = head(stranger, u"pc"_q);
	elsewhere.space = u"other"_q;
	CHECK(plan(fpA, preview, { elsewhere }).verdict == Verdict::Empty);
	const auto joinSame = plan(fpA, preview, { head(a, u"pc"_q) });
	CHECK(joinSame.verdict == Verdict::Adopt);
	CHECK(HeadKeys(joinSame.same) == std::vector<QString>({ a.key }));
	CHECK(joinSame.offered.empty());
	const auto joinDifferent = plan(fpA, preview, {
		head(stranger, u"pc"_q) });
	CHECK(joinDifferent.verdict == Verdict::Choose);
	CHECK(HeadKeys(joinDifferent.offered)
		== std::vector<QString>({ stranger.key }));
	const auto joinSplit = plan(fpA, preview, {
		head(b, u"pc"_q, 3), head(c, u"phone"_q, 5) });
	CHECK(joinSplit.verdict == Verdict::Conflict);
	CHECK(joinSplit.classification.split);
	CHECK(HeadKeys(joinSplit.offered) == std::vector<QString>({
		c.key, b.key }));
	const auto joinMixed = plan(fpA, preview, {
		head(a, u"pc"_q), head(stranger, u"phone"_q) });
	CHECK(joinMixed.verdict == Verdict::Choose);
	CHECK(HeadKeys(joinMixed.same) == std::vector<QString>({ a.key }));
	CHECK(HeadKeys(joinMixed.offered)
		== std::vector<QString>({ stranger.key }));
	auto emptyWriter = head(stranger, QString());
	CHECK(plan(fpA, preview, { emptyWriter }).verdict == Verdict::Choose);
	auto notPreview = preview;
	notPreview.seenSeq[u"pc"_q] = 1;
	CHECK(plan(fpA, notPreview, {}).verdict == Verdict::Invalid);
	CHECK(!plan(fpA, notPreview, {}).classification.inputValid);
	notPreview = preview;
	notPreview.base = a.key;
	CHECK(plan(fpA, notPreview, {}).verdict == Verdict::Invalid);
	notPreview = preview;
	notPreview.pending = a.key;
	CHECK(plan(fpA, notPreview, {}).verdict == Verdict::Invalid);
	notPreview = preview;
	notPreview.equiv = { a.key };
	CHECK(plan(fpA, notPreview, {}).verdict == Verdict::Invalid);
	notPreview = preview;
	notPreview.space.clear();
	CHECK(plan(fpA, notPreview, {}).verdict == Verdict::Invalid);
	CHECK(!Purple::ClassifyConfig(fpA, preview, {}).inputValid);
	CHECK(plan(u"bad"_q, preview, {}).verdict == Verdict::Invalid);

	auto joined = preview;
	joined.install = u"mine"_q;
	CHECK(plan(fpA, joined, {}).verdict == Verdict::Empty);
	CHECK(plan(fpA, joined, { head(a, u"mine"_q) }).verdict
		== Verdict::Empty);
	const auto firstJoin = plan(fpA, joined, { head(a, u"pc"_q) });
	CHECK(firstJoin.verdict == Verdict::Adopt);
	const auto adopted = Purple::AdoptConfigHeads(
		joined,
		fpA,
		firstJoin.same);
	CHECK(adopted.has_value());
	CHECK_EQ(adopted->base, a.key);
	CHECK(adopted->baseLineage.empty());
	CHECK(adopted->equiv.empty());
	CHECK_EQ(adopted->seenSeq.at(u"pc"_q), 1);
	CHECK(plan(fpA, *adopted, { head(a, u"pc"_q) }).verdict
		== Verdict::UpToDate);
	const auto update = plan(fpA, *adopted, {
		head(a, u"pc"_q), head(b, u"pc"_q, 2) });
	CHECK(update.verdict == Verdict::UpdateReady);
	CHECK(HeadKeys(update.offered) == std::vector<QString>({ b.key }));
	const auto edited = plan(fpEdited, *adopted, { head(b, u"pc"_q, 2) });
	CHECK(edited.verdict == Verdict::Conflict);
	CHECK(HeadKeys(edited.offered) == std::vector<QString>({ b.key }));
	CHECK(plan(fpEdited, *adopted, {}).verdict == Verdict::LocalChanges);
	CHECK(plan(fpEdited, *adopted, { head(a, u"pc"_q) }).verdict
		== Verdict::LocalChanges);
	CHECK(plan(fpA, *adopted, {}).verdict == Verdict::UpToDate);
	auto seenOnly = joined;
	seenOnly.seenSeq[u"pc"_q] = 1;
	CHECK(plan(fpA, seenOnly, { head(a, u"pc"_q) }).verdict
		== Verdict::UpToDate);

	auto state = joined;
	state.base = a.key;
	state.baseLineage = a.lineage;
	auto invalidHead = head(b, u"broken"_q);
	invalidHead.lineage = { u"garbage"_q };
	auto pending = state;
	pending.pending = b.key;
	const auto invalid = plan(fpA, pending, {
		invalidHead, head(sameUnrelated, u"phone"_q), head(c, u"pc"_q) });
	CHECK(invalid.verdict == Verdict::Invalid);
	CHECK(invalid.same.empty());
	CHECK(invalid.offered.empty());
	const auto waiting = plan(fpB, pending, {
		head(sameUnrelated, u"phone"_q), head(c, u"pc"_q) });
	CHECK(waiting.verdict == Verdict::Pending);
	CHECK(HeadKeys(waiting.same)
		== std::vector<QString>({ sameUnrelated.key }));
	CHECK(waiting.offered.empty());
	const auto conflict = plan(fpEdited, state, {
		head(c, u"pc"_q), head(stranger, u"phone"_q) });
	CHECK(conflict.verdict == Verdict::Conflict);
	CHECK(HeadKeys(conflict.offered) == std::vector<QString>({
		c.key, stranger.key }));
	const auto aheadAndUnrelated = plan(fpA, state, {
		head(b, u"pc"_q), head(stranger, u"phone"_q) });
	CHECK(aheadAndUnrelated.verdict == Verdict::Conflict);
	CHECK(aheadAndUnrelated.classification.split);
	const auto elsewhereA = *Purple::MakeConfigVersion(
		"A",
		{ *Purple::MakeConfigVersion("E", {}) });
	const auto choose = plan(fpA, state, {
		head(b, u"pc"_q),
		head(stranger, u"phone"_q),
		head(elsewhereA, u"tv"_q),
	});
	CHECK(choose.verdict == Verdict::Choose);
	CHECK(!choose.classification.split);
	CHECK(HeadKeys(choose.offered) == std::vector<QString>({
		b.key, stranger.key }));
	CHECK(HeadKeys(choose.same) == std::vector<QString>({ elsewhereA.key }));
	const auto sameContent = plan(fpA, state, {
		head(sameUnrelated, u"phone"_q, 8), head(b, u"pc"_q) });
	CHECK(sameContent.verdict == Verdict::Choose);
	CHECK(HeadKeys(sameContent.offered) == std::vector<QString>({ b.key }));
	const auto updateOverAdopt = plan(fpA, state, {
		head(c, u"pc"_q), head(revert, u"phone"_q) });
	CHECK(updateOverAdopt.verdict == Verdict::UpdateReady);
	CHECK(HeadKeys(updateOverAdopt.offered)
		== std::vector<QString>({ c.key }));
	CHECK(HeadKeys(updateOverAdopt.same)
		== std::vector<QString>({ revert.key }));
	const auto aheadBesideSame = plan(fpA, state, {
		head(b, u"pc"_q, 3), head(c, u"phone"_q, 5), head(elsewhereA, u"tv"_q) });
	CHECK(aheadBesideSame.verdict == Verdict::Conflict);
	CHECK(!aheadBesideSame.classification.split);
	CHECK(HeadKeys(aheadBesideSame.offered) == std::vector<QString>({
		c.key, b.key }));
	CHECK(HeadKeys(aheadBesideSame.same)
		== std::vector<QString>({ elsewhereA.key }));
	const auto adoptOverLocal = plan(fpB, state, {
		head(sameUnrelated, u"phone"_q) });
	CHECK(adoptOverLocal.verdict == Verdict::Adopt);
	CHECK(HeadKeys(adoptOverLocal.same)
		== std::vector<QString>({ sameUnrelated.key }));
	const auto twoAhead = plan(fpA, state, {
		head(b, u"pc"_q, 3), head(c, u"phone"_q, 5) });
	CHECK(twoAhead.verdict == Verdict::Conflict);
	CHECK(twoAhead.classification.split);
	CHECK(HeadKeys(twoAhead.offered) == std::vector<QString>({
		c.key, b.key }));

	const auto p = *Purple::MakeConfigVersion("P", { a });
	const auto q = *Purple::MakeConfigVersion("Q", { a });
	const auto merged = *Purple::MakeConfigVersion("M", { p, q });
	auto resolved = joined;
	resolved.base = merged.key;
	resolved.baseLineage = merged.lineage;
	const auto behind = plan(Purple::SettingsFingerprint("M"), resolved, {
		head(p, u"pc"_q), head(q, u"phone"_q) });
	CHECK(behind.classification.split);
	CHECK(behind.verdict == Verdict::UpToDate);
	CHECK(behind.offered.empty());

	const auto w = *Purple::MakeConfigVersion("W", {});
	const auto z = *Purple::MakeConfigVersion("Z", { w });
	const auto y = *Purple::MakeConfigVersion("Y", {});
	const auto ordered = plan(fpA, preview, {
		head(stranger, u"delta"_q, 4),
		head(stranger, u"alpha"_q, 4),
		head(y, u"bravo"_q, 9),
		head(z, u"charlie"_q, 1),
	});
	CHECK(ordered.verdict == Verdict::Conflict);
	CHECK(HeadInstalls(ordered.offered) == std::vector<QString>({
		u"charlie"_q, u"bravo"_q, u"alpha"_q }));
	const auto sameUpdate = plan(fpA, state, {
		head(b, u"zulu"_q, 2), head(b, u"alpha"_q, 2), head(b, u"mike"_q, 7) });
	CHECK(sameUpdate.verdict == Verdict::UpdateReady);
	CHECK(HeadInstalls(sameUpdate.offered)
		== std::vector<QString>({ u"mike"_q }));
	const auto tiedUpdate = plan(fpA, state, {
		head(b, u"zulu"_q, 2), head(b, u"alpha"_q, 2) });
	CHECK(HeadInstalls(tiedUpdate.offered)
		== std::vector<QString>({ u"alpha"_q }));
	const auto later = *Purple::MakeConfigVersion("A", { stranger });
	const auto sameOrder = plan(fpA, preview, {
		head(a, u"zulu"_q, 2), head(a, u"alpha"_q, 2), head(later, u"mike"_q) });
	CHECK(HeadInstalls(sameOrder.same) == std::vector<QString>({
		u"mike"_q, u"alpha"_q, u"zulu"_q }));
}

void TestConfigAdoption() {
	Begin("config adoption");
	const auto a = *Purple::MakeConfigVersion("A", {});
	const auto b = *Purple::MakeConfigVersion("B", { a });
	const auto revert = *Purple::MakeConfigVersion("A", { b });
	const auto sameUnrelated = *Purple::MakeConfigVersion("B", {});
	const auto stranger = *Purple::MakeConfigVersion("X", {});
	const auto fpA = Purple::SettingsFingerprint("A");
	const auto fpB = Purple::SettingsFingerprint("B");
	const auto head = [](const Purple::ConfigVersion &version,
			const QString &writer, uint64_t seq = 1) {
		return Purple::ConfigHead{
			u"space"_q, writer, seq, version.key, version.lineage };
	};
	auto state = Purple::ConfigSyncState();
	state.space = u"space"_q;
	state.install = u"mine"_q;
	state.base = a.key;
	state.baseLineage = a.lineage;
	state.equiv = { stranger.key };
	state.seenSeq[u"pc"_q] = 10;

	const auto replaced = Purple::AdoptConfigHeads(state, fpB, {
		head(sameUnrelated, u"phone"_q, 7), head(b, u"pc"_q, 3) });
	CHECK(replaced.has_value());
	CHECK_EQ(replaced->base, b.key);
	CHECK(replaced->baseLineage == std::vector<QString>({
		a.key, sameUnrelated.key }));
	CHECK(replaced->equiv == std::vector<QString>({ sameUnrelated.key }));
	CHECK_EQ(replaced->seenSeq.at(u"pc"_q), 10);
	CHECK_EQ(replaced->seenSeq.at(u"phone"_q), 7);
	CHECK_EQ(replaced->space, state.space);
	CHECK_EQ(replaced->install, state.install);
	CHECK(replaced->pending.isEmpty());

	auto fresh = state;
	fresh.base.clear();
	fresh.baseLineage.clear();
	fresh.equiv.clear();
	const auto first = Purple::AdoptConfigHeads(fresh, fpA, {
		head(a, u"pc"_q, 2), head(a, u"phone"_q, 4) });
	CHECK(first.has_value());
	CHECK_EQ(first->base, a.key);
	CHECK(first->equiv.empty());
	CHECK_EQ(first->seenSeq.at(u"phone"_q), 4);

	const auto grown = Purple::AdoptConfigHeads(state, fpA, {
		head(revert, u"phone"_q, 3),
		head(revert, u"tablet"_q, 5),
		head(a, u"pc"_q, 12),
		head(revert, u"phone"_q, 6),
	});
	CHECK(grown.has_value());
	CHECK_EQ(grown->base, revert.key);
	CHECK(grown->baseLineage == std::vector<QString>({ b.key, a.key }));
	auto grownEquiv = std::vector<QString>({ a.key, stranger.key });
	std::sort(grownEquiv.begin(), grownEquiv.end());
	CHECK(grown->equiv == grownEquiv);
	CHECK_EQ(grown->seenSeq.at(u"pc"_q), 12);
	CHECK_EQ(grown->seenSeq.at(u"phone"_q), 6);
	CHECK_EQ(grown->seenSeq.at(u"tablet"_q), 5);
	CHECK(Purple::PlanConfigSync(fpA, *grown, {
		head(revert, u"phone"_q, 6) }).verdict
		== Purple::ConfigSyncVerdict::UpToDate);

	auto chain = std::vector<Purple::ConfigVersion>();
	auto heads = std::vector<Purple::ConfigHead>();
	auto link = a;
	for (auto index = 0; index != 20; ++index) {
		link = *Purple::MakeConfigVersion(
			"n" + QByteArray::number(index),
			{ link });
		chain.push_back(*Purple::MakeConfigVersion("A", { link }));
		heads.push_back(head(
			chain.back(),
			u"writer%1"_q.arg(index),
			uint64_t(index + 1)));
	}
	const auto capped = Purple::AdoptConfigHeads(state, fpA, heads);
	CHECK(capped.has_value());
	CHECK_EQ(capped->base, chain[19].key);
	CHECK_EQ(capped->equiv.size(), 16);
	CHECK_EQ(capped->equiv.front(), chain[18].key);
	CHECK_EQ(capped->equiv.back(), chain[3].key);
	CHECK(std::find(capped->equiv.begin(), capped->equiv.end(),
		a.key) == capped->equiv.end());
	CHECK_EQ(capped->baseLineage.size(), 40);
	CHECK(std::find(capped->baseLineage.begin(), capped->baseLineage.end(),
		chain[0].key) != capped->baseLineage.end());
	CHECK(std::find(capped->equiv.begin(), capped->equiv.end(),
		stranger.key) == capped->equiv.end());
	CHECK_EQ(capped->seenSeq.size(), 21);
	CHECK(Purple::ClassifyConfig(fpA, *capped, {}).inputValid);
	const auto cappedFresh = Purple::AdoptConfigHeads(fresh, fpA, heads);
	CHECK(cappedFresh.has_value());
	CHECK_EQ(cappedFresh->base, chain[19].key);
	CHECK(std::all_of(
		chain[19].lineage.begin(),
		chain[19].lineage.end(),
		[&](const QString &key) {
			return std::find(
				capped->baseLineage.begin(),
				capped->baseLineage.end(),
				key) != capped->baseLineage.end();
		}));
	CHECK(cappedFresh->baseLineage == capped->baseLineage);
	CHECK_EQ(cappedFresh->equiv.size(), 16);
	CHECK_EQ(cappedFresh->equiv.front(), chain[18].key);
	CHECK_EQ(cappedFresh->equiv.back(), chain[3].key);

	auto tied = state;
	tied.base = u"60."_q + fpA;
	tied.baseLineage.clear();
	tied.equiv.clear();
	for (auto index = 0; index != 16; ++index) {
		tied.equiv.push_back(u"50."_q + Purple::SettingsFingerprint(
			"tie" + QByteArray::number(index)));
	}
	auto sortedTies = tied.equiv;
	std::sort(sortedTies.begin(), sortedTies.end());
	const auto sameGeneration = Purple::ConfigHead{
		u"space"_q,
		u"pc"_q,
		11,
		u"50."_q + fpA,
		{ a.key },
	};
	const auto tieBroken = Purple::AdoptConfigHeads(
		tied,
		fpA,
		{ sameGeneration });
	CHECK(tieBroken.has_value());
	CHECK_EQ(tieBroken->equiv.size(), 16);
	auto expectedTies = sortedTies;
	expectedTies.push_back(sameGeneration.key);
	std::sort(expectedTies.begin(), expectedTies.end());
	expectedTies.pop_back();
	CHECK(tieBroken->equiv == expectedTies);

	const auto first1 = *Purple::MakeConfigVersion("c1", {});
	const auto then0 = *Purple::MakeConfigVersion("c0", { first1 });
	const auto back1 = *Purple::MakeConfigVersion("c1", { then0 });
	auto original = Purple::ConfigSyncState();
	original.space = u"space"_q;
	original.install = u"mine"_q;
	original.base = first1.key;
	const auto history = std::vector<Purple::ConfigHead>{
		head(then0, u"pc"_q, 1),
		head(back1, u"phone"_q, 1),
	};
	const auto fpC1 = Purple::SettingsFingerprint("c1");
	const auto caughtUp = Purple::PlanConfigSync(fpC1, original, history);
	CHECK(caughtUp.verdict == Purple::ConfigSyncVerdict::Adopt);
	const auto recorded = Purple::AdoptConfigHeads(
		original,
		fpC1,
		caughtUp.same);
	CHECK(recorded.has_value());
	CHECK_EQ(recorded->base, back1.key);
	CHECK(recorded->baseLineage == std::vector<QString>({
		then0.key, first1.key }));
	CHECK(recorded->equiv == std::vector<QString>({ first1.key }));
	CHECK(Purple::PlanConfigSync(fpC1, *recorded, history).verdict
		== Purple::ConfigSyncVerdict::UpToDate);

	CHECK(!Purple::AdoptConfigHeads(state, fpA, {}));
	auto pending = state;
	pending.pending = b.key;
	CHECK(!Purple::AdoptConfigHeads(
		pending,
		fpA,
		{ head(revert, u"pc"_q, 11) }));
	auto preview = Purple::ConfigSyncState();
	preview.space = u"space"_q;
	CHECK(!Purple::AdoptConfigHeads(preview, fpA, { head(a, u"pc"_q) }));
	CHECK(!Purple::AdoptConfigHeads(state, u"bad"_q, { head(a, u"pc"_q, 11) }));
	auto broken = state;
	broken.base = u"bad"_q;
	CHECK(!Purple::AdoptConfigHeads(broken, fpA, { head(revert, u"pc"_q, 11) }));
	broken = state;
	broken.equiv = std::vector<QString>(17, stranger.key);
	CHECK(!Purple::AdoptConfigHeads(broken, fpA, { head(revert, u"pc"_q, 11) }));
	auto foreign = head(revert, u"pc"_q, 11);
	foreign.space = u"other"_q;
	CHECK(!Purple::AdoptConfigHeads(state, fpA, { foreign }));
	CHECK(!Purple::AdoptConfigHeads(state, fpA, {
		head(revert, u"pc"_q, 11), head(revert, u"mine"_q, 11) }));
	CHECK(!Purple::AdoptConfigHeads(state, fpA, { head(revert, u"pc"_q, 0) }));
	auto badKey = head(revert, u"pc"_q, 11);
	badKey.key = u"3.bad"_q;
	CHECK(!Purple::AdoptConfigHeads(state, fpA, { badKey }));
	auto badLineage = head(revert, u"pc"_q, 11);
	badLineage.lineage = { revert.key };
	CHECK(!Purple::AdoptConfigHeads(state, fpA, { badLineage }));
	CHECK(!Purple::AdoptConfigHeads(state, fpA, {
		head(revert, u"pc"_q, 11), head(b, u"phone"_q, 2) }));
}

void TestConfigChoice() {
	Begin("config choice");
	using Verdict = Purple::ConfigSyncVerdict;
	const auto a = *Purple::MakeConfigVersion("A", {});
	const auto b = *Purple::MakeConfigVersion("B", { a });
	const auto c = *Purple::MakeConfigVersion("C", { a });
	const auto stranger = *Purple::MakeConfigVersion("X", {});
	const auto elsewhereA = *Purple::MakeConfigVersion(
		"A",
		{ *Purple::MakeConfigVersion("E", {}) });
	const auto fpA = Purple::SettingsFingerprint("A");
	const auto fpB = Purple::SettingsFingerprint("B");
	const auto fpX = Purple::SettingsFingerprint("X");
	const auto fpEdited = Purple::SettingsFingerprint("A edited");
	const auto head = [](const Purple::ConfigVersion &version,
			const QString &writer, uint64_t seq = 1) {
		return Purple::ConfigHead{
			u"space"_q, writer, seq, version.key, version.lineage };
	};
	const auto parentKeys = [](const Purple::ConfigChoicePlan &choice) {
		auto result = std::vector<QString>();
		for (const auto &parent : choice.parents) {
			result.push_back(parent.key);
		}
		return result;
	};
	auto preview = Purple::ConfigSyncState();
	preview.space = u"space"_q;
	auto state = preview;
	state.install = u"mine"_q;
	state.base = a.key;
	state.baseLineage = a.lineage;

	const auto update = Purple::PlanConfigSync(fpA, state, {
		head(b, u"pc"_q, 2), head(b, u"phone"_q, 4) });
	CHECK(update.verdict == Verdict::UpdateReady);
	const auto apply = Purple::PlanConfigChoice(state, update, b.key);
	CHECK(apply.has_value());
	CHECK(apply->writeRemote);
	CHECK_EQ(apply->write.install, u"phone"_q);
	CHECK(HeadInstalls(apply->adopt) == std::vector<QString>({
		u"phone"_q, u"pc"_q }));
	CHECK(!apply->publish);
	CHECK(apply->parents.empty());
	const auto applied = Purple::AdoptConfigHeads(state, fpB, apply->adopt);
	CHECK(applied.has_value());
	CHECK_EQ(applied->base, b.key);
	CHECK(Purple::PlanConfigSync(fpB, *applied, {
		head(b, u"pc"_q, 2), head(b, u"phone"_q, 4) }).verdict
		== Verdict::UpToDate);
	CHECK(!Purple::PlanConfigChoice(state, update, std::nullopt));
	CHECK(!Purple::PlanConfigChoice(state, update, c.key));

	const auto adopt = Purple::PlanConfigSync(fpA, state, {
		head(elsewhereA, u"tv"_q, 3) });
	CHECK(adopt.verdict == Verdict::Adopt);
	const auto silent = Purple::PlanConfigChoice(state, adopt, std::nullopt);
	CHECK(silent.has_value());
	CHECK(!silent->writeRemote);
	CHECK(!silent->publish);
	CHECK(HeadKeys(silent->adopt) == std::vector<QString>({ elsewhereA.key }));
	CHECK(!Purple::PlanConfigChoice(state, adopt, elsewhereA.key));

	const auto local = Purple::PlanConfigSync(fpEdited, state, {});
	CHECK(local.verdict == Verdict::LocalChanges);
	const auto publish = Purple::PlanConfigChoice(state, local, std::nullopt);
	CHECK(publish.has_value());
	CHECK(publish->publish);
	CHECK(!publish->writeRemote);
	CHECK(publish->adopt.empty());
	CHECK(parentKeys(*publish) == std::vector<QString>({ a.key }));
	CHECK(publish->parents.front().parents.empty());
	CHECK(publish->parents.front().lineage == a.lineage);
	const auto next = Purple::MakeConfigVersion(
		"A edited",
		publish->parents);
	CHECK(next.has_value());
	CHECK_EQ(next->key, u"2."_q + fpEdited);
	CHECK(!Purple::PlanConfigChoice(state, local, a.key));

	auto joined = preview;
	joined.install = u"mine"_q;
	const auto empty = Purple::PlanConfigSync(fpA, joined, {});
	CHECK(empty.verdict == Verdict::Empty);
	const auto first = Purple::PlanConfigChoice(joined, empty, std::nullopt);
	CHECK(first.has_value());
	CHECK(first->publish);
	CHECK(first->parents.empty());
	CHECK(!Purple::PlanConfigChoice(joined, empty, a.key));

	const auto join = Purple::PlanConfigSync(fpA, preview, {
		head(stranger, u"pc"_q, 2), head(stranger, u"phone"_q, 5) });
	CHECK(join.verdict == Verdict::Choose);
	const auto takeRemote = Purple::PlanConfigChoice(
		preview,
		join,
		stranger.key);
	CHECK(takeRemote.has_value());
	CHECK(takeRemote->writeRemote);
	CHECK_EQ(takeRemote->write.install, u"phone"_q);
	CHECK(HeadInstalls(takeRemote->adopt) == std::vector<QString>({
		u"phone"_q, u"pc"_q }));
	CHECK(!takeRemote->publish);
	const auto joinedAfter = Purple::AdoptConfigHeads(
		joined,
		fpX,
		takeRemote->adopt);
	CHECK(joinedAfter.has_value());
	CHECK_EQ(joinedAfter->base, stranger.key);
	const auto keepJoin = Purple::PlanConfigChoice(
		preview,
		join,
		std::nullopt);
	CHECK(keepJoin.has_value());
	CHECK(!keepJoin->writeRemote);
	CHECK(keepJoin->publish);
	CHECK(keepJoin->adopt.empty());
	CHECK(parentKeys(*keepJoin) == std::vector<QString>({ stranger.key }));
	CHECK(!Purple::PlanConfigChoice(preview, join, a.key));

	const auto split = Purple::PlanConfigSync(fpA, preview, {
		head(b, u"pc"_q, 3), head(c, u"phone"_q, 5) });
	CHECK(split.verdict == Verdict::Conflict);
	const auto resolve = Purple::PlanConfigChoice(preview, split, b.key);
	CHECK(resolve.has_value());
	CHECK(resolve->writeRemote);
	CHECK_EQ(resolve->write.key, b.key);
	CHECK(HeadKeys(resolve->adopt) == std::vector<QString>({ b.key }));
	CHECK(resolve->publish);
	CHECK(parentKeys(*resolve) == std::vector<QString>({ b.key, c.key }));
	const auto resolution = Purple::MakeConfigVersion("B", resolve->parents);
	CHECK(resolution.has_value());
	CHECK(resolution->lineage == std::vector<QString>({
		b.key, c.key, a.key }));
	const auto keepSplit = Purple::PlanConfigChoice(
		preview,
		split,
		std::nullopt);
	CHECK(keepSplit.has_value());
	CHECK(!keepSplit->writeRemote);
	CHECK(keepSplit->publish);
	CHECK(parentKeys(*keepSplit) == std::vector<QString>({ c.key, b.key }));

	const auto three = Purple::PlanConfigSync(fpA, preview, {
		head(b, u"pc"_q, 3), head(c, u"phone"_q, 5), head(stranger, u"tv"_q) });
	CHECK(three.verdict == Verdict::Conflict);
	CHECK_EQ(three.offered.size(), 3);
	const auto keepThree = Purple::PlanConfigChoice(
		preview,
		three,
		std::nullopt);
	CHECK(parentKeys(*keepThree) == std::vector<QString>({ c.key, b.key }));
	const auto takeStranger = Purple::PlanConfigChoice(
		preview,
		three,
		stranger.key);
	CHECK(parentKeys(*takeStranger) == std::vector<QString>({
		c.key, b.key }));

	const auto choose = Purple::PlanConfigSync(fpA, state, {
		head(stranger, u"pc"_q), head(elsewhereA, u"tv"_q, 3) });
	CHECK(choose.verdict == Verdict::Choose);
	const auto keepMine = Purple::PlanConfigChoice(state, choose, std::nullopt);
	CHECK(keepMine.has_value());
	CHECK(HeadKeys(keepMine->adopt) == std::vector<QString>({ elsewhereA.key }));
	CHECK(parentKeys(*keepMine) == std::vector<QString>({
		stranger.key, elsewhereA.key }));
	const auto keptVersion = Purple::MakeConfigVersion(
		"A",
		keepMine->parents);
	CHECK(keptVersion.has_value());
	CHECK(keptVersion && std::find(
		keptVersion->lineage.begin(),
		keptVersion->lineage.end(),
		a.key) != keptVersion->lineage.end());
	const auto keptState = Purple::AdoptConfigHeads(
		state,
		fpA,
		keepMine->adopt);
	CHECK(keptState.has_value());
	const auto afterKeep = Purple::PlanConfigSync(fpA, *keptState, {
		head(stranger, u"pc"_q), head(elsewhereA, u"tv"_q, 3) });
	CHECK(afterKeep.verdict == Verdict::Choose);
	const auto keepAgain = Purple::PlanConfigChoice(
		*keptState,
		afterKeep,
		std::nullopt);
	CHECK(keepAgain && keepAgain->adopt.empty());
	CHECK(keepAgain
		&& parentKeys(*keepAgain) == parentKeys(*keepMine));
	const auto conflict = Purple::PlanConfigSync(fpEdited, state, {
		head(c, u"pc"_q) });
	CHECK(conflict.verdict == Verdict::Conflict);
	const auto keepEdited = Purple::PlanConfigChoice(
		state,
		conflict,
		std::nullopt);
	CHECK(parentKeys(*keepEdited) == std::vector<QString>({ c.key }));
	const auto takeC = Purple::PlanConfigChoice(state, conflict, c.key);
	CHECK(takeC->writeRemote);
	CHECK(!takeC->publish);
	CHECK(HeadKeys(takeC->adopt) == std::vector<QString>({ c.key }));

	auto pending = state;
	pending.pending = b.key;
	const auto waiting = Purple::PlanConfigSync(fpA, pending, {
		head(c, u"pc"_q) });
	CHECK(waiting.verdict == Verdict::Pending);
	CHECK(!Purple::PlanConfigChoice(pending, waiting, std::nullopt));
	CHECK(!Purple::PlanConfigChoice(pending, waiting, c.key));
	const auto current = Purple::PlanConfigSync(fpA, state, {});
	CHECK(current.verdict == Verdict::UpToDate);
	CHECK(!Purple::PlanConfigChoice(state, current, std::nullopt));
	auto broken = head(c, u"pc"_q);
	broken.lineage = { u"garbage"_q };
	const auto invalid = Purple::PlanConfigSync(fpA, state, { broken });
	CHECK(invalid.verdict == Verdict::Invalid);
	CHECK(!Purple::PlanConfigChoice(state, invalid, std::nullopt));
	CHECK(!Purple::PlanConfigChoice(state, invalid, c.key));

	const auto top = u"18446744073709551615."_q + fpX;
	const auto exhausted = Purple::ConfigHead{
		u"space"_q, u"pc"_q, 1, top, {} };
	const auto atLimit = Purple::PlanConfigSync(fpA, preview, { exhausted });
	CHECK(atLimit.verdict == Verdict::Choose);
	CHECK(!Purple::PlanConfigChoice(preview, atLimit, std::nullopt));
	const auto takeLimit = Purple::PlanConfigChoice(preview, atLimit, top);
	CHECK(takeLimit.has_value());
	CHECK(!takeLimit->publish);
	auto limitState = joined;
	limitState.base = top;
	const auto limitLocal = Purple::PlanConfigSync(fpA, limitState, {});
	CHECK(limitLocal.verdict == Verdict::LocalChanges);
	CHECK(!Purple::PlanConfigChoice(limitState, limitLocal, std::nullopt));
}

void TestConfigChoiceSettles() {
	Begin("config choice settles its heads");
	using Verdict = Purple::ConfigSyncVerdict;
	using Kind = Purple::ConfigHeadKind;
	const auto version = [](const char *text,
			std::vector<Purple::ConfigVersion> parents) {
		return *Purple::MakeConfigVersion(text, parents);
	};
	const auto fp = [](const char *text) {
		return Purple::SettingsFingerprint(text);
	};
	const auto head = [](const Purple::ConfigVersion &version,
			const QString &writer, uint64_t seq = 1) {
		return Purple::ConfigHead{
			u"space"_q, writer, seq, version.key, version.lineage };
	};
	const auto settle = [](
			Purple::ConfigSyncState state,
			const QString &localFp,
			const Purple::ConfigChoicePlan &choice) {
		if (!choice.adopt.empty()) {
			const auto adopted = Purple::AdoptConfigHeads(
				state,
				localFp,
				choice.adopt);
			if (!adopted) {
				return std::optional<Purple::ConfigSyncState>();
			}
			state = *adopted;
		}
		for (const auto &head : choice.seen) {
			auto &seen = state.seenSeq[head.install];
			seen = std::max(seen, head.seq);
		}
		return std::make_optional(state);
	};
	const auto a = version("A", {});
	const auto b = version("B", { a });
	const auto c = version("C", { a });
	const auto revert = version("A", { b });
	auto state = Purple::ConfigSyncState();
	state.space = u"space"_q;
	state.install = u"mine"_q;
	state.base = a.key;
	state.baseLineage = a.lineage;

	const auto sameHeads = std::vector<Purple::ConfigHead>{
		head(c, u"pc"_q), head(revert, u"phone"_q) };
	const auto update = Purple::PlanConfigSync(fp("A"), state, sameHeads);
	CHECK(update.verdict == Verdict::UpdateReady);
	const auto apply = Purple::PlanConfigChoice(state, update, c.key);
	CHECK(apply.has_value());
	CHECK(apply && HeadKeys(apply->adopt) == std::vector<QString>({ c.key }));
	CHECK(apply && HeadInstalls(apply->seen)
		== std::vector<QString>({ u"phone"_q }));
	const auto updated = apply ? settle(state, fp("C"), *apply) : std::nullopt;
	CHECK(updated.has_value());
	CHECK(updated && Purple::PlanConfigSync(
		fp("C"),
		*updated,
		sameHeads).verdict == Verdict::UpToDate);

	const auto p = version("P", { a });
	const auto q = version("Q", { a });
	const auto k = version("A", { p, q });
	auto merged = state;
	merged.base = k.key;
	merged.baseLineage = k.lineage;
	merged.equiv = { a.key };
	const auto x = version("X", { a });
	const auto twinHeads = std::vector<Purple::ConfigHead>{
		head(k, u"twin"_q), head(x, u"pc"_q) };
	const auto beside = Purple::PlanConfigSync(fp("A"), merged, twinHeads);
	CHECK(beside.verdict == Verdict::UpdateReady);
	CHECK(ConfigKind(beside.classification, k.key) == Kind::Stale);
	const auto overTwin = Purple::PlanConfigChoice(merged, beside, x.key);
	CHECK(overTwin && HeadInstalls(overTwin->seen)
		== std::vector<QString>({ u"twin"_q }));
	const auto twinSettled = overTwin
		? settle(merged, fp("X"), *overTwin)
		: std::nullopt;
	CHECK(twinSettled && Purple::PlanConfigSync(
		fp("X"),
		*twinSettled,
		twinHeads).verdict == Verdict::UpToDate);

	const auto stranger = version("S", {});
	const auto edited = version("L", { stranger });
	const auto dirtyHeads = std::vector<Purple::ConfigHead>{
		head(p, u"pc"_q), head(edited, u"tv"_q) };
	const auto dirty = Purple::PlanConfigSync(fp("L"), merged, dirtyHeads);
	CHECK(dirty.verdict == Verdict::Adopt);
	CHECK(ConfigKind(dirty.classification, p.key) == Kind::Stale);
	const auto silent = Purple::PlanConfigChoice(merged, dirty, std::nullopt);
	CHECK(silent && HeadInstalls(silent->seen)
		== std::vector<QString>({ u"pc"_q }));
	const auto silentSettled = silent
		? settle(merged, fp("L"), *silent)
		: std::nullopt;
	CHECK(silentSettled && Purple::PlanConfigSync(
		fp("L"),
		*silentSettled,
		dirtyHeads).verdict == Verdict::UpToDate);

	const auto own = head(k, u"mine"_q, 4);
	const auto pickHeads = std::vector<Purple::ConfigHead>{
		head(p, u"pc"_q), head(stranger, u"tv"_q) };
	const auto choose = Purple::PlanConfigSync(
		fp("A"),
		merged,
		pickHeads,
		own);
	CHECK(choose.verdict == Verdict::Choose);
	const auto pick = Purple::PlanConfigChoice(merged, choose, stranger.key);
	CHECK(pick && pick->publish);
	CHECK(pick && HeadInstalls(pick->seen)
		== std::vector<QString>({ u"pc"_q }));
	auto parents = std::vector<QString>();
	for (const auto &parent : pick ? pick->parents
			: std::vector<Purple::ConfigVersion>()) {
		parents.push_back(parent.key);
	}
	CHECK(parents == std::vector<QString>({ stranger.key, k.key }));
	const auto picked = pick ? settle(merged, fp("S"), *pick) : std::nullopt;
	const auto afterPick = picked
		? Purple::PlanConfigSync(fp("S"), *picked, pickHeads, own)
		: Purple::ConfigSyncPlan();
	CHECK(afterPick.verdict == Verdict::LocalChanges);
	CHECK(afterPick.ownStale);
}

void TestConfigOwnHead() {
	Begin("config own head");
	using Verdict = Purple::ConfigSyncVerdict;
	const auto fp = [](const char *text) {
		return Purple::SettingsFingerprint(text);
	};
	const auto head = [](const Purple::ConfigVersion &version,
			const QString &writer, uint64_t seq) {
		return Purple::ConfigHead{
			u"space"_q, writer, seq, version.key, version.lineage };
	};
	const auto at = [](const QString &install,
			const Purple::ConfigVersion &base) {
		auto result = Purple::ConfigSyncState();
		result.space = u"space"_q;
		result.install = install;
		result.base = base.key;
		result.baseLineage = base.lineage;
		return result;
	};
	const auto confirm = [](Purple::ConfigSyncState state,
			const Purple::ConfigVersion &version) {
		state.base = version.key;
		state.baseLineage = version.lineage;
		return state;
	};
	const auto ordered = [](const std::vector<Purple::ConfigVersion> &list) {
		auto result = std::vector<QString>();
		for (const auto &version : list) {
			result.push_back(version.key);
		}
		return result;
	};
	const auto sorted = [&](const std::vector<Purple::ConfigVersion> &list) {
		auto result = ordered(list);
		std::sort(result.begin(), result.end());
		return result;
	};
	const auto written = [](const Purple::ConfigChoicePlan &choice) {
		return Purple::ParseConfigVersionKey(choice.write.key)->fingerprint;
	};
	const auto promiseHolds = [&](
			const Purple::ConfigSyncState &state,
			const QString &localFp,
			const std::vector<Purple::ConfigHead> &inventory,
			const Purple::ConfigHead &own,
			const QString &remote,
			Verdict expected) {
		const auto plan = Purple::PlanConfigSync(
			localFp,
			state,
			inventory,
			own);
		const auto choice = Purple::PlanConfigChoice(state, plan, remote);
		if (!choice || !choice->writeRemote || !choice->publish) {
			return false;
		}
		const auto next = Purple::AdoptConfigHeads(
			state,
			written(*choice),
			choice->adopt);
		if (!next) {
			return false;
		}
		const auto fresh = Purple::PlanConfigSync(
			written(*choice),
			*next,
			inventory,
			own);
		const auto proposal = Purple::PlanConfigChoice(
			*next,
			fresh,
			std::nullopt);
		return (fresh.verdict == expected)
			&& proposal
			&& proposal->publish
			&& (sorted(proposal->parents) == sorted(choice->parents));
	};
	const auto installA = u"in-a"_q;
	const auto installB = u"in-b"_q;
	const auto r = *Purple::MakeConfigVersion("R", {});
	const auto v = *Purple::MakeConfigVersion("V", { r });
	const auto w = *Purple::MakeConfigVersion("W", { r });
	auto stateA = at(installA, v);
	auto stateB = at(installB, w);
	stateB.seenSeq[installA] = 1;
	const auto headV = head(v, installA, 2);
	const auto headW = head(w, installB, 1);
	const auto start = std::vector<Purple::ConfigHead>{ headV, headW };

	const auto blindA = Purple::PlanConfigSync(fp("V"), stateA, start);
	CHECK(blindA.verdict == Verdict::Choose);
	CHECK(!blindA.ownHead);
	CHECK(!blindA.ownStale);
	const auto blindPickA = Purple::PlanConfigChoice(stateA, blindA, w.key);
	CHECK(!blindPickA->publish);
	const auto blindB = Purple::PlanConfigSync(fp("W"), stateB, start);
	const auto blindPickB = Purple::PlanConfigChoice(stateB, blindB, v.key);
	CHECK(!blindPickB->publish);
	const auto divergedA = Purple::AdoptConfigHeads(
		stateA,
		fp("W"),
		blindPickA->adopt);
	const auto divergedB = Purple::AdoptConfigHeads(
		stateB,
		fp("V"),
		blindPickB->adopt);
	CHECK(Purple::PlanConfigSync(fp("W"), *divergedA, start).verdict
		== Verdict::UpToDate);
	CHECK(Purple::PlanConfigSync(fp("V"), *divergedB, start).verdict
		== Verdict::UpToDate);
	CHECK(Purple::PlanConfigSync(fp("W"), *divergedA, start, headV).verdict
		== Verdict::LocalChanges);
	CHECK(Purple::PlanConfigSync(fp("V"), *divergedB, start, headW).verdict
		== Verdict::LocalChanges);

	const auto planA = Purple::PlanConfigSync(fp("V"), stateA, start, headV);
	CHECK(planA.verdict == Verdict::Choose);
	CHECK(planA.ownHead.has_value());
	CHECK_EQ(planA.ownHead->key, v.key);
	CHECK(!planA.ownStale);
	CHECK(HeadKeys(planA.offered) == std::vector<QString>({ w.key }));
	const auto pickA = Purple::PlanConfigChoice(stateA, planA, w.key);
	CHECK(pickA.has_value());
	CHECK(pickA->writeRemote);
	CHECK(pickA->publish);
	CHECK(ordered(pickA->parents) == std::vector<QString>({ w.key, v.key }));
	CHECK(promiseHolds(
		stateA,
		fp("V"),
		start,
		headV,
		w.key,
		Verdict::LocalChanges));
	const auto adoptedA = *Purple::AdoptConfigHeads(
		stateA,
		fp("W"),
		pickA->adopt);
	const auto freshA = Purple::PlanConfigSync(
		fp("W"),
		adoptedA,
		start,
		headV);
	CHECK(freshA.verdict == Verdict::LocalChanges);
	CHECK(freshA.ownStale);
	const auto resolvedA = *Purple::MakeConfigVersion("W", pickA->parents);
	const auto headA2 = head(resolvedA, installA, 3);
	const auto stateA2 = confirm(adoptedA, resolvedA);
	const auto sequential = std::vector<Purple::ConfigHead>{ headA2, headW };
	CHECK(Purple::PlanConfigSync(fp("W"), stateA2, sequential, headA2)
		.verdict == Verdict::UpToDate);
	const auto planB = Purple::PlanConfigSync(
		fp("W"),
		stateB,
		sequential,
		headW);
	CHECK(planB.verdict == Verdict::Adopt);
	CHECK(HeadKeys(planB.same) == std::vector<QString>({ resolvedA.key }));
	const auto adoptB = Purple::PlanConfigChoice(stateB, planB, std::nullopt);
	const auto adoptedB = Purple::AdoptConfigHeads(
		stateB,
		fp("W"),
		adoptB->adopt);
	CHECK(adoptedB.has_value());
	const auto settledB = Purple::PlanConfigSync(
		fp("W"),
		*adoptedB,
		sequential,
		headW);
	CHECK(settledB.verdict == Verdict::UpToDate);
	CHECK(!settledB.ownStale);

	const auto planB0 = Purple::PlanConfigSync(fp("W"), stateB, start, headW);
	CHECK(planB0.verdict == Verdict::Choose);
	const auto pickB = Purple::PlanConfigChoice(stateB, planB0, v.key);
	CHECK(ordered(pickB->parents) == std::vector<QString>({ v.key, w.key }));
	CHECK(promiseHolds(
		stateB,
		fp("W"),
		start,
		headW,
		v.key,
		Verdict::LocalChanges));
	const auto resolvedB = *Purple::MakeConfigVersion("V", pickB->parents);
	const auto headB2 = head(resolvedB, installB, 2);
	const auto stateB2 = confirm(
		*Purple::AdoptConfigHeads(stateB, fp("V"), pickB->adopt),
		resolvedB);
	const auto crossed = std::vector<Purple::ConfigHead>{ headA2, headB2 };
	const auto checkA = Purple::PlanConfigSync(
		fp("W"),
		stateA2,
		crossed,
		headA2);
	const auto checkB = Purple::PlanConfigSync(
		fp("V"),
		stateB2,
		crossed,
		headB2);
	CHECK(checkA.verdict == Verdict::Choose);
	CHECK(HeadKeys(checkA.offered) == std::vector<QString>({ resolvedB.key }));
	CHECK(checkB.verdict == Verdict::Choose);
	CHECK(HeadKeys(checkB.offered) == std::vector<QString>({ resolvedA.key }));
	const auto keepA = Purple::PlanConfigChoice(stateA2, checkA, std::nullopt);
	CHECK(ordered(keepA->parents) == std::vector<QString>({
		resolvedB.key, resolvedA.key }));
	const auto finalA = *Purple::MakeConfigVersion("W", keepA->parents);
	const auto headA3 = head(finalA, installA, 4);
	const auto stateA3 = confirm(stateA2, finalA);
	const auto settled = std::vector<Purple::ConfigHead>{ headA3, headB2 };
	CHECK(Purple::PlanConfigSync(fp("W"), stateA3, settled, headA3).verdict
		== Verdict::UpToDate);
	const auto updateB = Purple::PlanConfigSync(
		fp("V"),
		stateB2,
		settled,
		headB2);
	CHECK(updateB.verdict == Verdict::UpdateReady);
	const auto applyB = Purple::PlanConfigChoice(stateB2, updateB, finalA.key);
	CHECK(!applyB->publish);
	const auto stateB3 = Purple::AdoptConfigHeads(
		stateB2,
		fp("W"),
		applyB->adopt);
	const auto doneB = Purple::PlanConfigSync(
		fp("W"),
		*stateB3,
		settled,
		headB2);
	CHECK(doneB.verdict == Verdict::UpToDate);
	CHECK(!doneB.ownStale);

	const auto x = *Purple::MakeConfigVersion("X", { r });
	const auto y = *Purple::MakeConfigVersion("Y", { r });
	const auto two = std::vector<Purple::ConfigHead>{
		headV, headW, head(x, u"in-c"_q, 1) };
	const auto conflict = Purple::PlanConfigSync(fp("V"), stateA, two, headV);
	CHECK(conflict.verdict == Verdict::Conflict);
	const auto pickTwo = Purple::PlanConfigChoice(stateA, conflict, w.key);
	CHECK(ordered(pickTwo->parents) == std::vector<QString>({ w.key, x.key }));
	CHECK(promiseHolds(stateA, fp("V"), two, headV, w.key, Verdict::Choose));
	auto three = two;
	three.push_back(head(y, u"in-d"_q, 1));
	const auto pickThree = Purple::PlanConfigChoice(
		stateA,
		Purple::PlanConfigSync(fp("V"), stateA, three, headV),
		w.key);
	CHECK(ordered(pickThree->parents) == std::vector<QString>({
		x.key, y.key }));
	CHECK(promiseHolds(
		stateA,
		fp("V"),
		three,
		headV,
		w.key,
		Verdict::Conflict));

	const auto dirtySame = *Purple::MakeConfigVersion("D", {});
	const auto dirtyHeads = std::vector<Purple::ConfigHead>{
		headV, head(dirtySame, u"in-c"_q, 1) };
	const auto sameWhileDirty = Purple::PlanConfigSync(
		fp("D"),
		stateA,
		dirtyHeads,
		headV);
	CHECK(sameWhileDirty.verdict == Verdict::Adopt);
	CHECK(!sameWhileDirty.ownStale);
	const auto adoptedDirty = *Purple::AdoptConfigHeads(
		stateA,
		fp("D"),
		sameWhileDirty.same);
	const auto staleAfterAdopt = Purple::PlanConfigSync(
		fp("D"),
		adoptedDirty,
		dirtyHeads,
		headV);
	CHECK(staleAfterAdopt.verdict == Verdict::LocalChanges);
	CHECK(staleAfterAdopt.ownStale);
	const auto mergeOwn = Purple::PlanConfigChoice(
		adoptedDirty,
		staleAfterAdopt,
		std::nullopt);
	CHECK(ordered(mergeOwn->parents) == std::vector<QString>({
		dirtySame.key, v.key }));
	CHECK(Purple::MakeConfigVersion("D", mergeOwn->parents).has_value());
	CHECK(Purple::PlanConfigSync(fp("D"), adoptedDirty, dirtyHeads).verdict
		== Verdict::UpToDate);
	const auto dirtyDescendant = *Purple::MakeConfigVersion("D", { v });
	const auto descendantHeads = std::vector<Purple::ConfigHead>{
		headV, head(dirtyDescendant, u"in-c"_q, 1) };
	const auto adoptedDescendant = *Purple::AdoptConfigHeads(
		stateA,
		fp("D"),
		Purple::PlanConfigSync(fp("D"), stateA, descendantHeads, headV).same);
	const auto keptDescendant = Purple::PlanConfigSync(
		fp("D"),
		adoptedDescendant,
		descendantHeads,
		headV);
	CHECK(keptDescendant.verdict == Verdict::UpToDate);
	CHECK(!keptDescendant.ownStale);

	const auto u = *Purple::MakeConfigVersion("U", { v });
	const auto updateHeads = std::vector<Purple::ConfigHead>{
		headV, head(u, installB, 1) };
	const auto update = Purple::PlanConfigSync(
		fp("V"),
		stateA,
		updateHeads,
		headV);
	CHECK(update.verdict == Verdict::UpdateReady);
	CHECK(!update.ownStale);
	const auto applied = *Purple::AdoptConfigHeads(
		stateA,
		fp("U"),
		Purple::PlanConfigChoice(stateA, update, u.key)->adopt);
	const auto afterUpdate = Purple::PlanConfigSync(
		fp("U"),
		applied,
		updateHeads,
		headV);
	CHECK(afterUpdate.verdict == Verdict::UpToDate);
	CHECK(!afterUpdate.ownStale);
	CHECK(Purple::PlanConfigSync(fp("V edited"), stateA, {}, headV).verdict
		== Verdict::LocalChanges);
	const auto ownLocal = Purple::PlanConfigChoice(
		stateA,
		Purple::PlanConfigSync(fp("V edited"), stateA, {}, headV),
		std::nullopt);
	CHECK(ordered(ownLocal->parents) == std::vector<QString>({ v.key }));

	auto link = v;
	auto chain = std::vector<Purple::ConfigVersion>();
	for (auto index = 0; index != 70; ++index) {
		link = *Purple::MakeConfigVersion(
			"n" + QByteArray::number(index),
			{ link });
		chain.push_back(link);
	}
	CHECK_EQ(link.lineage.size(), 64);
	CHECK(std::find(link.lineage.begin(), link.lineage.end(), v.key)
		== link.lineage.end());
	const auto consumer = at(installA, link);
	const auto window = Purple::PlanConfigSync(
		fp("n69"),
		consumer,
		{},
		headV);
	CHECK(window.verdict == Verdict::UpToDate);
	CHECK(!window.ownStale);
	const auto branch = *Purple::MakeConfigVersion("B", { chain[60] });
	const auto divergent = Purple::PlanConfigSync(
		fp("n69"),
		consumer,
		{},
		head(branch, installA, 9));
	CHECK(divergent.verdict == Verdict::LocalChanges);
	CHECK(divergent.ownStale);

	const auto keptBase = *Purple::MakeConfigVersion("K", {});
	const auto sameContent = *Purple::MakeConfigVersion("K", { keptBase });
	const auto concurrent = *Purple::MakeConfigVersion("O", { keptBase });
	const auto keptState = at(installA, keptBase);
	const auto ownKept = head(keptBase, installA, 1);
	const auto keptHeads = std::vector<Purple::ConfigHead>{
		ownKept,
		head(sameContent, u"in-c"_q, 1),
		head(concurrent, u"in-d"_q, 1),
	};
	const auto keptConflict = Purple::PlanConfigSync(
		fp("K edited"),
		keptState,
		keptHeads,
		ownKept);
	CHECK(keptConflict.verdict == Verdict::Conflict);
	const auto pickKept = Purple::PlanConfigChoice(
		keptState,
		keptConflict,
		sameContent.key);
	CHECK(pickKept->writeRemote);
	CHECK(!pickKept->publish);
	const auto keptNext = *Purple::AdoptConfigHeads(
		keptState,
		fp("K"),
		pickKept->adopt);
	CHECK_EQ(keptNext.base, sameContent.key);
	CHECK(keptNext.equiv == std::vector<QString>({ keptBase.key }));
	CHECK(Purple::PlanConfigSync(fp("K"), keptNext, keptHeads, ownKept)
		.verdict == Verdict::UpdateReady);

	const auto invalid = [&](const Purple::ConfigSyncState &state,
			const Purple::ConfigHead &own) {
		const auto plan = Purple::PlanConfigSync(fp("V"), state, start, own);
		return plan.verdict == Verdict::Invalid
			&& plan.same.empty()
			&& plan.offered.empty()
			&& !plan.ownStale;
	};
	auto foreign = headV;
	foreign.space = u"other"_q;
	CHECK(invalid(stateA, foreign));
	CHECK(invalid(stateA, head(v, installB, 2)));
	CHECK(invalid(stateA, head(v, installA, 0)));
	auto badKey = headV;
	badKey.key = u"2.bad"_q;
	CHECK(invalid(stateA, badKey));
	auto badLineage = headV;
	badLineage.lineage = { v.key };
	CHECK(invalid(stateA, badLineage));
	auto preview = Purple::ConfigSyncState();
	preview.space = u"space"_q;
	CHECK(Purple::PlanConfigSync(fp("V"), preview, start).verdict
		== Verdict::Choose);
	CHECK(invalid(preview, head(v, QString(), 2)));
	auto unposted = stateA;
	unposted.base.clear();
	unposted.baseLineage.clear();
	CHECK(invalid(unposted, headV));
	unposted.pending = v.key;
	const auto sending = Purple::PlanConfigSync(
		fp("V"),
		unposted,
		start,
		headV);
	CHECK(sending.verdict == Verdict::Pending);
	CHECK(!sending.ownStale);
	CHECK(!Purple::PlanConfigChoice(unposted, sending, std::nullopt));

	const auto mine = *Purple::MakeConfigVersion("M", {});
	const auto twin = *Purple::MakeConfigVersion(
		"M",
		{ *Purple::MakeConfigVersion("T", {}) });
	auto equivalentOnly = at(installA, twin);
	equivalentOnly.equiv = { mine.key };
	CHECK(std::find(
		twin.lineage.begin(),
		twin.lineage.end(),
		mine.key) == twin.lineage.end());
	const auto equivalentOwn = Purple::PlanConfigSync(
		fp("M"),
		equivalentOnly,
		{},
		head(mine, installA, 1));
	CHECK(equivalentOwn.verdict == Verdict::UpToDate);
	CHECK(!equivalentOwn.ownStale);

	const auto same = [](const Purple::ConfigSyncPlan &a,
			const Purple::ConfigSyncPlan &b) {
		return a.verdict == b.verdict
			&& HeadKeys(a.offered) == HeadKeys(b.offered)
			&& HeadKeys(a.same) == HeadKeys(b.same)
			&& a.classification.split == b.classification.split
			&& a.classification.heads.size() == b.classification.heads.size()
			&& !b.ownHead
			&& !b.ownStale;
	};
	const auto cases = std::vector<std::tuple<
		QString,
		Purple::ConfigSyncState,
		std::vector<Purple::ConfigHead>>>{
		{ fp("V"), stateA, start },
		{ fp("W"), *divergedA, start },
		{ fp("D"), adoptedDirty, dirtyHeads },
		{ fp("V edited"), stateA, {} },
		{ fp("V"), stateA, three },
		{ fp("V"), preview, start },
		{ fp("V"), unposted, start },
		{ fp("n69"), consumer, {} },
	};
	for (const auto &[localFp, state, heads] : cases) {
		CHECK(same(
			Purple::PlanConfigSync(localFp, state, heads),
			Purple::PlanConfigSync(localFp, state, heads, std::nullopt)));
	}
}

[[nodiscard]] QString Unified(const Purple::ConfigTextDiff &diff) {
	auto result = QString();
	for (const auto &hunk : diff.hunks) {
		result += u"@@ -%1,%2 +%3,%4 @@\n"_q
			.arg(hunk.oldStart)
			.arg(hunk.oldCount)
			.arg(hunk.newStart)
			.arg(hunk.newCount);
		for (const auto &line : hunk.lines) {
			switch (line.kind) {
			case Purple::ConfigDiffLineKind::Context: result += u' '; break;
			case Purple::ConfigDiffLineKind::Removed: result += u'-'; break;
			case Purple::ConfigDiffLineKind::Added: result += u'+'; break;
			}
			result += line.text + u'\n';
		}
	}
	return result;
}

[[nodiscard]] bool NumberedConsistently(const Purple::ConfigTextDiff &diff) {
	for (const auto &hunk : diff.hunks) {
		auto oldLine = hunk.oldCount ? hunk.oldStart : hunk.oldStart + 1;
		auto newLine = hunk.newCount ? hunk.newStart : hunk.newStart + 1;
		auto oldCount = 0;
		auto newCount = 0;
		for (const auto &line : hunk.lines) {
			const auto context = (line.kind
				== Purple::ConfigDiffLineKind::Context);
			const auto removed = (line.kind
				== Purple::ConfigDiffLineKind::Removed);
			const auto added = (line.kind
				== Purple::ConfigDiffLineKind::Added);
			if (context || removed) {
				if (line.oldLine != oldLine++) {
					return false;
				}
				++oldCount;
			} else if (line.oldLine != 0) {
				return false;
			}
			if (context || added) {
				if (line.newLine != newLine++) {
					return false;
				}
				++newCount;
			} else if (line.newLine != 0) {
				return false;
			}
		}
		if (oldCount != hunk.oldCount || newCount != hunk.newCount) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] int LongestCommon(const QStringList &a, const QStringList &b) {
	auto table = std::vector<std::vector<int>>(
		a.size() + 1,
		std::vector<int>(b.size() + 1, 0));
	for (auto i = 1; i <= a.size(); ++i) {
		for (auto j = 1; j <= b.size(); ++j) {
			table[i][j] = (a[i - 1] == b[j - 1])
				? (table[i - 1][j - 1] + 1)
				: std::max(table[i - 1][j], table[i][j - 1]);
		}
	}
	return table[a.size()][b.size()];
}

// A randomized model of two to five devices sharing one space. Each device
// holds a settings text, its sync state and its own newest head. A device
// acts on a snapshot of everyone's heads that is refreshed only now and then,
// so devices routinely decide on stale views, as they do when checks race
// with posts. On each step one device either edits its text or checks and
// acts on a random answer, the way the clients do: an update or a pick writes
// the head's text, the completion adopts the choice's heads and records its
// seen heads, and a post happens only when the fresh plan on the same heads
// proposes one (keeping this device's text, without adopting anything).
// Every fourth run starts from the shape a review found: everyone at one
// version B, one device that went to other settings and back to B's text on
// its own history, and two devices that each changed B without seeing the
// other. The first device must not be offered one change as an update while
// the other stays hidden behind the same-content head.
// The checks are the planner's promises:
// - an update hides no other content: every other head is Stale, Same or an
//   Ahead head carrying the offered content;
// - right after an update or a silent adoption the same heads give UpToDate
//   or LocalChanges, never a choice that would take the device back;
// - a pick or a kept text publishes exactly what the fresh plan proposes;
// - no plan is Invalid or Pending, and every offered answer is accepted;
// - the devices never all report UpToDate while their texts differ.
void TestConfigConvergence() {
	Begin("config convergence simulation");
	using Verdict = Purple::ConfigSyncVerdict;
	using Kind = Purple::ConfigHeadKind;
	struct Device {
		QString install;
		Purple::ConfigSyncState state;
		QByteArray text;
		std::optional<Purple::ConfigHead> own;
		uint64_t seq = 0;
	};
	const QByteArray pool[] = { "c0", "c1", "c2", "c3" };
	const auto fp = [](const QByteArray &text) {
		return Purple::SettingsFingerprint(text);
	};
	const auto keyFp = [](const QString &key) {
		return Purple::ParseConfigVersionKey(key)->fingerprint;
	};
	const auto keySet = [](const std::vector<Purple::ConfigVersion> &list) {
		auto result = std::vector<QString>();
		for (const auto &version : list) {
			result.push_back(version.key);
		}
		std::sort(result.begin(), result.end());
		return result;
	};
	auto texts = std::map<QString, QByteArray>();
	auto failures = std::map<QString, int>();
	auto verdicts = std::map<Verdict, int>();
	auto rng = std::mt19937(20260930);
	auto run = 0;
	auto step = 0;
	const auto fail = [&](const QString &what) {
		if (!failures[what]++) {
			std::printf("  first '%s' at run %d step %d\n",
				qPrintable(what), run, step);
		}
	};
	const auto publish = [&](Device &device,
			const std::vector<Purple::ConfigVersion> &parents) {
		const auto version = Purple::MakeConfigVersion(device.text, parents);
		if (!version) {
			fail(u"unbuildable publish"_q);
			return;
		}
		texts[version->key] = device.text;
		device.own = Purple::ConfigHead{
			u"space"_q, device.install, ++device.seq,
			version->key, version->lineage };
		auto &state = device.state;
		if (state.base.isEmpty() || keyFp(state.base) != fp(device.text)) {
			state.equiv.clear();
		}
		state.base = version->key;
		state.baseLineage = version->lineage;
		state.equiv.erase(
			std::remove(state.equiv.begin(), state.equiv.end(), version->key),
			state.equiv.end());
	};
	const auto complete = [&](Device &device,
			const Purple::ConfigChoicePlan &choice) {
		auto next = device.state;
		if (!choice.adopt.empty()) {
			const auto adopted = Purple::AdoptConfigHeads(
				device.state,
				fp(device.text),
				choice.adopt);
			if (!adopted) {
				fail(u"adoption refused"_q);
				return false;
			}
			next = *adopted;
		}
		for (const auto &head : choice.seen) {
			auto &seen = next.seenSeq[head.install];
			seen = std::max(seen, head.seq);
		}
		device.state = next;
		return true;
	};
	for (run = 0; run != 400; ++run) {
		const auto shaped = (run % 4 == 0);
		const auto count = shaped ? 4 : 2 + int(rng() % 4);
		auto devices = std::vector<Device>(count);
		for (auto i = 0; i != count; ++i) {
			devices[i].install = u"in-%1"_q.arg(i);
			devices[i].state.space = u"space"_q;
			devices[i].state.install = devices[i].install;
			devices[i].text = pool[rng() % 2];
		}
		if (shaped) {
			const auto post = [&](
					Device &device,
					const QByteArray &text,
					const std::vector<Purple::ConfigVersion> &parents) {
				device.text = text;
				publish(device, parents);
				return Purple::ConfigVersion{
					device.own->key,
					{},
					device.own->lineage };
			};
			const auto b = post(devices[0], pool[0], {});
			for (auto i = 1; i != count; ++i) {
				devices[i].state.base = b.key;
				devices[i].state.baseLineage = b.lineage;
				devices[i].state.seenSeq[devices[0].install] = 1;
			}
			post(devices[1], pool[0], { post(devices[1], pool[2], { b }) });
			post(devices[2], pool[1], { b });
			post(devices[3], pool[3], { b });
		}
		const auto inventory = [&] {
			auto result = std::vector<Purple::ConfigHead>();
			for (const auto &device : devices) {
				if (device.own) {
					result.push_back(*device.own);
				}
			}
			return result;
		};
		auto snapshot = std::vector<Purple::ConfigHead>();
		auto acted = std::vector<bool>(count, true);
		for (step = 0; step != 90; ++step) {
			const auto index = int(rng() % count);
			if (acted[index] || rng() % 3 == 0) {
				snapshot = inventory();
				std::fill(acted.begin(), acted.end(), false);
			}
			acted[index] = true;
			auto &device = devices[index];
			if (rng() % 5 == 0) {
				device.text = pool[rng() % 4];
				continue;
			}
			const auto before = std::make_tuple(
				device.text,
				device.state.base,
				device.state.seenSeq,
				device.seq);
			const auto &heads = snapshot;
			const auto plan = Purple::PlanConfigSync(
				fp(device.text),
				device.state,
				heads,
				device.own);
			++verdicts[plan.verdict];
			switch (plan.verdict) {
			case Verdict::Invalid:
				fail(u"invalid plan"_q);
				break;
			case Verdict::Pending:
				fail(u"pending plan"_q);
				break;
			case Verdict::UpToDate:
				break;
			case Verdict::Adopt: {
				const auto choice = Purple::PlanConfigChoice(
					device.state,
					plan,
					std::nullopt);
				if (!choice) {
					fail(u"adopt refused"_q);
				} else if (complete(device, *choice)) {
					const auto after = Purple::PlanConfigSync(
						fp(device.text),
						device.state,
						heads,
						device.own);
					if (after.verdict != Verdict::UpToDate
						&& after.verdict != Verdict::LocalChanges) {
						fail(u"adoption leaves a choice"_q);
					}
				}
			} break;
			case Verdict::Empty:
			case Verdict::LocalChanges: {
				if (rng() % 4 == 0) {
					break;
				}
				const auto choice = Purple::PlanConfigChoice(
					device.state,
					plan,
					std::nullopt);
				if (!choice || !choice->publish) {
					fail(u"local publish refused"_q);
				} else {
					publish(device, choice->parents);
				}
			} break;
			case Verdict::UpdateReady:
			case Verdict::Choose:
			case Verdict::Conflict: {
				if (rng() % 4 == 0) {
					break;
				}
				const auto update = (plan.verdict == Verdict::UpdateReady);
				auto key = std::optional<QString>();
				if (update || rng() % 2) {
					key = plan.offered[rng() % plan.offered.size()].key;
				}
				const auto choice = Purple::PlanConfigChoice(
					device.state,
					plan,
					key);
				if (!choice) {
					fail(u"offered answer refused"_q);
					break;
				}
				if (update) {
					const auto offered = keyFp(plan.offered.front().key);
					for (const auto &outcome : plan.classification.heads) {
						if (outcome.kind != Kind::Stale
							&& outcome.kind != Kind::Same
							&& !(outcome.kind == Kind::Ahead
								&& keyFp(outcome.head.key) == offered)) {
							fail(u"update hides a change"_q);
						}
					}
				}
				if (choice->writeRemote) {
					device.text = texts[choice->write.key];
				}
				if (!complete(device, *choice)) {
					break;
				}
				const auto fresh = Purple::PlanConfigSync(
					fp(device.text),
					device.state,
					heads,
					device.own);
				const auto proposal = Purple::PlanConfigChoice(
					device.state,
					fresh,
					std::nullopt);
				const auto proposed = proposal
					&& proposal->publish
					&& proposal->adopt.empty()
					&& (fresh.verdict == Verdict::Empty
						|| fresh.verdict == Verdict::LocalChanges
						|| fresh.verdict == Verdict::Choose
						|| fresh.verdict == Verdict::Conflict);
				if (update) {
					if (fresh.verdict != Verdict::UpToDate
						&& fresh.verdict != Verdict::LocalChanges) {
						fail(u"update leaves a choice"_q);
					}
					break;
				} else if (choice->publish != proposed) {
					fail(key
						? u"pick breaks its promise"_q
						: u"keep breaks its promise"_q);
				} else if (proposed
					&& keySet(choice->parents) != keySet(proposal->parents)) {
					fail(u"promised parents differ"_q);
				}
				if (proposed) {
					publish(device, proposal->parents);
				}
			} break;
			}
			if (before == std::make_tuple(
					device.text,
					device.state.base,
					device.state.seenSeq,
					device.seq)) {
				continue;
			}
			const auto everyone = inventory();
			auto allUpToDate = true;
			auto sameText = true;
			for (const auto &other : devices) {
				const auto check = Purple::PlanConfigSync(
					fp(other.text),
					other.state,
					everyone,
					other.own);
				if (check.verdict == Verdict::Invalid) {
					fail(u"invalid state"_q);
				}
				allUpToDate &= (check.verdict == Verdict::UpToDate);
				sameText &= (other.text == devices.front().text);
			}
			if (allUpToDate && !sameText) {
				fail(u"silent divergence"_q);
			}
		}
	}
	for (const auto &[what, count] : failures) {
		Report(false, u"%1: %2 times"_q.arg(what).arg(count), __LINE__);
	}
	CHECK(failures.empty());
	CHECK(verdicts[Verdict::UpdateReady] > 100);
	CHECK(verdicts[Verdict::Conflict] > 100);
	CHECK(verdicts[Verdict::Choose] > 100);
	CHECK(verdicts[Verdict::Adopt] > 100);
	CHECK(verdicts[Verdict::LocalChanges] > 100);
}

void TestConfigDiff() {
	Begin("config diff");
	using Kind = Purple::ConfigDiffLineKind;
	const auto diff = [](const char *before, const char *after,
			int context = 3) {
		return Purple::DiffConfigText(before, after, context);
	};

	const auto same = diff("a\nb\n", "a\nb\n");
	CHECK(same.identical);
	CHECK(same.hunks.empty());
	CHECK_EQ(same.added, 0);
	CHECK_EQ(same.removed, 0);
	CHECK(!same.truncated);
	CHECK(diff("", "").identical);
	CHECK(diff("a\r\nb\r\n", "a\nb").identical);
	CHECK(diff("a\nb", "a\nb\n").identical);
	CHECK(!diff("a\n", "a\n\n").identical);
	CHECK(!diff("a\n", "a \n").identical);

	const auto inserted = diff("a\nb\nc\n", "a\nb\nX\nc\n");
	CHECK(!inserted.identical);
	CHECK_EQ(inserted.added, 1);
	CHECK_EQ(inserted.removed, 0);
	CHECK_EQ(Unified(inserted),
		u"@@ -1,3 +1,4 @@\n a\n b\n+X\n c\n"_q);
	CHECK(NumberedConsistently(inserted));
	CHECK(inserted.hunks.front().lines[2].kind == Kind::Added);
	CHECK_EQ(inserted.hunks.front().lines[2].oldLine, 0);
	CHECK_EQ(inserted.hunks.front().lines[2].newLine, 3);
	CHECK_EQ(inserted.hunks.front().lines[3].oldLine, 3);
	CHECK_EQ(inserted.hunks.front().lines[3].newLine, 4);
	CHECK_EQ(Unified(diff("", "a\nb\n")), u"@@ -0,0 +1,2 @@\n+a\n+b\n"_q);
	CHECK_EQ(Unified(diff("a\n", "")), u"@@ -1,1 +0,0 @@\n-a\n"_q);
	const auto deleted = diff("a\nb\nc\nd\n", "a\nc\nd\n");
	CHECK_EQ(deleted.removed, 1);
	CHECK_EQ(deleted.added, 0);
	CHECK_EQ(Unified(deleted), u"@@ -1,4 +1,3 @@\n a\n-b\n c\n d\n"_q);
	CHECK(NumberedConsistently(deleted));
	CHECK_EQ(Unified(diff("a\nb\nc\n", "a\nB\nc\n")),
		u"@@ -1,3 +1,3 @@\n a\n-b\n+B\n c\n"_q);
	CHECK_EQ(Unified(diff("a\r\nb\r\nc\r\n", "a\r\nB\r\nc\r\n")),
		u"@@ -1,3 +1,3 @@\n a\n-b\n+B\n c\n"_q);
	CHECK_EQ(Unified(diff("a\r\nb\r\n", "a\nb\nc")),
		u"@@ -1,2 +1,3 @@\n a\n b\n+c\n"_q);
	CHECK_EQ(Unified(diff("a\nb", "a\nc")), u"@@ -1,2 +1,2 @@\n a\n-b\n+c\n"_q);
	CHECK_EQ(Unified(diff("a\nb\n", "b\na\n", 0)),
		u"@@ -1,1 +0,0 @@\n-a\n@@ -2,0 +2,1 @@\n+a\n"_q);
	CHECK_EQ(Unified(diff("a\nb\nc\n", "a\nB\nc\n", -5)),
		u"@@ -2,1 +2,1 @@\n-b\n+B\n"_q);
	const auto lenient = diff("\xff\xfe ok\n", "ok\n");
	CHECK_EQ(lenient.hunks.front().lines.front().text,
		QString(u"�� ok"_q));

	auto twenty = QByteArray();
	for (auto index = 1; index <= 20; ++index) {
		twenty += "line " + QByteArray::number(index) + "\n";
	}
	auto near = twenty;
	near.replace("line 5\n", "five\n").replace("line 11\n", "eleven\n");
	const auto merged = Purple::DiffConfigText(twenty, near);
	CHECK_EQ(merged.hunks.size(), 1);
	CHECK_EQ(merged.hunks.front().oldStart, 2);
	CHECK_EQ(merged.hunks.front().oldCount, 13);
	CHECK_EQ(merged.hunks.front().newStart, 2);
	CHECK_EQ(merged.hunks.front().newCount, 13);
	CHECK(NumberedConsistently(merged));
	auto far = twenty;
	far.replace("line 5\n", "five\n").replace("line 13\n", "thirteen\n");
	const auto split = Purple::DiffConfigText(twenty, far);
	CHECK_EQ(split.hunks.size(), 2);
	CHECK_EQ(split.hunks[0].oldStart, 2);
	CHECK_EQ(split.hunks[0].oldCount, 7);
	CHECK_EQ(split.hunks[1].oldStart, 10);
	CHECK_EQ(split.hunks[1].oldCount, 7);
	CHECK_EQ(split.added, 2);
	CHECK_EQ(split.removed, 2);
	CHECK(NumberedConsistently(split));
	auto edges = twenty;
	edges.replace("line 1\n", "one\n").replace("line 20\n", "twenty\n");
	const auto atEdges = Purple::DiffConfigText(twenty, edges, 2);
	CHECK_EQ(atEdges.hunks.size(), 2);
	CHECK_EQ(atEdges.hunks[0].oldStart, 1);
	CHECK_EQ(atEdges.hunks[0].oldCount, 3);
	CHECK_EQ(atEdges.hunks[1].oldStart, 18);
	CHECK_EQ(atEdges.hunks[1].oldCount, 3);

	auto seed = uint32_t(12345);
	const auto next = [&] {
		seed = seed * 1103515245u + 12345u;
		return int((seed >> 16) & 0x7fff);
	};
	auto minimal = true;
	auto reconstructed = true;
	for (auto round = 0; round != 300; ++round) {
		auto a = QStringList();
		auto b = QStringList();
		const auto alphabet = 2 + next() % 3;
		for (auto count = next() % 14; count != 0; --count) {
			a.push_back(QString(QChar(u'a' + next() % alphabet)));
		}
		for (auto count = next() % 14; count != 0; --count) {
			b.push_back(QString(QChar(u'a' + next() % alphabet)));
		}
		const auto text = [](const QStringList &lines) {
			return lines.isEmpty()
				? QByteArray()
				: (lines.join(u'\n') + u'\n').toUtf8();
		};
		const auto result = Purple::DiffConfigText(
			text(a),
			text(b),
			1000);
		auto oldSide = QStringList();
		auto newSide = QStringList();
		for (const auto &hunk : result.hunks) {
			for (const auto &line : hunk.lines) {
				if (line.kind != Kind::Added) {
					oldSide.push_back(line.text);
				}
				if (line.kind != Kind::Removed) {
					newSide.push_back(line.text);
				}
			}
		}
		if (result.identical) {
			oldSide = a;
			newSide = b;
		}
		reconstructed = reconstructed
			&& (oldSide == a)
			&& (newSide == b)
			&& (result.identical == (a == b))
			&& NumberedConsistently(result);
		minimal = minimal
			&& (result.added + result.removed
				== a.size() + b.size() - 2 * LongestCommon(a, b));
	}
	CHECK(reconstructed);
	CHECK(minimal);

	auto large = QByteArray();
	auto index = 0;
	while (large.size() < 256 * 1024 - 64) {
		large += "key_" + QByteArray::number(index++)
			+ " = \"value for this line\"\n";
	}
	auto edited = large;
	auto changes = 0;
	for (auto line = 250; line < index; line += 500) {
		const auto from = "key_" + QByteArray::number(line) + " = ";
		const auto to = "key_" + QByteArray::number(line) + "_edited = ";
		edited.replace(from, to);
		++changes;
	}
	edited.insert(0, "# a new first line\n");
	auto timer = QElapsedTimer();
	timer.start();
	const auto big = Purple::DiffConfigText(large, edited);
	const auto elapsed = timer.elapsed();
	CHECK(large.size() <= 256 * 1024);
	CHECK(!big.truncated);
	CHECK_EQ(big.removed, changes);
	CHECK_EQ(big.added, changes + 1);
	CHECK_EQ(big.hunks.size(), changes + 1);
	CHECK(NumberedConsistently(big));
	CHECK(elapsed < 2000);

	auto unrelated = QByteArray();
	index = 0;
	while (unrelated.size() < 256 * 1024 - 64) {
		unrelated += "other_" + QByteArray::number(index++) + " = 1\n";
	}
	timer.start();
	const auto replaced = Purple::DiffConfigText(large, unrelated);
	CHECK(timer.elapsed() < 2000);
	CHECK(replaced.truncated);
	CHECK_EQ(replaced.hunks.size(), 1);
	CHECK_EQ(replaced.removed, large.count('\n'));
	CHECK_EQ(replaced.added, unrelated.count('\n'));

	auto repetitive = QByteArray();
	auto shifted = QByteArray();
	for (auto block = 0; block != 2048; ++block) {
		repetitive += QByteArray("x\n").repeated(62) + "y\n";
		shifted += QByteArray("x\n").repeated(62) + "z\n";
	}
	timer.start();
	const auto pathological = Purple::DiffConfigText(repetitive, shifted);
	CHECK(timer.elapsed() < 2000);
	CHECK(pathological.truncated);

	const auto lines = [](const char *prefix, int count) {
		auto result = QByteArray();
		for (auto index = 0; index != count; ++index) {
			result += prefix + QByteArray::number(index) + "\n";
		}
		return result;
	};
	const auto atLimit = Purple::DiffConfigText(
		lines("old ", Purple::kConfigDiffEditLimit / 2),
		lines("new ", Purple::kConfigDiffEditLimit / 2));
	CHECK(!atLimit.truncated);
	CHECK_EQ(atLimit.removed + atLimit.added, Purple::kConfigDiffEditLimit);
	const auto overLimit = Purple::DiffConfigText(
		lines("old ", Purple::kConfigDiffEditLimit / 2 + 1),
		lines("new ", Purple::kConfigDiffEditLimit / 2));
	CHECK(overLimit.truncated);
	CHECK(!overLimit.identical);
	CHECK_EQ(overLimit.hunks.size(), 1);
	CHECK_EQ(overLimit.removed, Purple::kConfigDiffEditLimit / 2 + 1);
	CHECK_EQ(overLimit.added, Purple::kConfigDiffEditLimit / 2);
	CHECK_EQ(overLimit.hunks.front().oldStart, 1);
	CHECK_EQ(overLimit.hunks.front().oldCount, overLimit.removed);
	CHECK_EQ(overLimit.hunks.front().newStart, 1);
	CHECK_EQ(overLimit.hunks.front().newCount, overLimit.added);
	CHECK(overLimit.hunks.front().lines.front().kind == Kind::Removed);
	CHECK(overLimit.hunks.front().lines.back().kind == Kind::Added);
	CHECK(NumberedConsistently(overLimit));
	const auto wideButClose = Purple::DiffConfigText(
		lines("same ", 5000) + lines("old ", 450),
		lines("same ", 5000) + lines("new ", 450) + lines("same ", 10));
	CHECK(!wideButClose.truncated);
	CHECK_EQ(wideButClose.removed, 450);
	CHECK_EQ(wideButClose.added, 460);
}

[[nodiscard]] QStringList Changes(const Purple::ConfigChangeSummary &summary) {
	auto result = QStringList();
	for (const auto &entry : summary.entries) {
		const auto kind = (entry.kind == Purple::ConfigChangeKind::Added)
			? u"Added"_q
			: (entry.kind == Purple::ConfigChangeKind::Removed)
			? u"Removed"_q
			: u"Changed"_q;
		result.push_back(kind + u" "_q + entry.table + u" / "_q + entry.label);
	}
	return result;
}

void TestConfigChangeSummary() {
	Begin("config change summary");
	const auto summarize = [](const char *before, const char *after) {
		return Purple::SummarizeConfigChange(before, after);
	};
	const auto base = QByteArray(R"(version = 1

[premium]
enabled_p = true

[notifications]
preview_always = [ 1, 2 ]

[lists.work]
members = [ 10, 11 ]

[lists.noise]
kinds = [ "channels" ]

[presets.work]
list_order = [ { list = "work", notify_p = true } ]

[schedule]
enabled_p = true

[[schedule.rulesets]]
name = "phone"
device = "mobile"

[[schedule.rulesets.rules]]
days = [ "mon" ]
from = "09:00"
to = "17:00"
preset = "work"

[[schedule.rulesets]]
name = "desk"
device = "desktop"

[devices]
"macos-1" = "the laptop"
)");

	const auto unchanged = Purple::SummarizeConfigChange(base, base);
	CHECK(unchanged.parsed);
	CHECK(unchanged.entries.empty());
	auto cosmetic = base;
	cosmetic.replace(
		"version = 1\n",
		"# a comment\nversion   =   1 # trailing\n");
	cosmetic.replace("[ 10, 11 ]", "[\n  10,\n  11,\n]");
	cosmetic.replace("enabled_p = true\n\n[notifications]",
		"enabled_p = true # still on\n\n\n[notifications]");
	cosmetic.replace("name = \"phone\"\ndevice = \"mobile\"",
		"device = 'mobile'\nname = \"phone\"");
	cosmetic.replace("\n", "\r\n");
	const auto quiet = Purple::SummarizeConfigChange(base, cosmetic);
	CHECK(quiet.parsed);
	CHECK(quiet.entries.empty());
	auto inlined = base;
	inlined.replace("[premium]\nenabled_p = true\n",
		"premium = { enabled_p = true }\n");
	CHECK(Purple::SummarizeConfigChange(base, inlined).entries.empty());

	auto edited = base;
	edited.replace("[ 10, 11 ]", "[ 10, 12 ]");
	edited.replace("[lists.noise]\nkinds = [ \"channels\" ]\n", "");
	edited.replace("[schedule]", "[presets.gym]\nlist_order = []\n\n[schedule]");
	edited.replace("from = \"09:00\"", "from = \"08:00\"");
	const auto example = Purple::SummarizeConfigChange(base, edited);
	CHECK(example.parsed);
	CHECK(Changes(example) == QStringList({
		u"Changed lists.work / List \"work\""_q,
		u"Changed schedule.rulesets / Schedule \"phone\""_q,
		u"Added presets.gym / Preset \"gym\""_q,
		u"Removed lists.noise / List \"noise\""_q,
	}));

	auto tables = base;
	tables.replace("enabled_p = true\n\n[notifications]",
		"enabled_p = false\n\n[notifications]");
	tables.replace("[ 1, 2 ]", "[ 1, 2, 3 ]");
	tables.replace("\"the laptop\"", "\"my laptop\"");
	tables.replace("[schedule]\nenabled_p = true",
		"[schedule]\nenabled_p = false");
	tables.replace("version = 1", "version = 2");
	tables += "\n[peek]\nhotkey = \"Ctrl+Shift+K\"\n"
		"\n[custom_thing]\nvalue = 1\n"
		"\n[\"odd table\"]\nvalue = 1\n"
		"\n[list_sets.focus]\nlist_order = [ \"work\" ]\n"
		"\n[folder_sets.all]\nfolders = [ \"Work\" ]\n";
	const auto labels = Purple::SummarizeConfigChange(base, tables);
	CHECK(Changes(labels) == QStringList({
		u"Changed devices / Device names"_q,
		u"Changed premium / Local Premium"_q,
		u"Changed notifications / Notification previews"_q,
		u"Changed schedule / Schedule settings"_q,
		u"Changed  / Top-level settings"_q,
		u"Added \"odd table\" / \"odd table\""_q,
		u"Added custom_thing / custom_thing"_q,
		u"Added folder_sets.all / Folder set \"all\""_q,
		u"Added list_sets.focus / List set \"focus\""_q,
		u"Added peek / Peek"_q,
	}));
	const auto reverse = Purple::SummarizeConfigChange(tables, base);
	CHECK(Changes(reverse) == QStringList({
		u"Changed devices / Device names"_q,
		u"Changed premium / Local Premium"_q,
		u"Changed notifications / Notification previews"_q,
		u"Changed schedule / Schedule settings"_q,
		u"Changed  / Top-level settings"_q,
		u"Removed \"odd table\" / \"odd table\""_q,
		u"Removed custom_thing / custom_thing"_q,
		u"Removed folder_sets.all / Folder set \"all\""_q,
		u"Removed list_sets.focus / List set \"focus\""_q,
		u"Removed peek / Peek"_q,
	}));
	CHECK(labels.entries[4].table.isEmpty());

	CHECK(Changes(summarize("[peek]\nhotkey = \"x\"\n",
		"version = 1\n[peek]\nhotkey = \"x\"\n")) == QStringList({
		u"Added  / Top-level settings"_q,
	}));
	CHECK(Changes(summarize("version = 1\n", "")) == QStringList({
		u"Removed  / Top-level settings"_q,
	}));
	CHECK(Changes(summarize("a = 1\n", "a = 1.0\n")) == QStringList({
		u"Changed  / Top-level settings"_q,
	}));
	CHECK(summarize("a = 0x10\nb = 'x'\n", "b = \"x\"\na = 16\n")
		.entries.empty());
	CHECK(summarize("a = nan\n", "a = nan\n").entries.empty());

	auto reordered = base;
	reordered.replace("[[schedule.rulesets]]\nname = \"desk\"\n"
		"device = \"desktop\"\n", "");
	reordered.replace("[[schedule.rulesets]]\nname = \"phone\"",
		"[[schedule.rulesets]]\nname = \"desk\"\ndevice = \"desktop\"\n\n"
		"[[schedule.rulesets]]\nname = \"phone\"");
	CHECK(Changes(Purple::SummarizeConfigChange(base, reordered))
		== QStringList({ u"Changed schedule / Schedule settings"_q }));
	auto presetOrder = QByteArray(
		"[presets.a]\nhotkey = \"1\"\n[presets.b]\nhotkey = \"2\"\n");
	CHECK(Changes(Purple::SummarizeConfigChange(
		presetOrder,
		"[presets.b]\nhotkey = \"2\"\n[presets.a]\nhotkey = \"1\"\n"))
		== QStringList({ u"Changed presets / Presets"_q }));
	CHECK(Changes(Purple::SummarizeConfigChange(
		presetOrder,
		"[presets.b]\nhotkey = \"2\"\n[presets.c]\n[presets.a]\n"
		"hotkey = \"1\"\n")) == QStringList({
		u"Changed presets / Presets"_q,
		u"Added presets.c / Preset \"c\""_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[lists.a]\n[lists.b]\n",
		"[lists.a]\n[lists.c]\n[lists.b]\n")) == QStringList({
		u"Added lists.c / List \"c\""_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[lists.\"my list\"]\nmembers = [ 1 ]\n",
		"[lists.\"my list\"]\nmembers = [ 2 ]\n")) == QStringList({
		u"Changed lists.\"my list\" / List \"my list\""_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[[presets.work.views]]\nname = \"a\"\n",
		"[[presets.work.views]]\nname = \"b\"\n")) == QStringList({
		u"Changed presets.work / Preset \"work\""_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[[schedule.rulesets]]\nname = \"a\"\n",
		"[[schedule.rulesets]]\nname = \"a\"\n"
		"[[schedule.rulesets]]\nname = \"b\"\n")) == QStringList({
		u"Added schedule.rulesets / Schedule \"b\""_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[[schedule.rulesets]]\nname = \"a\"\n",
		"[[schedule.rulesets]]\nname = \"a\"\n"
		"[[schedule.rulesets]]\nname = \"a\"\n")) == QStringList({
		u"Changed schedule / Schedule settings"_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[schedule]\nenabled_p = true\n[[schedule.rules]]\nfrom = \"1\"\n",
		"[schedule]\nenabled_p = true\n[[schedule.rules]]\nfrom = \"2\"\n"))
		== QStringList({ u"Changed schedule / Schedule settings"_q }));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[schedule]\nenabled_p = true\n[[schedule.rulesets]]\nname = \"a\"\n",
		"[[schedule.rulesets]]\nname = \"a\"\n")) == QStringList({
		u"Changed schedule / Schedule settings"_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"",
		"[[schedule.rulesets]]\nname = \"a\"\n")) == QStringList({
		u"Added schedule.rulesets / Schedule \"a\""_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[[things]]\nname = \"a\"\nx = 1\n",
		"[[things]]\nname = \"a\"\nx = 2\n")) == QStringList({
		u"Changed things / things \"a\""_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[[things]]\nx = 1\n",
		"[[things]]\nx = 2\n")) == QStringList({
		u"Changed things / things"_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"premium = true\n",
		"[premium]\nenabled_p = true\n")) == QStringList({
		u"Changed premium / Local Premium"_q,
	}));
	CHECK(Changes(Purple::SummarizeConfigChange(
		"[lists]\nstray = 1\n[lists.a]\n",
		"[lists]\nstray = 2\n[lists.a]\n")) == QStringList({
		u"Changed lists / Lists"_q,
	}));

	const auto broken = Purple::SummarizeConfigChange(base, "[lists\n");
	CHECK(!broken.parsed);
	CHECK(broken.entries.empty());
	CHECK(!Purple::SummarizeConfigChange("x = \n", base).parsed);
	CHECK(!Purple::SummarizeConfigChange(base, "a = \"\xff\"\n").parsed);
	CHECK(Purple::SummarizeConfigChange("", "").parsed);
}

void TestScopedConfigChangesAndFileFingerprints() {
	Begin("scoped reviews and file fingerprints");
	using Scope = Purple::SettingScope;
	using Kind = Purple::ConfigChangeKind;
	const auto before = QByteArray(
		"[last_seen]\nreasons_p=true\ntrade_remember='1h'\n"
		"[lists.\"a.b\"]\nmembers=[1]\nkinds=['private']\n");
	const auto after = QByteArray(
		"[last_seen]\nreasons_p=false\ntrade_cooldown='2h'\n"
		"[lists.\"a.b\"]\nmembers=[2]\nkinds=['groups']\n");
	const auto summary = Purple::SummarizeConfigChange(before, after);
	CHECK(summary.parsed);
	CHECK_EQ(summary.entries.size(), size_t(2));
	for (const auto &entry : summary.entries) {
		CHECK(entry.kind == Kind::Changed);
		CHECK(entry.mixedScopes);
		CHECK(entry.scope == Scope::Unknown);
		for (const auto &key : entry.keys) {
			CHECK(key.scope == Purple::SettingsScope(key.table, key.key));
		}
	}
	const auto &lastSeen = summary.entries.front();
	CHECK_EQ(lastSeen.table, u"last_seen"_q);
	CHECK_EQ(lastSeen.keys.size(), size_t(3));
	CHECK_EQ(lastSeen.keys[0].key, u"reasons_p"_q);
	CHECK(lastSeen.keys[0].kind == Kind::Changed);
	CHECK(lastSeen.keys[0].scope == Scope::PerAccount);
	CHECK_EQ(lastSeen.keys[1].key, u"trade_cooldown"_q);
	CHECK(lastSeen.keys[1].kind == Kind::Added);
	CHECK(lastSeen.keys[1].scope == Scope::AppWide);
	CHECK_EQ(lastSeen.keys[2].key, u"trade_remember"_q);
	CHECK(lastSeen.keys[2].kind == Kind::Removed);
	CHECK(lastSeen.keys[2].scope == Scope::AppWide);
	const auto &list = summary.entries.back();
	CHECK_EQ(list.table, u"lists.\"a.b\""_q);
	CHECK_EQ(list.keys.size(), size_t(2));
	CHECK(list.keys[0].scope == Scope::AppWide);
	CHECK(list.keys[1].scope == Scope::PerAccount);
	const auto removed = Purple::SummarizeConfigChange(before, "");
	CHECK_EQ(removed.entries.size(), size_t(2));
	for (const auto &entry : removed.entries) {
		CHECK(entry.kind == Kind::Removed);
		CHECK(entry.mixedScopes);
		for (const auto &key : entry.keys) {
			CHECK(key.kind == Kind::Removed);
		}
	}
	const auto added = Purple::SummarizeConfigChange("", before);
	for (const auto &entry : added.entries) {
		CHECK(entry.kind == Kind::Added);
		for (const auto &key : entry.keys) {
			CHECK(key.kind == Kind::Added);
		}
	}
	const auto onlyMembers = Purple::SummarizeConfigChange(
		"[lists.work]\nmembers=[1]\nkinds=['private']\n",
		"[lists.work]\nmembers=[2]\nkinds=['private']\n");
	CHECK_EQ(onlyMembers.entries.size(), size_t(1));
	CHECK(!onlyMembers.entries.front().mixedScopes);
	CHECK(onlyMembers.entries.front().scope == Scope::PerAccount);
	CHECK_EQ(onlyMembers.entries.front().keys.size(), size_t(1));
	const auto structured = Purple::SummarizeConfigChange(
		"[last_seen]\ntrade_remember={deep=1}\n",
		"[last_seen]\ntrade_remember={deep=2}\n");
	CHECK_EQ(structured.entries.size(), size_t(1));
	CHECK(structured.entries.front().scope == Scope::AppWide);
	CHECK_EQ(structured.entries.front().keys.size(), size_t(1));
	CHECK_EQ(structured.entries.front().keys.front().key, u"trade_remember"_q);
	const auto roots = Purple::SummarizeConfigChange(
		"version=1\ncustom=1\n", "version=2\ncustom=2\n");
	CHECK(roots.entries.front().mixedScopes);
	CHECK(roots.entries.front().keys[0].scope == Scope::Unknown);
	CHECK(roots.entries.front().keys[1].scope == Scope::FileLocal);
	CHECK(!Purple::SummarizeConfigChange("[bad", "").parsed);
	CHECK(Purple::SummarizeConfigChange(before, before).entries.empty());
	const auto ordered = Purple::SummarizeConfigChange(
		"[lists.z]\nmembers=[1]\n[lists.a]\nmembers=[2]\n",
		"[lists.a]\nmembers=[2]\n[lists.z]\nmembers=[1]\n");
	CHECK_EQ(ordered.entries.size(), size_t(1));
	CHECK(ordered.entries.front().scope == Scope::AppWide);
	CHECK_EQ(ordered.entries.front().table, u"lists"_q);

	auto settings = Purple::Settings();
	settings.sync.sendAfterSave = true;
	const auto bytes = QByteArray("version=1\n");
	const auto other = QByteArray("version=2\n");
	const auto fingerprint = Purple::SettingsFingerprint(bytes);
	const auto different = Purple::SettingsFingerprint(other);
	for (const auto &sent : { QString(), fingerprint, different }) {
		for (const auto &imported : { QString(), fingerprint, different }) {
			for (const auto importedWrite : { false, true }) {
				const auto expected = !importedWrite
					&& sent != fingerprint && imported != fingerprint;
				CHECK(Purple::ShouldAutoSend(settings, sent, imported,
					bytes, importedWrite) == expected);
				auto state = Purple::State();
				state.lastSentFingerprint = sent;
				state.lastImportedFingerprint = imported;
				CHECK(Purple::ShouldAutoSend(settings, state, bytes, importedWrite)
					== expected);
			}
		}
	}
	CHECK(Purple::ShouldAutoSend(settings, QString(), QString(), bytes, false));
	CHECK(!Purple::ShouldAutoSend(settings, fingerprint, QString(), bytes, false));
	CHECK(Purple::ShouldAutoSend(settings, fingerprint, QString(), other, false));
	settings.sync.sendAfterSave = false;
	CHECK(!Purple::ShouldAutoSend(settings, QString(), QString(), bytes, false));
}

void TestScopeDefinitionAndEmptyKeyRegressions() {
	Begin("scope definition and empty key regressions");
	using Scope = Purple::SettingScope;
	using Kind = Purple::ConfigChangeKind;
	using Address = Purple::ConfigChangeAddressKind;
	for (const auto &version : { QByteArray(), QByteArray("version=1\n") }) {
		for (const auto &table : { QByteArray("lists.work"),
				QByteArray("lists.\"a.b\""), QByteArray("lists.\"\"") }) {
			const auto withList = version + '[' + table + "]\nmembers=[1]\n";
			for (const auto added : { false, true }) {
				const auto summary = Purple::SummarizeConfigChange(
					added ? version : withList, added ? withList : version);
				CHECK_EQ(summary.entries.size(), size_t(1));
				if (summary.entries.empty()) {
					continue;
				}
				const auto &entry = summary.entries.front();
				const auto kind = added ? Kind::Added : Kind::Removed;
				CHECK(entry.kind == kind);
				CHECK_EQ(entry.table, QString::fromUtf8(table));
				CHECK(entry.mixedScopes);
				CHECK(entry.scope == Scope::Unknown);
				CHECK_EQ(entry.keys.size(), size_t(2));
				auto members = 0;
				auto definitions = 0;
				for (const auto &key : entry.keys) {
					CHECK_EQ(key.table, QString::fromUtf8(table));
					CHECK(key.kind == kind);
					if (key.addressKind == Address::ListDefinition) {
						++definitions;
						CHECK(key.scope == Scope::AppWide);
						CHECK(key.key.isEmpty());
					} else {
						++members;
						CHECK(key.addressKind == Address::Key);
						CHECK_EQ(key.key, u"members"_q);
						CHECK(key.scope == Scope::PerAccount);
					}
				}
				CHECK_EQ(members, 1);
				CHECK_EQ(definitions, 1);
			}
		}
	}
	const auto layered = QByteArray("version=2\n");
	const auto fork = layered + "[lists.work]\nmembers=[1]\n";
	for (const auto added : { false, true }) {
		const auto summary = Purple::SummarizeConfigChange(
			added ? layered : fork, added ? fork : layered);
		CHECK_EQ(summary.entries.size(), size_t(1));
		const auto &entry = summary.entries.front();
		CHECK_EQ(entry.table, u"lists.work"_q);
		CHECK(entry.scope == Scope::PerAccount);
		CHECK(!entry.mixedScopes);
		CHECK_EQ(entry.keys.size(), size_t(1));
		CHECK(entry.keys.front().addressKind == Address::Key);
		CHECK_EQ(entry.keys.front().key, u"members"_q);
	}
	for (const auto &prefix : { QByteArray(), QByteArray("version=1\n"), layered }) {
		const auto summary = Purple::SummarizeConfigChange(
			prefix + "[lists.work]\nmembers=[1]\n",
			prefix + "[lists.work]\nmembers=[2]\n");
		CHECK_EQ(summary.entries.size(), size_t(1));
		const auto &entry = summary.entries.front();
		CHECK(entry.kind == Kind::Changed);
		CHECK(entry.scope == Scope::PerAccount);
		CHECK_EQ(entry.keys.size(), size_t(1));
		CHECK(entry.keys.front().addressKind == Address::Key);
	}
	const auto definedLayered = fork + "title='Work'\n";
	const auto titled = Purple::SummarizeConfigChange(layered, definedLayered);
	CHECK(titled.entries.front().mixedScopes);
	CHECK(std::any_of(titled.entries.front().keys.begin(),
		titled.entries.front().keys.end(), [](const auto &key) {
			return key.addressKind == Address::ListDefinition
				&& key.kind == Kind::Added && key.scope == Scope::AppWide;
		}));
	for (const auto toLayered : { false, true }) {
		const auto whole = QByteArray("version=1\n[lists.work]\nmembers=[1]\n");
		const auto summary = Purple::SummarizeConfigChange(
			toLayered ? whole : fork, toLayered ? fork : whole);
		CHECK_EQ(summary.entries.size(), size_t(1));
		CHECK(summary.entries.front().table.isEmpty());
		CHECK(summary.entries.front().mixedScopes);
		const auto &facts = summary.entries.front().keys;
		CHECK_EQ(facts.size(), size_t(2));
		CHECK(facts.back().addressKind == Address::ListDefinition);
		CHECK_EQ(facts.back().table, u"lists.work"_q);
		CHECK(facts.back().scope == Scope::AppWide);
		CHECK(facts.back().kind == (toLayered ? Kind::Removed : Kind::Added));
	}
	struct EmptyPathCase {
		QByteArray header;
		QByteArray oldValue;
		QByteArray newValue;
		QString expectedTable;
		QString expectedKey;
		Scope expectedScope;
	};
	for (const auto &test : std::vector<EmptyPathCase>{
		{ "[lists.work]\n", "\"\"={members=[1]}\n", "\"\"={members=[2]}\n",
			u"lists.work.\"\""_q, u"members"_q, Scope::AppWide },
		{ "[last_seen]\n", "\"\"={trade_remember='1h'}\n",
			"\"\"={trade_remember='2h'}\n", u"last_seen.\"\""_q,
			u"trade_remember"_q, Scope::Unknown },
		{ "[lists.work]\n", "\"\"={\"\"={members=[1]}}\n",
			"\"\"={\"\"={members=[2]}}\n", u"lists.work.\"\".\"\""_q,
			u"members"_q, Scope::AppWide },
		{ "[last_seen]\n", "\"\"={\"\"={trade_remember='1h'}}\n",
			"\"\"={\"\"={trade_remember='2h'}}\n", u"last_seen.\"\".\"\""_q,
			u"trade_remember"_q, Scope::Unknown },
		{ "[lists.work]\n", "\"\"=1\n", "\"\"=2\n",
			u"lists.work"_q, QString(), Scope::AppWide },
		{ "[last_seen]\n", "\"\"=1\n", "\"\"=2\n",
			u"last_seen"_q, QString(), Scope::PerAccount },
	}) {
		for (const auto kind : { Kind::Added, Kind::Removed, Kind::Changed }) {
			const auto before = test.header
				+ (kind == Kind::Added ? QByteArray() : test.oldValue);
			const auto after = test.header
				+ (kind == Kind::Removed ? QByteArray() : test.newValue);
			const auto summary = Purple::SummarizeConfigChange(before, after);
			CHECK(summary.parsed);
			CHECK_EQ(summary.entries.size(), size_t(1));
			CHECK_EQ(summary.entries.front().keys.size(), size_t(1));
			const auto &key = summary.entries.front().keys.front();
			CHECK(key.addressKind == Address::Key);
			CHECK_EQ(key.table, test.expectedTable);
			CHECK_EQ(key.key, test.expectedKey);
			CHECK(key.scope == test.expectedScope);
			CHECK(key.kind == kind);
		}
	}
	const auto order = Purple::SummarizeConfigChange(
		"[lists.z]\nmembers=[]\n[lists.a]\nmembers=[]\n",
		"[lists.a]\nmembers=[]\n[lists.z]\nmembers=[]\n");
	CHECK(order.entries.front().keys.front().addressKind == Address::Unit);
	CHECK(order.entries.front().keys.front().scope == Scope::AppWide);
}

void TestScopeVersionFallbackFacts() {
	Begin("scope version fallback facts");
	using Kind = Purple::ConfigChangeKind;
	using Scope = Purple::SettingScope;
	using Address = Purple::ConfigChangeAddressKind;
	const auto body = QByteArray("[lists.work]\nmembers=[1]\n");
	const auto definitions = [](const Purple::ConfigChangeSummary &summary) {
		auto result = std::vector<Purple::ConfigKeyChange>();
		for (const auto &entry : summary.entries) {
			for (const auto &key : entry.keys) {
				if (key.addressKind == Address::ListDefinition) {
					result.push_back(key);
				}
			}
		}
		return result;
	};
	for (const auto &literal : {
			QByteArray("0"), QByteArray("-1"), QByteArray("-2147483648"),
			QByteArray("2147483648"), QByteArray("-2147483649"),
			QByteArray("9223372036854775807"),
			QByteArray("-9223372036854775808"), QByteArray("'wrong'"),
			QByteArray("'2'"), QByteArray("false"), QByteArray("1.5"),
			QByteArray("[]"), QByteArray("{ schema = 2 }") }) {
		const auto prefix = "version=" + literal + '\n';
		std::printf("SCOPE_VERSION_CASE literal=%s phase=parser\n", literal.constData());
		const auto parsed = Parse(QString::fromUtf8(prefix + body));
		CHECK(parsed.ok());
		CHECK_EQ(parsed.settings.version, 1);
		for (const auto added : { false, true }) {
			std::printf("SCOPE_VERSION_CASE literal=%s phase=list direction=%s\n",
				literal.constData(), added ? "add" : "remove");
			const auto summary = Purple::SummarizeConfigChange(
				added ? prefix : prefix + body, added ? prefix + body : prefix);
			CHECK(summary.parsed);
			const auto facts = definitions(summary);
			CHECK_EQ(facts.size(), size_t(1));
			if (!facts.empty()) {
				CHECK_EQ(facts.front().table, u"lists.work"_q);
				CHECK(facts.front().scope == Scope::AppWide);
				CHECK(facts.front().kind == (added ? Kind::Added : Kind::Removed));
			}
			const auto entry = std::find_if(summary.entries.begin(),
				summary.entries.end(), [](const auto &value) {
					return value.table == u"lists.work"_q;
				});
			CHECK(entry != summary.entries.end());
			if (entry != summary.entries.end()) {
				CHECK(entry->mixedScopes);
				CHECK(entry->scope == Scope::Unknown);
			}
		}
		for (const auto reverse : { false, true }) {
			std::printf("SCOPE_VERSION_CASE literal=%s phase=explicit1 direction=%s\n",
				literal.constData(), reverse ? "from-1" : "to-1");
			const auto explicitOne = QByteArray("version=1\n") + body;
			const auto same = Purple::SummarizeConfigChange(
				reverse ? explicitOne : prefix + body,
				reverse ? prefix + body : explicitOne);
			CHECK(same.parsed);
			CHECK(definitions(same).empty());
			std::printf("SCOPE_VERSION_CASE literal=%s phase=layered direction=%s\n",
				literal.constData(), reverse ? "from-2" : "to-2");
			const auto layered = QByteArray("version=2\n") + body;
			const auto transition = Purple::SummarizeConfigChange(
				reverse ? layered : prefix + body,
				reverse ? prefix + body : layered);
			CHECK(transition.parsed);
			const auto facts = definitions(transition);
			CHECK_EQ(facts.size(), size_t(1));
			if (!facts.empty()) {
				CHECK_EQ(facts.front().table, u"lists.work"_q);
				CHECK(facts.front().scope == Scope::AppWide);
				CHECK(facts.front().kind == (reverse ? Kind::Added : Kind::Removed));
			}
		}
	}
	for (const auto version : { 3, 2147483647 }) {
		const auto prefix = "version=" + QByteArray::number(version) + '\n';
		const auto parsed = Parse(QString::fromUtf8(prefix + body));
		CHECK(parsed.ok());
		CHECK_EQ(parsed.settings.version, version);
		for (const auto added : { false, true }) {
			const auto summary = Purple::SummarizeConfigChange(
				added ? prefix : prefix + body, added ? prefix + body : prefix);
			CHECK(summary.parsed);
			CHECK(definitions(summary).empty());
			CHECK_EQ(summary.entries.size(), size_t(1));
			if (!summary.entries.empty()) {
				CHECK(summary.entries.front().scope == Scope::PerAccount);
			}
		}
	}
}

void TestStructuredVersionFactCarrier() {
	Begin("structured version fact carrier");
	using Kind = Purple::ConfigChangeKind;
	using Scope = Purple::SettingScope;
	using Address = Purple::ConfigChangeAddressKind;
	for (const auto &literal : {
			QByteArray("0"), QByteArray("'wrong'"), QByteArray("{}"),
			QByteArray("{ schema = 2 }"), QByteArray("{ nested = { schema = 2 } }"),
			QByteArray("[{ name = 'one' }]") }) {
		const auto structured = literal.startsWith('{') || literal.startsWith('[');
		for (const auto changedList : { false, true }) {
			const auto before = "version=" + literal
				+ "\nother=1\n[lists.work]\nmembers=[1]\n";
			const auto after = QByteArray("version=2\nother=2\n[lists.work]\nmembers=")
				+ (changedList ? "[2]\n" : "[1]\n");
			for (const auto reverse : { false, true }) {
				std::printf("SCOPE_CARRIER_CASE literal=%s direction=%s changed-list=%d\n",
					literal.constData(), reverse ? "from-2" : "to-2", int(changedList));
				const auto summary = Purple::SummarizeConfigChange(
					reverse ? after : before, reverse ? before : after);
				CHECK(summary.parsed);
				auto definitionCount = 0;
				for (const auto &entry : summary.entries) {
					for (const auto &key : entry.keys) {
						if (key.addressKind != Address::ListDefinition) {
							continue;
						}
						++definitionCount;
						CHECK_EQ(key.table, u"lists.work"_q);
						CHECK(key.scope == Scope::AppWide);
						CHECK(key.kind == (reverse ? Kind::Added : Kind::Removed));
						CHECK_EQ(entry.table, changedList ? u"lists.work"_q
							: structured ? u"version"_q : QString());
					}
				}
				CHECK_EQ(definitionCount, 1);
			}
		}
		const auto explicitOne = QByteArray("version=1\nother=2\n[lists.work]\nmembers=[1]\n");
		const auto invalid = "version=" + literal
			+ "\nother=1\n[lists.work]\nmembers=[1]\n";
		for (const auto reverse : { false, true }) {
			std::printf("SCOPE_CARRIER_CASE literal=%s direction=%s effective-version=1\n",
				literal.constData(), reverse ? "from-1" : "to-1");
			const auto summary = Purple::SummarizeConfigChange(
				reverse ? explicitOne : invalid, reverse ? invalid : explicitOne);
			CHECK(summary.parsed);
			for (const auto &entry : summary.entries) {
				for (const auto &key : entry.keys) {
					CHECK(key.addressKind != Address::ListDefinition);
				}
			}
		}
	}
}

void TestSyncJson() {
	Begin("sync json");
	const auto canonical = [](const QByteArray &input, const QByteArray &expected) {
		const auto result = Purple::CanonicalizeSyncJson(input);
		CHECK(bool(result));
		CHECK(result.canonical == expected);
	};
	const auto rejects = [](const QByteArray &input, Purple::SyncJsonErrorKind kind) {
		const auto result = Purple::CanonicalizeSyncJson(input);
		CHECK(!result);
		CHECK(result.error == kind);
		CHECK(result.canonical.isEmpty());
	};
	canonical(
		" { \"z\" : [ true, null, {\"b\":2,\"a\":1} ], \"a\":false } ",
		"{\"a\":false,\"z\":[true,null,{\"a\":1,\"b\":2}]}");
	canonical(
		"{\"a\":false,\"z\":[true,null,{\"a\":1,\"b\":2}]}",
		"{\"a\":false,\"z\":[true,null,{\"a\":1,\"b\":2}]}");
	canonical(
		"{\"\\ue000\":1,\"\\ud83d\\ude00\":2}",
		QByteArray("{\"") + "\xf0\x9f\x98\x80" + "\":2,\"\xee\x80\x80\":1}");
	canonical(
		"[\"\\/\\u0000\\b\\f\\n\\r\\t\\\\\\\"\",\"\\u00e9\"]",
		QByteArray("[\"/\\u0000\\b\\f\\n\\r\\t\\\\\\\"\",\"") + "\xc3\xa9" + "\"]");
	canonical(
		"[0,-0,1.0,1e0,10e-1,900719925474099100e-2]",
		"[0,0,1,1,1,9007199254740991]");
	const auto normalized = Purple::CanonicalizeSyncJson(
		"{\"\\ud83d\\ude00\":1.0,\"a\":-0}");
	CHECK(bool(normalized));
	const auto normalizedAgain = Purple::CanonicalizeSyncJson(normalized.canonical);
	CHECK(bool(normalizedAgain));
	CHECK(normalizedAgain.canonical == normalized.canonical);
	canonical("-0e999999999999999999999999", "0");
	canonical("-9007199254740991", "-9007199254740991");
	canonical(
		"[1.000,100e-2,90071992547409910e-1]",
		"[1,1,9007199254740991]");
	rejects("{\"a\":1,\"\\u0061\":2}", Purple::SyncJsonErrorKind::DuplicateKey);
	rejects("\"\\ud800\"", Purple::SyncJsonErrorKind::InvalidUnicode);
	rejects("\"\\udc00\"", Purple::SyncJsonErrorKind::InvalidUnicode);
	rejects("\"\\ud800\\u0041\"", Purple::SyncJsonErrorKind::InvalidUnicode);
	rejects(
		QByteArray("\"") + "\xc0\xaf" + "\"",
		Purple::SyncJsonErrorKind::InvalidUtf8);
	rejects(
		QByteArray("\"") + "\xed\xa0\x80" + "\"",
		Purple::SyncJsonErrorKind::InvalidUtf8);
	rejects(
		QByteArray("\"") + "\xf4\x90\x80\x80" + "\"",
		Purple::SyncJsonErrorKind::InvalidUtf8);
	rejects("1.0000000000000001", Purple::SyncJsonErrorKind::NonInteger);
	rejects("9007199254740992", Purple::SyncJsonErrorKind::NumberRange);
	rejects("-9007199254740992", Purple::SyncJsonErrorKind::NumberRange);
	rejects("90071992547409920e-1", Purple::SyncJsonErrorKind::NumberRange);
	rejects("1e999999999999999999999999", Purple::SyncJsonErrorKind::NumberRange);
	rejects("1e-999999999999999999999999", Purple::SyncJsonErrorKind::NonInteger);
	for (const auto input : {
		"", "00", "+1", "1.", "1e", "01", "[1,]", "{\"x\":}",
		"true false", "\"a\nb\""
	}) {
		rejects(input, Purple::SyncJsonErrorKind::Syntax);
	}
	const auto duplicate = Purple::CanonicalizeSyncJson("{\"a\":1,\"\\u0061\":2}");
	CHECK_EQ(duplicate.offset, 7);
	rejects(QByteArray(130, '[') + "0" + QByteArray(130, ']'),
		Purple::SyncJsonErrorKind::DepthLimit);
	rejects(QByteArray(4 * 1024 * 1024 + 1, ' '),
		Purple::SyncJsonErrorKind::SizeLimit);
}

void TestSyncIdFormatting() {
	Begin("sync id formatting");
	const auto zero = QByteArray(16, '\0');
	const auto ones = QByteArray(16, char(0xff));
	const auto known = QByteArray::fromHex(
		"000102030405060708090a0b0c0d0e0f");
	const auto zeroInstall = Purple::FormatSyncInstallId(zero);
	const auto zeroSpace = Purple::FormatSyncSpaceId(zero);
	CHECK(zeroInstall == u"in-"_q + QString(26, u'a'));
	CHECK(zeroSpace == u"sp-"_q + QString(26, u'a'));
	CHECK(Purple::FormatSyncInstallId(ones)
		== u"in-77777777777777777777777774"_q);
	CHECK(Purple::FormatSyncSpaceId(ones)
		== u"sp-77777777777777777777777774"_q);
	CHECK(Purple::FormatSyncInstallId(known)
		== u"in-aaaqeayeaudaocajbifqydiob4"_q);
	CHECK(Purple::FormatSyncSpaceId(known)
		== u"sp-aaaqeayeaudaocajbifqydiob4"_q);
	CHECK(Purple::IsSyncInstallId(*zeroInstall));
	CHECK(Purple::IsSyncSpaceId(*zeroSpace));
	CHECK(!Purple::IsSyncSpaceId(*zeroInstall));
	CHECK(!Purple::IsSyncInstallId(*zeroSpace));
	for (auto size = 0; size != 33; ++size) {
		if (size == 16) {
			continue;
		}
		CHECK(!Purple::FormatSyncInstallId(QByteArray(size, 'a')));
		CHECK(!Purple::FormatSyncSpaceId(QByteArray(size, 'a')));
	}
	const auto endings = u"aeimquy4"_q;
	for (auto last = 0; last != 256; ++last) {
		auto entropy = zero;
		entropy[15] = char(last);
		const auto install = Purple::FormatSyncInstallId(entropy);
		const auto space = Purple::FormatSyncSpaceId(entropy);
		CHECK(install.has_value());
		CHECK(space.has_value());
		CHECK_EQ(install->size(), 29);
		CHECK_EQ(space->size(), 29);
		CHECK(install->back() == endings[last & 7]);
		CHECK(space->back() == endings[last & 7]);
		CHECK(Purple::IsSyncInstallId(*install));
		CHECK(Purple::IsSyncSpaceId(*space));
	}
}

void TestTimeOrderedSyncSpaceIds() {
	Begin("time ordered sync space ids");
	const auto tail = QByteArray::fromHex("060708090a0b0c0d0e0f");
	const auto vector = Purple::FormatTimeOrderedSyncSpaceId(
		0x000102030405ULL, tail);
	CHECK(vector == u"sp-aaaqeayeaudaocajbifqydiob4"_q);
	CHECK(Purple::IsSyncSpaceId(*vector));
	const auto earlier = Purple::FormatTimeOrderedSyncSpaceId(
		1, QByteArray(10, char(0xff)));
	const auto later = Purple::FormatTimeOrderedSyncSpaceId(
		2, QByteArray(10, char(0)));
	CHECK(earlier.has_value());
	CHECK(later.has_value());
	CHECK(Purple::CompareSyncSpaceIds(*earlier, *later) == -1);
	CHECK(Purple::CompareSyncSpaceIds(*later, *earlier) == 1);
	CHECK(Purple::CompareSyncSpaceIds(*earlier, *earlier) == 0);
	const auto lowTail = Purple::FormatTimeOrderedSyncSpaceId(
		2, QByteArray(10, char(0)));
	const auto highTail = Purple::FormatTimeOrderedSyncSpaceId(
		2, QByteArray(10, char(0xff)));
	CHECK(Purple::CompareSyncSpaceIds(*lowTail, *highTail) == -1);
	const auto lexicalLow = Purple::FormatSyncSpaceId(
		QByteArray::fromHex("c8000000000000000000000000000000"));
	const auto lexicalHigh = Purple::FormatSyncSpaceId(
		QByteArray::fromHex("d0000000000000000000000000000000"));
	CHECK(*lexicalLow > *lexicalHigh);
	CHECK(Purple::CompareSyncSpaceIds(*lexicalLow, *lexicalHigh) == -1);
	CHECK(!Purple::FormatTimeOrderedSyncSpaceId(0, tail));
	CHECK(!Purple::FormatTimeOrderedSyncSpaceId(
		uint64_t(1) << 48, tail));
	CHECK(!Purple::FormatTimeOrderedSyncSpaceId(
		(uint64_t(1) << 48) + 1, tail));
	CHECK(!Purple::FormatTimeOrderedSyncSpaceId(1, QByteArray(9, 'a')));
	CHECK(!Purple::FormatTimeOrderedSyncSpaceId(1, QByteArray(11, 'a')));
	CHECK(!Purple::CompareSyncSpaceIds(u"invalid"_q, *vector));
	CHECK(!Purple::CompareSyncSpaceIds(*vector, u"in-"_q
		+ QString(26, u'a')));
	CHECK(!Purple::CompareSyncSpaceIds(
		u"sp-"_q + QString(25, u'a') + u'b', *vector));
	CHECK(Purple::IsSyncSpaceId(u"sp-"_q + QString(26, u'a')));
}

void TestSyncDirectory() {
	Begin("sync directory");
	const auto oldest = *Purple::FormatTimeOrderedSyncSpaceId(
		1000, QByteArray(10, 'a'));
	const auto newest = *Purple::FormatTimeOrderedSyncSpaceId(
		2000, QByteArray(10, 'b'));
	const auto deviceA = *Purple::FormatSyncInstallId(QByteArray(16, 'a'));
	const auto deviceB = *Purple::FormatSyncInstallId(QByteArray(16, 'b'));
	const auto hashA = QString(64, u'a');
	const auto hashB = QString(64, u'b');
	const auto make = [&](int64_t messageId, const QString &space,
			const QString &stream, const QString &install, uint64_t seq,
			const QString &hash = QString(),
			Purple::SyncEnvelopeStatus status = Purple::SyncEnvelopeStatus::Valid) {
		return Purple::SyncDirectoryCandidate{
			messageId, uint64_t(messageId + 1000), 0, true, status,
			Purple::SyncEnvelopeHeader{
				space, stream, install, u"device"_q,
				u"desktop"_q, u"Purple"_q, seq, 0 }, hash,
			status == Purple::SyncEnvelopeStatus::Valid
				&& stream == u"config"_q };
	};
	auto records = std::vector<Purple::SyncDirectoryCandidate>{
		make(10, oldest, u"config"_q, deviceA, 1, hashA),
		make(11, oldest, u"config"_q, deviceA, 3, hashA),
		make(12, oldest, u"config"_q, deviceB, 2, hashB),
		make(13, oldest, u"library"_q, deviceA, 5, hashA),
		make(14, newest, u"config"_q, deviceB, 100, hashB),
	};
	const auto resolved = Purple::ResolveSyncDirectory(records, true);
	CHECK(resolved.groups.size() == 4);
	CHECK(resolved.selectedSpace == oldest);
	CHECK(resolved.publishableSpace == oldest);
	CHECK(!resolved.canCreateSpace);
	CHECK(!resolved.unreadableCandidate);
	const auto group = [&](const Purple::SyncDirectory &directory,
			const QString &space, const QString &stream,
			const QString &install) -> const Purple::SyncDirectoryGroup & {
		for (const auto &entry : directory.groups) {
			if (entry.space == space && entry.stream == stream
				&& entry.install == install) {
				return entry;
			}
		}
		CHECK(false);
		return directory.groups.front();
	};
	const auto &configA = group(resolved, oldest, u"config"_q, deviceA);
	CHECK(configA.records.size() == 2);
	CHECK(configA.headCandidates.size() == 1);
	CHECK(configA.headCandidates.front().messageId == 11);
	CHECK(configA.supportedHead);
	CHECK(!group(resolved, oldest, u"library"_q, deviceA)
		.supportedHead);
	records.push_back(make(15, oldest, u"config"_q, deviceA, 3, hashA));
	const auto duplicate = Purple::ResolveSyncDirectory(records, true);
	const auto &duplicated = group(duplicate, oldest, u"config"_q, deviceA);
	CHECK(duplicated.headCandidates.size() == 2);
	CHECK(!duplicated.ambiguous);
	CHECK(duplicated.supportedHead);
	records.push_back(make(16, oldest, u"config"_q, deviceA, 3, hashB));
	const auto clone = Purple::ResolveSyncDirectory(records, true);
	const auto &cloned = group(clone, oldest, u"config"_q, deviceA);
	CHECK(cloned.headCandidates.size() == 3);
	CHECK(cloned.ambiguous);
	CHECK(!cloned.supportedHead);
	CHECK(clone.selectedSpace == oldest);
	CHECK(!clone.publishableSpace);
	records.pop_back();
	records.push_back(make(17, oldest, u"future"_q, deviceB, 1, {},
		Purple::SyncEnvelopeStatus::UnsupportedStream));
	records.push_back(make(18, oldest, u"library"_q, deviceB, 1, {},
		Purple::SyncEnvelopeStatus::UnsupportedEncoding));
	const auto future = Purple::ResolveSyncDirectory(records, true);
	CHECK(future.groups.size() == 6);
	CHECK(!future.unreadableCandidate);
	CHECK(future.publishableSpace == oldest);
	CHECK(!group(future, oldest, u"future"_q, deviceB).supportedHead);
	CHECK(!group(future, oldest, u"library"_q, deviceB).supportedHead);
	auto misclassified = make(22, newest, u"future"_q, deviceA, 1,
		hashA);
	misclassified.payloadValidated = true;
	const auto unknown = Purple::ResolveSyncDirectory({ misclassified }, true);
	CHECK(!unknown.groups.front().supportedHead);
	const auto incomplete = Purple::ResolveSyncDirectory(records, false);
	CHECK(incomplete.selectedSpace == oldest);
	CHECK(!incomplete.publishableSpace);
	CHECK(!incomplete.canCreateSpace);
	CHECK(Purple::ResolveSyncDirectory({}, true).canCreateSpace);
	CHECK(!Purple::ResolveSyncDirectory({}, false).canCreateSpace);
	auto unreadable = records;
	unreadable.push_back({ 19, 1019, 0, true,
		Purple::SyncEnvelopeStatus::Invalid });
	const auto invalid = Purple::ResolveSyncDirectory(unreadable, true);
	CHECK(invalid.unreadableCandidate);
	CHECK(invalid.selectedSpace == oldest);
	CHECK(!invalid.publishableSpace);
	unreadable.back().status = Purple::SyncEnvelopeStatus::NewerMajor;
	const auto newer = Purple::ResolveSyncDirectory(unreadable, true);
	CHECK(newer.unreadableCandidate);
	CHECK(!newer.publishableSpace);
	auto collision = records;
	collision.push_back(make(11, newest, u"config"_q, deviceB, 200, hashB));
	const auto collided = Purple::ResolveSyncDirectory(collision, true);
	CHECK(collided.messageIdCollision);
	CHECK(!collided.publishableSpace);
	CHECK(collided.selectedSpace == oldest);
	auto forwarded = make(20, oldest, u"future"_q, deviceA, 99, hashA);
	forwarded.original = false;
	const auto onlyForwarded = Purple::ResolveSyncDirectory({ forwarded }, true);
	CHECK(onlyForwarded.groups.empty());
	CHECK(onlyForwarded.canCreateSpace);
	const auto futureOnly = Purple::ResolveSyncDirectory({
		make(21, newest, u"future"_q, deviceA, 1, {},
			Purple::SyncEnvelopeStatus::UnsupportedStream) }, true);
	CHECK(futureOnly.selectedSpace == newest);
	CHECK(futureOnly.publishableSpace == newest);
	CHECK(!futureOnly.canCreateSpace);
}

void TestSyncEnvelope() {
	Begin("sync envelope");
	const auto space = u"sp-"_q + QString(26, u'a');
	const auto install = u"in-"_q + QString(26, u'a');
	auto writer = QJsonObject{
		{ u"install"_q, install },
		{ u"device"_q, u"phone"_q },
		{ u"platform"_q, u"android"_q },
		{ u"app"_q, u"Purple"_q },
		{ u"writer_extra"_q, QJsonObject{ { u"kept"_q, true } } },
	};
	auto document = QJsonObject{
		{ u"purple_sync"_q, 1 },
		{ u"stream"_q, u"config"_q },
		{ u"space"_q, space },
		{ u"writer"_q, writer },
		{ u"seq"_q, QJsonValue(qint64(9007199254740991LL)) },
		{ u"at"_q, QJsonValue(qint64(9007199254740991LL)) },
		{ u"payload"_q, QJsonObject{
			{ u"nested"_q, QJsonArray{ QJsonObject{
				{ u"unknown"_q, QJsonValue(qint64(9007199254740991LL)) },
			} } },
		} },
		{ u"envelope_extra"_q, u"preserved"_q },
	};
	const auto write = [](const QJsonObject &value) {
		return Purple::SerializeSyncEnvelope(Purple::SyncEnvelope{ value });
	};
	const auto valid = write(document);
	CHECK(bool(valid));
	CHECK(valid.canonical.startsWith('{'));
	const auto parsed = Purple::ParseSyncEnvelope(valid.canonical);
	CHECK(bool(parsed));
	CHECK(parsed.header.has_value());
	CHECK(parsed.header->space == space);
	CHECK(parsed.header->writerInstall == install);
	CHECK(parsed.header->seq == 9007199254740991ULL);
	CHECK(parsed.envelope.document.value(u"envelope_extra"_q).toString()
		== u"preserved"_q);
	CHECK(parsed.envelope.document.value(u"writer"_q).toObject()
		.value(u"writer_extra"_q).toObject().value(u"kept"_q).toBool());
	CHECK(parsed.envelope.document.value(u"seq"_q).toDouble()
		== 9007199254740991.0);
	CHECK(parsed.envelope.document.value(u"payload"_q).toObject()
		.value(u"nested"_q).toArray().first().toObject()
		.value(u"unknown"_q).toDouble() == 9007199254740991.0);
	const auto rewritten = Purple::SerializeSyncEnvelope(parsed.envelope);
	CHECK(bool(rewritten));
	CHECK(rewritten.canonical == valid.canonical);
	CHECK(bool(Purple::ParseSyncEnvelope(rewritten.canonical)));
	const auto originalHash = parsed.envelope.document
		.value(u"payload_sha256"_q).toString();
	CHECK_EQ(originalHash.size(), 64);

	const auto rejected = [&](QJsonObject changed, Purple::SyncEnvelopeError error) {
		const auto result = write(changed);
		CHECK(!result);
		CHECK(result.status == Purple::SyncEnvelopeStatus::Invalid);
		CHECK(result.error == error);
	};
	const auto received = [&](QByteArray bytes,
			Purple::SyncEnvelopeStatus status,
			Purple::SyncEnvelopeError error) {
		const auto result = Purple::ParseSyncEnvelope(bytes);
		CHECK(result.status == status);
		CHECK(result.error == error);
	};

	document.insert(u"payload"_q, QJsonObject());
	const auto empty = write(document);
	CHECK(bool(empty));
	CHECK(bool(Purple::ParseSyncEnvelope(empty.canonical)));
	document.insert(u"payload"_q, QJsonObject{
		{ u"a"_q, 1 }, { u"b"_q, 2 },
	});
	const auto ordered = write(document);
	CHECK(bool(ordered));
	auto reordered = ordered.canonical;
	CHECK(reordered.contains("{\"a\":1,\"b\":2}"));
	reordered.replace("{\"a\":1,\"b\":2}", "{ \"b\": 2, \"a\": 1.0 }");
	received(reordered, Purple::SyncEnvelopeStatus::Valid,
		Purple::SyncEnvelopeError::None);
	const auto reorderParsed = Purple::ParseSyncEnvelope(reordered);
	CHECK(bool(reorderParsed));
	CHECK(write(reorderParsed.envelope.document).canonical == ordered.canonical);

	auto tampered = ordered.canonical;
	tampered.replace("{\"a\":1,\"b\":2}", "{\"a\":1,\"b\":3}");
	received(tampered, Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::HashMismatch);
	const auto padded = ordered.canonical + QByteArray(256 * 1024, ' ');
	received(padded, Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::SizeLimit);
	auto duplicate = ordered.canonical;
	duplicate.replace("\"at\":9007199254740991,",
		"\"at\":9007199254740991,\"at\":0,");
	received(duplicate, Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidJson);
	auto loneSurrogate = ordered.canonical;
	loneSurrogate.replace("\"envelope_extra\":\"preserved\"",
		"\"envelope_extra\":\"\\ud800\"");
	received(loneSurrogate, Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidJson);
	auto fractionalUnknown = ordered.canonical;
	fractionalUnknown.replace("\"envelope_extra\":\"preserved\"",
		"\"envelope_extra\":1.5");
	received(fractionalUnknown, Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidJson);

	auto changed = document;
	changed.insert(u"purple_sync"_q, 2);
	CHECK(write(changed).status == Purple::SyncEnvelopeStatus::NewerMajor);
	const auto newer = QJsonDocument(changed).toJson(QJsonDocument::Compact);
	received(newer, Purple::SyncEnvelopeStatus::NewerMajor,
		Purple::SyncEnvelopeError::None);
	changed = QJsonDocument::fromJson(ordered.canonical).object();
	changed.insert(u"encoding"_q, u"gzip+base64"_q);
	CHECK(write(changed).status == Purple::SyncEnvelopeStatus::UnsupportedEncoding);
	const auto encoded = Purple::ParseSyncEnvelope(
		QJsonDocument(changed).toJson(QJsonDocument::Compact));
	CHECK(!encoded);
	CHECK(encoded.status == Purple::SyncEnvelopeStatus::UnsupportedEncoding);
	CHECK(encoded.header.has_value());
	CHECK(encoded.header->space == space);
	CHECK(encoded.header->writerInstall == install);
	CHECK(encoded.header->writerDevice == u"phone");
	CHECK(encoded.header->writerPlatform == u"android");
	CHECK(encoded.header->writerApp == u"Purple");
	CHECK(encoded.header->seq == 9007199254740991ULL);
	CHECK(encoded.header->at == 9007199254740991ULL);
	CHECK(encoded.envelope.document.isEmpty());
	changed.insert(u"payload"_q, u"encoded bytes"_q);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::UnsupportedEncoding,
		Purple::SyncEnvelopeError::None);
	changed.insert(u"stream"_q, u"library.0"_q);
	CHECK(write(changed).status == Purple::SyncEnvelopeStatus::UnsupportedStream);
	const auto future = Purple::ParseSyncEnvelope(
		QJsonDocument(changed).toJson(QJsonDocument::Compact));
	CHECK(!future);
	CHECK(future.status == Purple::SyncEnvelopeStatus::UnsupportedStream);
	CHECK(future.header.has_value());
	CHECK(future.header->stream == u"library.0");
	CHECK(future.header->space == space);
	CHECK(future.header->writerInstall == install);
	CHECK(future.envelope.document.isEmpty());
	changed.remove(u"encoding"_q);
	changed.insert(u"payload"_q, u"future payload"_q);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::UnsupportedStream,
		Purple::SyncEnvelopeError::None);
	changed.remove(u"payload"_q);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::MissingField);
	changed.insert(u"payload"_q, u"future payload"_q);
	changed.remove(u"payload_sha256"_q);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::MissingField);
	changed.insert(u"payload_sha256"_q, u"bad"_q);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidHash);
	changed.insert(u"payload_sha256"_q, QString(64, u'0'));
	changed.insert(u"space"_q, u"bad"_q);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidId);
	changed.insert(u"space"_q, space);
	changed.insert(u"writer"_q, QJsonObject());
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::MissingField);
	changed.insert(u"writer"_q, writer);
	changed.insert(u"seq"_q, 0);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::FieldType);
	changed.insert(u"seq"_q, 1);
	changed.insert(u"stream"_q, u"/bad"_q);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidValue);
	changed.insert(u"stream"_q, QString(65, u'a'));
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidValue);
	changed = QJsonDocument::fromJson(ordered.canonical).object();
	changed.insert(u"encoding"_q, u"identity"_q);
	const auto identity = write(changed);
	CHECK(bool(identity));
	CHECK(Purple::ParseSyncEnvelope(identity.canonical).envelope.document
		.value(u"encoding"_q).toString() == u"identity"_q);
	changed.insert(u"encoding"_q, 1);
	rejected(changed, Purple::SyncEnvelopeError::FieldType);

	changed = document;
	changed.insert(u"space"_q, u"sp-"_q + QString(25, u'a') + u'b');
	rejected(changed, Purple::SyncEnvelopeError::InvalidId);
	changed.insert(u"space"_q, u"sp-"_q + QString(25, u'a') + u'e');
	CHECK(bool(write(changed)));
	changed.insert(u"space"_q, u"sp-"_q + QString(25, u'a'));
	rejected(changed, Purple::SyncEnvelopeError::InvalidId);
	changed = document;
	writer.insert(u"install"_q, u"sp-"_q + QString(26, u'a'));
	changed.insert(u"writer"_q, writer);
	rejected(changed, Purple::SyncEnvelopeError::InvalidId);
	writer.insert(u"install"_q, install);
	writer.insert(u"device"_q, QString(257, u'a'));
	changed.insert(u"writer"_q, writer);
	rejected(changed, Purple::SyncEnvelopeError::InvalidValue);
	changed = document;
	changed.remove(u"seq"_q);
	rejected(changed, Purple::SyncEnvelopeError::MissingField);
	changed = document;
	changed.insert(u"seq"_q, 0);
	rejected(changed, Purple::SyncEnvelopeError::FieldType);
	changed.insert(u"seq"_q, QJsonValue(qint64(9007199254740992LL)));
	rejected(changed, Purple::SyncEnvelopeError::InvalidJson);
	changed = document;
	changed.insert(u"at"_q, -1);
	rejected(changed, Purple::SyncEnvelopeError::FieldType);
	changed = document;
	changed.insert(u"payload"_q, QJsonArray());
	rejected(changed, Purple::SyncEnvelopeError::FieldType);
	changed = document;
	changed.insert(u"stream"_q, u"other"_q);
	CHECK(write(changed).status == Purple::SyncEnvelopeStatus::UnsupportedStream);
	changed = document;
	changed.insert(u"payload_sha256"_q, QString(64, u'0'));
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::HashMismatch);
	changed.insert(u"payload_sha256"_q, originalHash.toUpper());
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::InvalidHash);

	changed = document;
	changed.insert(u"padding"_q, QString(256 * 1024, u'a'));
	rejected(changed, Purple::SyncEnvelopeError::SizeLimit);
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::SizeLimit);
	changed.insert(u"stream"_q, u"library"_q);
	CHECK(bool(write(changed)));
	changed.insert(u"stream"_q, u"library.0"_q);
	changed.insert(u"padding"_q, QString(4 * 1024 * 1024, u'a'));
	received(QJsonDocument(changed).toJson(QJsonDocument::Compact),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::SizeLimit);
	received(QByteArray(4 * 1024 * 1024 + 1, ' '),
		Purple::SyncEnvelopeStatus::Invalid,
		Purple::SyncEnvelopeError::SizeLimit);
}

void TestConfigPayload() {
	Begin("config payload");
	const auto firstText = QByteArray(
		"version = 1\n[premium]\nenabled_p = 'yes'\n");
	const auto secondText = QByteArray("version = 1\nname = 'second'\n");
	const auto thirdText = QByteArray("version = 1\nname = 'third'\n");
	const auto root = Purple::MakeConfigVersion(firstText, {});
	CHECK(root.has_value());
	const auto second = Purple::MakeConfigVersion(secondText, { *root });
	const auto third = Purple::MakeConfigVersion(thirdText, { *root });
	CHECK(second.has_value());
	CHECK(third.has_value());
	const auto revert = Purple::MakeConfigVersion(firstText, { *second });
	const auto merge = Purple::MakeConfigVersion(firstText, { *second, *third });
	CHECK(revert.has_value());
	CHECK(merge.has_value());
	const auto parts = Purple::ParseConfigVersionKey(root->key);
	CHECK(parts.has_value());
	CHECK_EQ(parts->generation, uint64_t(1));
	CHECK(parts->fingerprint == Purple::SettingsFingerprint(firstText));
	CHECK(!Purple::ParseConfigVersionKey(u"01.bad"_q));

	const auto payload = [](const Purple::ConfigVersion &version,
			const QByteArray &text,
			int schema = 1) {
		auto parents = QJsonArray();
		auto lineage = QJsonArray();
		for (const auto &parent : version.parents) {
			parents.append(parent);
		}
		for (const auto &ancestor : version.lineage) {
			lineage.append(ancestor);
		}
		return QJsonObject{
			{ u"schema"_q, schema },
			{ u"key"_q, version.key },
			{ u"parents"_q, parents },
			{ u"lineage"_q, lineage },
			{ u"warnings"_q, 9 },
			{ u"text"_q, QString::fromUtf8(text) },
			{ u"unknown"_q, QJsonObject{
				{ u"nested"_q, QJsonArray{ true, u"kept"_q } },
			} },
		};
	};
	const auto document = [](const QJsonObject &body,
			const QString &stream = u"config"_q) {
		return QJsonObject{
			{ u"purple_sync"_q, 1 },
			{ u"stream"_q, stream },
			{ u"space"_q, u"sp-"_q + QString(26, u'a') },
			{ u"writer"_q, QJsonObject{
				{ u"install"_q, u"in-"_q + QString(26, u'a') },
				{ u"device"_q, u"phone"_q },
				{ u"platform"_q, u"android"_q },
				{ u"app"_q, u"Purple"_q },
			} },
			{ u"seq"_q, 1 },
			{ u"at"_q, 0 },
			{ u"payload"_q, body },
		};
	};
	const auto inspect = [&](const QJsonObject &body) {
		const auto write = Purple::SerializeSyncEnvelope(
			Purple::SyncEnvelope{ document(body) });
		CHECK(bool(write));
		const auto envelope = Purple::ParseSyncEnvelope(write.canonical);
		CHECK(bool(envelope));
		return Purple::InspectConfigPayload(envelope);
	};
	const auto rejects = [&](const QJsonObject &body,
			Purple::ConfigPayloadError error) {
		const auto result = inspect(body);
		CHECK(result.status == Purple::ConfigPayloadStatus::Invalid);
		CHECK(result.error == error);
	};
	const auto rootPayload = payload(*root, firstText);
	const auto inspectedRoot = inspect(rootPayload);
	CHECK(bool(inspectedRoot));
	CHECK(inspectedRoot.status == Purple::ConfigPayloadStatus::Valid);
	CHECK(inspectedRoot.version.key == root->key);
	CHECK(inspectedRoot.text == firstText);
	CHECK_EQ(inspectedRoot.writerWarnings, uint64_t(9));
	CHECK(!inspectedRoot.localWarnings.empty());
	const auto inspectedRevert = inspect(payload(*revert, firstText));
	CHECK(bool(inspectedRevert));
	CHECK(inspectedRevert.version.parents == revert->parents);
	CHECK(inspectedRevert.version.lineage == revert->lineage);
	const auto inspectedMerge = inspect(payload(*merge, firstText));
	CHECK(bool(inspectedMerge));
	CHECK_EQ(inspectedMerge.version.parents.size(), size_t(2));
	CHECK(inspectedMerge.version.lineage == merge->lineage);
	const auto initial = Purple::SerializeSyncEnvelope(
		Purple::SyncEnvelope{ document(rootPayload) });
	const auto parsedEnvelope = Purple::ParseSyncEnvelope(initial.canonical);
	CHECK(bool(parsedEnvelope));
	CHECK(parsedEnvelope.envelope.document.value(u"payload"_q).toObject()
		.value(u"unknown"_q).toObject()
		.value(u"nested"_q).toArray().last().toString() == u"kept"_q);
	const auto rewritten = Purple::SerializeSyncEnvelope(parsedEnvelope.envelope);
	CHECK(bool(rewritten));
	CHECK(rewritten.canonical == initial.canonical);

	auto changed = rootPayload;
	changed.remove(u"schema"_q);
	rejects(changed, Purple::ConfigPayloadError::MissingField);
	changed = rootPayload;
	changed.insert(u"warnings"_q, u"nine"_q);
	rejects(changed, Purple::ConfigPayloadError::FieldType);
	changed.insert(u"warnings"_q, -1);
	rejects(changed, Purple::ConfigPayloadError::InvalidValue);
	changed = rootPayload;
	changed.insert(u"key"_q, u"bad"_q);
	rejects(changed, Purple::ConfigPayloadError::InvalidKey);
	changed.insert(u"key"_q, root->key.left(root->key.size() - 1)
		+ (root->key.back() == u'a' ? u"b"_q : u"a"_q));
	rejects(changed, Purple::ConfigPayloadError::FingerprintMismatch);
	changed = rootPayload;
	changed.insert(u"parents"_q, QJsonArray{ root->key });
	changed.insert(u"lineage"_q, QJsonArray{ root->key });
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed = payload(*second, secondText);
	changed.insert(u"lineage"_q, QJsonArray());
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed.insert(u"parents"_q, QJsonArray{ root->key, root->key });
	changed.insert(u"lineage"_q, QJsonArray{ root->key });
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed.insert(u"parents"_q, QJsonArray{ root->key });
	changed.insert(u"lineage"_q, QJsonArray{ root->key, root->key });
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed.insert(u"lineage"_q, QJsonArray{ second->key });
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed = payload(*second, secondText);
	changed.insert(u"key"_q,
		u"3."_q + Purple::SettingsFingerprint(secondText));
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed.insert(u"parents"_q, QJsonArray());
	changed.insert(u"lineage"_q, QJsonArray());
	changed.insert(u"key"_q, second->key);
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed = payload(*second, secondText);
	auto oversizedLineage = QJsonArray();
	for (auto generation = 1; generation <= 65; ++generation) {
		oversizedLineage.append(QString::number(generation)
			+ u"."_q + Purple::SettingsFingerprint(firstText));
	}
	changed.insert(u"lineage"_q, oversizedLineage);
	rejects(changed, Purple::ConfigPayloadError::InvalidAncestry);
	changed = rootPayload;
	changed.insert(u"text"_q,
		QString::fromUtf8(firstText).replace(u"\n"_q, u"\r\n"_q));
	rejects(changed, Purple::ConfigPayloadError::FingerprintMismatch);
	changed = rootPayload;
	changed.insert(u"text"_q, u"version = ["_q);
	const auto syntax = inspect(changed);
	CHECK(syntax.error == Purple::ConfigPayloadError::FingerprintMismatch);
	const auto broken = Purple::MakeConfigVersion("version = [", {});
	CHECK(broken.has_value());
	const auto parsedBroken = inspect(payload(*broken, "version = ["));
	CHECK(parsedBroken.error == Purple::ConfigPayloadError::TomlSyntax);
	CHECK(!parsedBroken.tomlError.isEmpty());
	changed = rootPayload;
	changed.insert(u"schema"_q, 2);
	rejects(changed, Purple::ConfigPayloadError::SchemaMismatch);
	const auto newerText = QByteArray("version = 3\n");
	const auto newerVersion = Purple::MakeConfigVersion(newerText, {});
	CHECK(newerVersion.has_value());
	const auto newer = inspect(payload(*newerVersion, newerText, 3));
	CHECK(bool(newer));
	CHECK(newer.status == Purple::ConfigPayloadStatus::NewerSchema);
	CHECK_EQ(newer.schema, 3);
	CHECK(!newer.localWarnings.empty());
	const auto libraryWrite = Purple::SerializeSyncEnvelope(
		Purple::SyncEnvelope{ document(rootPayload, u"library"_q) });
	CHECK(bool(libraryWrite));
	const auto libraryEnvelope = Purple::ParseSyncEnvelope(libraryWrite.canonical);
	CHECK(Purple::InspectConfigPayload(libraryEnvelope).error
		== Purple::ConfigPayloadError::WrongStream);
	auto invalidUtf8 = initial.canonical;
	invalidUtf8.replace("\"config\"", QByteArray("\"") + "\xc0\xaf" + "\"");
	const auto invalidEnvelope = Purple::ParseSyncEnvelope(invalidUtf8);
	CHECK(invalidEnvelope.status == Purple::SyncEnvelopeStatus::Invalid);
	CHECK(Purple::InspectConfigPayload(invalidEnvelope).error
		== Purple::ConfigPayloadError::InvalidEnvelope);
}

void TestConfigRecordBuilder() {
	Begin("config record builder");
	const auto text = QByteArray("version = 1\nname = 'caf\xc3\xa9'\n");
	const auto space = u"sp-"_q + QString(26, u'a');
	const auto install = u"in-"_q + QString(26, u'a');
	auto input = Purple::ConfigRecordBuildInput();
	input.text = text;
	input.space = space;
	input.install = install;
	input.device = u"phone"_q;
	input.platform = u"android"_q;
	input.app = u"Purple"_q;
	input.seq = 9007199254740991ULL;
	input.at = 9007199254740991ULL;
	const auto built = Purple::BuildConfigRecord(input);
	CHECK(bool(built));
	CHECK(built.status == Purple::ConfigRecordBuildStatus::Valid);
	CHECK(built.error == Purple::ConfigRecordBuildError::None);
	CHECK(built.version.key == Purple::MakeConfigVersion(text, {})->key);
	CHECK(built.canonical.contains("caf\xc3\xa9"));
	const auto parsed = Purple::ParseSyncEnvelope(built.canonical);
	CHECK(bool(parsed));
	const auto inspected = Purple::InspectConfigPayload(parsed);
	CHECK(bool(inspected));
	CHECK(inspected.text == text);
	CHECK(inspected.version.key == built.version.key);
	CHECK_EQ(inspected.writerWarnings, uint64_t(built.localWarnings.size()));
	CHECK(parsed.envelope.document.value(u"payload_sha256"_q).toString()
		== built.payloadHash);
	CHECK(parsed.envelope.document.value(u"seq"_q).toDouble()
		== 9007199254740991.0);
	CHECK(Purple::SerializeSyncEnvelope(parsed.envelope).canonical
		== built.canonical);

	input.seq = 1;
	input.at = 0;
	input.text = "version = 1\n[premium]\nenabled_p = 'yes'\n";
	const auto warned = Purple::BuildConfigRecord(input);
	CHECK(bool(warned));
	CHECK(!warned.localWarnings.empty());
	CHECK_EQ(Purple::InspectConfigPayload(
		Purple::ParseSyncEnvelope(warned.canonical)).writerWarnings,
		uint64_t(warned.localWarnings.size()));
	input.text = "version = 1\nname = 'child'\n";
	input.parents = { built.version };
	const auto child = Purple::BuildConfigRecord(input);
	CHECK(bool(child));
	CHECK(child.version.parents == std::vector<QString>{ built.version.key });
	CHECK(child.version.lineage == std::vector<QString>{ built.version.key });
	input.parents = { built.version, child.version };
	const auto merged = Purple::BuildConfigRecord(input);
	CHECK(bool(merged));
	CHECK_EQ(Purple::ParseConfigVersionKey(merged.version.key)->generation,
		uint64_t(3));
	CHECK_EQ(merged.version.parents.size(), size_t(2));
	auto acknowledgement = input;
	acknowledgement.parents.clear();
	acknowledgement.version = child.version;
	acknowledgement.install = u"in-"_q + QString(25, u'a') + u'e';
	acknowledgement.device = u"desktop"_q;
	acknowledgement.platform = u"macos"_q;
	acknowledgement.seq = 2;
	const auto acknowledged = Purple::BuildConfigRecord(acknowledgement);
	CHECK(bool(acknowledged));
	CHECK(acknowledged.version.key == child.version.key);
	CHECK(acknowledged.version.parents == child.version.parents);
	CHECK(acknowledged.version.lineage == child.version.lineage);
	CHECK_EQ(Purple::ParseConfigVersionKey(acknowledged.version.key)->generation,
		uint64_t(2));
	const auto acknowledgedPayload = Purple::InspectConfigPayload(
		Purple::ParseSyncEnvelope(acknowledged.canonical));
	CHECK(bool(acknowledgedPayload));
	CHECK(acknowledgedPayload.version.key == child.version.key);
	CHECK(acknowledgedPayload.version.parents == child.version.parents);
	CHECK(acknowledgedPayload.version.lineage == child.version.lineage);
	const auto anotherDevice = Purple::ConfigSyncState{
		space, u"in-"_q + QString(25, u'a') + u'i',
		built.version.key, built.version.lineage, {}, {}, {},
	};
	const auto classified = Purple::ClassifyConfig(
		Purple::SettingsFingerprint(acknowledgement.text), anotherDevice,
		{ Purple::ConfigHead{ space, acknowledgement.install,
			acknowledgement.seq, acknowledged.version.key,
			acknowledged.version.lineage } });
	CHECK(classified.inputValid);
	CHECK_EQ(classified.heads.size(), size_t(1));
	CHECK(classified.heads.front().kind == Purple::ConfigHeadKind::Same);
	auto invalidAcknowledgement = acknowledgement;
	invalidAcknowledgement.text = text;
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).error
		== Purple::ConfigRecordBuildError::InvalidVersion);
	invalidAcknowledgement = acknowledgement;
	invalidAcknowledgement.version->lineage.clear();
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).error
		== Purple::ConfigRecordBuildError::InvalidVersion);
	invalidAcknowledgement = acknowledgement;
	invalidAcknowledgement.version->key = u"bad"_q;
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).error
		== Purple::ConfigRecordBuildError::InvalidVersion);
	invalidAcknowledgement = acknowledgement;
	invalidAcknowledgement.parents = { built.version };
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).error
		== Purple::ConfigRecordBuildError::InvalidParents);
	invalidAcknowledgement = acknowledgement;
	invalidAcknowledgement.text = QByteArray("version = 1\nname = '")
		+ '\xc0' + "'\n";
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).error
		== Purple::ConfigRecordBuildError::InvalidUtf8);
	invalidAcknowledgement.text = "version = [\n";
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).error
		== Purple::ConfigRecordBuildError::TomlSyntax);
	invalidAcknowledgement.text = "version = 3\n";
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).status
		== Purple::ConfigRecordBuildStatus::NewerSchema);
	invalidAcknowledgement = acknowledgement;
	invalidAcknowledgement.seq = 0;
	CHECK(Purple::BuildConfigRecord(invalidAcknowledgement).envelopeError
		== Purple::SyncEnvelopeError::FieldType);
	input.parents = { child.version };
	input.text = text;
	const auto reverted = Purple::BuildConfigRecord(input);
	CHECK(bool(reverted));
	CHECK(reverted.version.key != built.version.key);
	CHECK(Purple::ParseConfigVersionKey(reverted.version.key)->fingerprint
		== Purple::ParseConfigVersionKey(built.version.key)->fingerprint);

	input = Purple::ConfigRecordBuildInput();
	input.text = text;
	input.space = space;
	input.install = install;
	input.device = u"phone"_q;
	input.platform = u"android"_q;
	input.app = u"Purple"_q;
	input.seq = 1;
	input.text = QByteArray("version = 1\nname = '") + '\xc0' + "'\n";
	const auto malformedUtf8 = Purple::BuildConfigRecord(input);
	CHECK(malformedUtf8.error == Purple::ConfigRecordBuildError::InvalidUtf8);
	CHECK(malformedUtf8.canonical.isEmpty());
	input.text = "version = [\n";
	const auto syntax = Purple::BuildConfigRecord(input);
	CHECK(syntax.error == Purple::ConfigRecordBuildError::TomlSyntax);
	CHECK(!syntax.tomlError.isEmpty());
	input.text = "version = 3\n";
	const auto newer = Purple::BuildConfigRecord(input);
	CHECK(newer.status == Purple::ConfigRecordBuildStatus::NewerSchema);
	CHECK(newer.error == Purple::ConfigRecordBuildError::None);
	CHECK(newer.canonical.isEmpty());
	input.text = text;
	input.parents = { Purple::ConfigVersion{ u"bad"_q, {}, {} } };
	CHECK(Purple::BuildConfigRecord(input).error
		== Purple::ConfigRecordBuildError::InvalidParents);
	input.parents.clear();
	input.seq = 0;
	const auto zeroSeq = Purple::BuildConfigRecord(input);
	CHECK(zeroSeq.error == Purple::ConfigRecordBuildError::Envelope);
	CHECK(zeroSeq.envelopeError == Purple::SyncEnvelopeError::FieldType);
	input.seq = 9007199254740992ULL;
	const auto largeSeq = Purple::BuildConfigRecord(input);
	CHECK(largeSeq.error == Purple::ConfigRecordBuildError::Envelope);
	CHECK(largeSeq.envelopeError == Purple::SyncEnvelopeError::FieldType);
	input.seq = std::numeric_limits<uint64_t>::max();
	const auto extremeSeq = Purple::BuildConfigRecord(input);
	CHECK(extremeSeq.error == Purple::ConfigRecordBuildError::Envelope);
	CHECK(extremeSeq.envelopeError == Purple::SyncEnvelopeError::FieldType);
	input.seq = 1;
	input.at = 9007199254740992ULL;
	CHECK(Purple::BuildConfigRecord(input).envelopeError
		== Purple::SyncEnvelopeError::FieldType);
	input.at = std::numeric_limits<uint64_t>::max();
	const auto extremeTime = Purple::BuildConfigRecord(input);
	CHECK(extremeTime.error == Purple::ConfigRecordBuildError::Envelope);
	CHECK(extremeTime.envelopeError == Purple::SyncEnvelopeError::FieldType);
	input.at = 0;
	input.device.clear();
	CHECK(Purple::BuildConfigRecord(input).envelopeError
		== Purple::SyncEnvelopeError::InvalidValue);
	input.device = u"phone"_q;
	input.install = u"bad"_q;
	CHECK(Purple::BuildConfigRecord(input).envelopeError
		== Purple::SyncEnvelopeError::InvalidId);
	input.install = install;
	input.text = QByteArray("version = 1\nname = '")
		+ QByteArray(256 * 1024, 'x') + "'\n";
	CHECK(Purple::BuildConfigRecord(input).envelopeError
		== Purple::SyncEnvelopeError::SizeLimit);
}

void TestSyncLocalState() {
	Begin("sync local state");
	const auto install = u"in-"_q + QString(26, u'a');
	const auto otherInstall = u"in-"_q + QString(25, u'a') + u'e';
	const auto space = u"sp-"_q + QString(26, u'a');
	const auto hashA = QString(64, u'a');
	const auto hashB = QString(64, u'b');
	auto state = Purple::SyncLocalState();
	state.install = install;
	state.createdDevice = u"device-1"_q;
	state.space = space;
	const auto first = Purple::MakeConfigVersion("version = 1\n", {});
	const auto second = Purple::MakeConfigVersion("version = 1\n[premium]\n",
		{ *first });
	CHECK(first.has_value());
	CHECK(second.has_value());
	state.configData.base = second->key;
	state.configData.baseLineage = { first->key };
	state.configData.equiv = { first->key };
	state.configData.pending = second->key;
	state.configData.seenSeq[otherInstall] = 7;
	state.preserved = QJsonObject{
		{ u"future_root"_q, QJsonObject{ { u"kept"_q, true } } },
		{ u"streams"_q, QJsonObject{
			{ u"future_stream"_q, QJsonArray{ 1, 2 } },
			{ u"config"_q, QJsonObject{
				{ u"future_config"_q, u"intact"_q },
			} },
			{ u"library"_q, QJsonObject{
				{ u"future_library"_q, 9 },
			} },
		} },
	};
	const auto serialized = Purple::SerializeSyncLocalState(state);
	CHECK(bool(serialized));
	CHECK(!serialized.canonical.contains("account"));
	const auto parsed = Purple::ParseSyncLocalState(serialized.canonical);
	CHECK(bool(parsed));
	CHECK(parsed.state.install == install);
	CHECK(parsed.state.configData.base == second->key);
	CHECK(parsed.state.configData.baseLineage == state.configData.baseLineage);
	CHECK_EQ(parsed.state.configData.seenSeq.at(otherInstall), uint64_t(7));
	const auto rewritten = Purple::SerializeSyncLocalState(parsed.state);
	CHECK(bool(rewritten));
	CHECK(rewritten.canonical == serialized.canonical);
	const auto full = QJsonDocument::fromJson(rewritten.canonical).object();
	CHECK(full.value(u"future_root"_q).toObject()
		.value(u"kept"_q).toBool());
	const auto streams = full.value(u"streams"_q).toObject();
	CHECK_EQ(streams.value(u"future_stream"_q).toArray().size(), 2);
	CHECK(streams.value(u"config"_q).toObject()
		.value(u"future_config"_q).toString() == u"intact"_q);
	CHECK_EQ(streams.value(u"library"_q).toObject()
		.value(u"future_library"_q).toInt(), 9);

	const auto reserved = Purple::ReserveSyncSeq(
		parsed.state, Purple::SyncLocalStream::Config, hashA);
	CHECK(bool(reserved));
	CHECK_EQ(reserved.seq, uint64_t(1));
	CHECK_EQ(reserved.state.config.pendingSeq, uint64_t(1));
	CHECK_EQ(reserved.state.config.confirmedSeq, uint64_t(0));
	CHECK(reserved.state.config.ownHash == hashA);
	const auto pendingBytes = Purple::SerializeSyncLocalState(reserved.state);
	CHECK(bool(pendingBytes));
	CHECK(QJsonDocument::fromJson(pendingBytes.canonical).object()
		.value(u"streams"_q).toObject().value(u"config"_q).toObject()
		.value(u"future_config"_q).toString() == u"intact"_q);
	const auto restored = Purple::ParseSyncLocalState(pendingBytes.canonical);
	CHECK(bool(restored));
	CHECK_EQ(restored.state.config.pendingSeq, uint64_t(1));
	CHECK(restored.state.config.ownHash == hashA);
	const auto unresolved = Purple::OwnRecordObservation();
	const auto absent = Purple::OwnRecordObservation{
		Purple::OwnRecordObservationKind::Absent,
	};
	const auto ownOne = Purple::OwnRecordObservation{
		Purple::OwnRecordObservationKind::Present,
		1,
		hashA,
	};
	CHECK(Purple::CheckSyncClone(restored.state, u"device-1"_q,
		Purple::SyncLocalStream::Config, unresolved)
		== Purple::SyncCloneVerdict::PendingReconcile);
	CHECK(Purple::CheckSyncClone(restored.state, u"device-2"_q,
		Purple::SyncLocalStream::Config, unresolved)
		== Purple::SyncCloneVerdict::DeviceMismatch);
	CHECK(Purple::CheckSyncClone(restored.state, u"device-2"_q,
		Purple::SyncLocalStream::Config, absent)
		== Purple::SyncCloneVerdict::DeviceMismatch);
	CHECK(Purple::CheckSyncClone(restored.state, u"device-1"_q,
		Purple::SyncLocalStream::Config, absent)
		== Purple::SyncCloneVerdict::NoClone);
	CHECK(Purple::CheckSyncClone(restored.state, QString(),
		Purple::SyncLocalStream::Config, ownOne)
		== Purple::SyncCloneVerdict::NoClone);
	auto unidentified = restored.state;
	unidentified.createdDevice.clear();
	CHECK(Purple::CheckSyncClone(unidentified, u"device-2"_q,
		Purple::SyncLocalStream::Config, unresolved)
		== Purple::SyncCloneVerdict::PendingReconcile);
	CHECK(Purple::CheckSyncClone(restored.state, u"device-1"_q,
		Purple::SyncLocalStream::Config, { Purple::OwnRecordObservationKind::Present,
			2, hashB }) == Purple::SyncCloneVerdict::RemoteAhead);
	CHECK(Purple::CheckSyncClone(restored.state, u"device-1"_q,
		Purple::SyncLocalStream::Config, { Purple::OwnRecordObservationKind::Present,
			1, hashB }) == Purple::SyncCloneVerdict::HashMismatch);
	CHECK(Purple::CheckSyncClone(restored.state, u"device-1"_q,
		Purple::SyncLocalStream::Config, { Purple::OwnRecordObservationKind::Present,
			1, u"bad"_q }) == Purple::SyncCloneVerdict::InvalidObservation);
	const auto premature = Purple::ConfirmSyncReadBack(restored.state,
		u"device-1"_q, Purple::SyncLocalStream::Config, unresolved);
	CHECK(!premature.changed);
	CHECK_EQ(premature.state.config.pendingSeq, uint64_t(1));
	const auto confirmed = Purple::ConfirmSyncReadBack(restored.state,
		u"device-1"_q, Purple::SyncLocalStream::Config, ownOne);
	CHECK(confirmed.changed);
	CHECK(confirmed.verdict == Purple::SyncCloneVerdict::NoClone);
	CHECK_EQ(confirmed.state.config.seq, uint64_t(1));
	CHECK_EQ(confirmed.state.config.pendingSeq, uint64_t(0));
	CHECK_EQ(confirmed.state.config.confirmedSeq, uint64_t(1));
	CHECK(confirmed.state.config.ownHash == hashA);
	const auto conflicting = Purple::ConfirmSyncReadBack(restored.state,
		u"device-1"_q, Purple::SyncLocalStream::Config, {
			Purple::OwnRecordObservationKind::Present, 1, hashB });
	CHECK(!conflicting.changed);
	CHECK(conflicting.verdict == Purple::SyncCloneVerdict::HashMismatch);
	CHECK_EQ(conflicting.state.config.pendingSeq, uint64_t(1));
	const auto repeated = Purple::ConfirmSyncReadBack(confirmed.state,
		u"device-1"_q, Purple::SyncLocalStream::Config, ownOne);
	CHECK(!repeated.changed);
	const auto secondReserve = Purple::ReserveSyncSeq(confirmed.state,
		Purple::SyncLocalStream::Config, hashB);
	CHECK(bool(secondReserve));
	CHECK_EQ(secondReserve.seq, uint64_t(2));
	CHECK_EQ(secondReserve.state.config.confirmedSeq, uint64_t(1));
	const auto stale = Purple::ConfirmSyncReadBack(secondReserve.state,
		u"device-1"_q, Purple::SyncLocalStream::Config, ownOne);
	CHECK(!stale.changed);
	CHECK(stale.verdict == Purple::SyncCloneVerdict::NoClone);
	CHECK_EQ(stale.state.config.pendingSeq, uint64_t(2));
	CHECK(Purple::CheckSyncClone(secondReserve.state, u"device-1"_q,
		Purple::SyncLocalStream::Config, {
			Purple::OwnRecordObservationKind::Present, 1, hashB })
		== Purple::SyncCloneVerdict::NoClone);
	const auto thirdReserve = Purple::ReserveSyncSeq(secondReserve.state,
		Purple::SyncLocalStream::Config, hashA);
	CHECK(bool(thirdReserve));
	CHECK_EQ(thirdReserve.seq, uint64_t(3));
	CHECK_EQ(thirdReserve.state.config.pendingSeq, uint64_t(3));
	const auto libraryReserve = Purple::ReserveSyncSeq(confirmed.state,
		Purple::SyncLocalStream::Library, hashB);
	CHECK(bool(libraryReserve));
	CHECK_EQ(libraryReserve.state.library.pendingSeq, uint64_t(1));
	CHECK_EQ(libraryReserve.state.config.pendingSeq, uint64_t(0));
	CHECK(Purple::ReserveSyncSeq(confirmed.state,
		Purple::SyncLocalStream::Config, u"bad"_q).error
		== Purple::SyncReservationError::InvalidHash);
	auto exhausted = confirmed.state;
	exhausted.config.seq = 9007199254740991ULL;
	exhausted.config.confirmedSeq = exhausted.config.seq;
	CHECK(Purple::ReserveSyncSeq(exhausted,
		Purple::SyncLocalStream::Config, hashB).error
		== Purple::SyncReservationError::SequenceExhausted);

	const auto invalid = [&](QJsonObject document, Purple::SyncLocalError error) {
		const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
		const auto result = Purple::ParseSyncLocalState(bytes);
		CHECK(result.status == Purple::SyncLocalStatus::Invalid);
		CHECK(result.error == error);
	};
	auto changed = full;
	changed.remove(u"streams"_q);
	invalid(changed, Purple::SyncLocalError::MissingField);
	changed = full;
	changed.insert(u"install"_q, u"in-"_q + QString(25, u'a') + u'b');
	invalid(changed, Purple::SyncLocalError::InvalidId);
	changed = full;
	changed.insert(u"version"_q, 3);
	CHECK(Purple::ParseSyncLocalState(
		QJsonDocument(changed).toJson(QJsonDocument::Compact)).status
		== Purple::SyncLocalStatus::NewerVersion);
	changed = full;
	auto changedStreams = streams;
	auto changedConfig = streams.value(u"config"_q).toObject();
	changedConfig.insert(u"seq"_q, 1);
	changedStreams.insert(u"config"_q, changedConfig);
	changed.insert(u"streams"_q, changedStreams);
	invalid(changed, Purple::SyncLocalError::InvalidCounters);
	changedConfig.insert(u"pending_seq"_q, 1);
	changedConfig.insert(u"confirmed_seq"_q, 1);
	changedStreams.insert(u"config"_q, changedConfig);
	changed.insert(u"streams"_q, changedStreams);
	invalid(changed, Purple::SyncLocalError::InvalidCounters);
	changedConfig.insert(u"pending_seq"_q, 2);
	changedConfig.insert(u"confirmed_seq"_q, 0);
	changedStreams.insert(u"config"_q, changedConfig);
	changed.insert(u"streams"_q, changedStreams);
	invalid(changed, Purple::SyncLocalError::InvalidCounters);
	changedConfig.insert(u"pending_seq"_q, 1);
	changedConfig.insert(u"confirmed_seq"_q, 0);
	changedStreams.insert(u"config"_q, changedConfig);
	changed.insert(u"streams"_q, changedStreams);
	invalid(changed, Purple::SyncLocalError::InvalidHash);
	changed = full;
	changedConfig = streams.value(u"config"_q).toObject();
	changedConfig.insert(u"seen_seq"_q, QJsonObject{ { u"bad"_q, 1 } });
	changedStreams.insert(u"config"_q, changedConfig);
	changed.insert(u"streams"_q, changedStreams);
	invalid(changed, Purple::SyncLocalError::InvalidConfig);
	CHECK(Purple::ParseSyncLocalState("{\"version\":1,\"version\":1}").error
		== Purple::SyncLocalError::InvalidJson);
	CHECK(Purple::ParseSyncLocalState(QByteArray(4 * 1024 * 1024 + 1, ' ')).error
		== Purple::SyncLocalError::SizeLimit);
}

void TestSyncAccountBinding() {
	Begin("sync account binding");
	CHECK(!Purple::FormatSyncBindingToken(QByteArray(15, '\0')));
	CHECK(!Purple::FormatSyncBindingToken(QByteArray(17, '\0')));
	const auto entropy = QByteArray::fromHex(
		"00112233445566778899aabbccddeeff");
	const auto token = Purple::FormatSyncBindingToken(entropy);
	CHECK(token.has_value());
	CHECK(*token == u"00112233445566778899aabbccddeeff"_q);
	CHECK(Purple::FormatSyncBindingToken(QByteArray(16, char(0xff)))
		== QString(32, u'f'));

	auto state = Purple::SyncLocalState();
	state.install = u"in-"_q + QString(26, u'a');
	state.space = u"sp-"_q + QString(26, u'a');
	state.createdDevice = u"device-a"_q;
	state.preserved.insert(u"future_root"_q, 42);
	const auto legacy = Purple::SerializeSyncLocalState(state);
	CHECK(bool(legacy));
	CHECK(!legacy.canonical.contains("binding_token"));
	const auto legacyRead = Purple::ParseSyncLocalState(legacy.canonical);
	CHECK(bool(legacyRead));
	CHECK(legacyRead.state.bindingToken.isEmpty());
	CHECK(Purple::SerializeSyncLocalState(legacyRead.state).canonical
		== legacy.canonical);
	CHECK(Purple::CheckSyncAccountBinding(legacyRead.state, token->toLatin1())
		== Purple::SyncAccountBindingVerdict::MissingStateToken);

	state.bindingToken = *token;
	const auto saved = Purple::SerializeSyncLocalState(state);
	CHECK(bool(saved));
	const auto parsed = Purple::ParseSyncLocalState(saved.canonical);
	CHECK(bool(parsed));
	CHECK(parsed.state.bindingToken == *token);
	CHECK(parsed.state.preserved.value(u"future_root"_q).toInt() == 42);
	CHECK(Purple::CheckSyncAccountBinding(parsed.state, QByteArray())
		== Purple::SyncAccountBindingVerdict::MissingAccountToken);
	CHECK(Purple::CheckSyncAccountBinding(parsed.state, QByteArray(32, 'a'))
		== Purple::SyncAccountBindingVerdict::Mismatch);
	CHECK(Purple::CheckSyncAccountBinding(parsed.state, token->toUpper().toLatin1())
		== Purple::SyncAccountBindingVerdict::InvalidAccountToken);
	CHECK(Purple::CheckSyncAccountBinding(parsed.state, QByteArray(31, 'a'))
		== Purple::SyncAccountBindingVerdict::InvalidAccountToken);
	CHECK(Purple::CheckSyncAccountBinding(parsed.state, QByteArray(32, 'g'))
		== Purple::SyncAccountBindingVerdict::InvalidAccountToken);
	CHECK(Purple::CheckSyncAccountBinding(parsed.state, token->toLatin1())
		== Purple::SyncAccountBindingVerdict::Bound);

	auto moved = parsed.state;
	moved.space = u"sp-"_q + QString(25, u'a') + u'e';
	moved.install = u"in-"_q + QString(25, u'a') + u'e';
	CHECK(bool(Purple::SerializeSyncLocalState(moved)));
	CHECK(Purple::CheckSyncAccountBinding(moved, token->toLatin1())
		== Purple::SyncAccountBindingVerdict::Bound);
	CHECK(QJsonDocument::fromJson(
			Purple::SerializeSyncLocalState(moved).canonical).object()
		.value(u"future_root"_q).toInt() == 42);

	const auto invalid = [&](const QJsonValue &value) {
		auto document = QJsonDocument::fromJson(saved.canonical).object();
		document.insert(u"binding_token"_q, value);
		const auto parsed = Purple::ParseSyncLocalState(
			QJsonDocument(document).toJson(QJsonDocument::Compact));
		CHECK(parsed.error == Purple::SyncLocalError::InvalidBindingToken);
	};
	invalid(u""_q);
	invalid(u"ABCDEF0123456789abcdef0123456789"_q);
	invalid(u"abcdef0123456789abcdef012345678"_q);
	invalid(1);
	state.bindingToken = u"ABCDEF0123456789abcdef0123456789"_q;
	CHECK(Purple::SerializeSyncLocalState(state).error
		== Purple::SyncLocalError::InvalidBindingToken);
	CHECK(Purple::CheckSyncAccountBinding(state, token->toLatin1())
		== Purple::SyncAccountBindingVerdict::InvalidState);
	state.bindingToken.clear();
	state.preserved.insert(u"binding_token"_q, *token);
	CHECK(!Purple::SerializeSyncLocalState(state).canonical.contains("binding_token"));
}

void TestOwnMessageLedger() {
	Begin("own message ledger");
	auto state = Purple::SyncLocalState();
	state.install = u"in-"_q + QString(26, u'a');
	state.space = u"sp-"_q + QString(26, u'a');
	state.createdDevice = u"device-a"_q;
	const auto legacy = Purple::SerializeSyncLocalState(state);
	CHECK(bool(legacy));
	CHECK(!legacy.canonical.contains("own_messages"));
	const auto legacyRead = Purple::ParseSyncLocalState(legacy.canonical);
	CHECK(bool(legacyRead));
	CHECK(legacyRead.state.ownMessages.empty());
	const auto first = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space, state.install, state.createdDevice,
		u"macos"_q, u"Purple"_q, 1, 0,
	});
	CHECK(bool(first));
	state.config.seq = 1;
	state.config.confirmedSeq = 1;
	state.config.ownHash = first.payloadHash;
	state.configData.base = first.version.key;
	const auto recorded = Purple::RecordConfirmedOwnConfigMessage(
		state, 101, first.canonical);
	CHECK(bool(recorded));
	CHECK(recorded.changed);
	CHECK_EQ(recorded.state.ownMessages.size(), size_t(1));
	CHECK_EQ(recorded.state.ownMessages[0].messageId, 101);
	CHECK_EQ(recorded.state.ownMessages[0].seq, uint64_t(1));
	CHECK(recorded.state.ownMessages[0].payloadHash == first.payloadHash);
	CHECK_EQ(recorded.state.ownMessages[0].recordHash.size(), 64);
	const auto repeated = Purple::RecordConfirmedOwnConfigMessage(
		recorded.state, 101, first.canonical);
	CHECK(bool(repeated));
	CHECK(!repeated.changed);
	const auto duplicatePost = Purple::RecordConfirmedOwnConfigMessage(
		recorded.state, 102, first.canonical);
	CHECK(bool(duplicatePost));
	CHECK_EQ(duplicatePost.state.ownMessages.size(), size_t(2));
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		duplicatePost.state, 101, first.canonical).error
		== Purple::SyncOwnMessageError::NotOlder);
	CHECK(Purple::RemoveAbsentOwnConfigMessage(duplicatePost.state, 101,
		Purple::SyncOwnMessagePresence::Absent).error
		== Purple::SyncOwnMessageError::NotOlder);
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		duplicatePost.state, 102, first.canonical).error
		== Purple::SyncOwnMessageError::NotOlder);
	CHECK(Purple::RemoveAbsentOwnConfigMessage(
		duplicatePost.state, 102,
		Purple::SyncOwnMessagePresence::Absent).error
		== Purple::SyncOwnMessageError::NotOlder);
	auto missingKeeper = duplicatePost.state;
	missingKeeper.ownMessages.erase(missingKeeper.ownMessages.begin());
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		missingKeeper, 102, first.canonical).error
		== Purple::SyncOwnMessageError::NotOlder);
	const auto firstSaved = Purple::SerializeSyncLocalState(duplicatePost.state);
	CHECK(bool(firstSaved));
	auto unsupportedStream = recorded.state;
	unsupportedStream.ownMessages[0].stream = Purple::SyncLocalStream::Library;
	CHECK(Purple::SerializeSyncLocalState(unsupportedStream).error
		== Purple::SyncLocalError::InvalidOwnMessages);
	const auto firstRead = Purple::ParseSyncLocalState(firstSaved.canonical);
	CHECK(bool(firstRead));
	CHECK_EQ(firstRead.state.ownMessages.size(), size_t(2));
	CHECK(Purple::SerializeSyncLocalState(firstRead.state).canonical
		== firstSaved.canonical);
	auto withUnknown = QJsonDocument::fromJson(firstSaved.canonical).object();
	auto ledgerArray = withUnknown.value(u"own_messages"_q).toArray();
	auto entry = ledgerArray[0].toObject();
	entry.insert(u"future_entry"_q, QJsonObject{ { u"x"_q, 7 } });
	ledgerArray[0] = entry;
	withUnknown.insert(u"own_messages"_q, ledgerArray);
	const auto withUnknownRead = Purple::ParseSyncLocalState(
		QJsonDocument(withUnknown).toJson(QJsonDocument::Compact));
	CHECK(bool(withUnknownRead));
	const auto withUnknownSaved = Purple::SerializeSyncLocalState(
		withUnknownRead.state);
	CHECK(bool(withUnknownSaved));
	CHECK(QJsonDocument::fromJson(withUnknownSaved.canonical).object()
		.value(u"own_messages"_q).toArray()[0].toObject()
		.value(u"future_entry"_q).toObject().value(u"x"_q).toInt() == 7);
	const auto malformed = [&](QJsonArray entries) {
		auto document = withUnknown;
		document.insert(u"own_messages"_q, entries);
		const auto parsed = Purple::ParseSyncLocalState(
			QJsonDocument(document).toJson(QJsonDocument::Compact));
		CHECK(parsed.error == Purple::SyncLocalError::InvalidOwnMessages);
	};
	auto duplicateEntries = ledgerArray;
	duplicateEntries.append(ledgerArray[0]);
	malformed(duplicateEntries);
	for (const auto &field : {
		u"space"_q, u"stream"_q, u"message_id"_q,
		u"install"_q, u"device"_q, u"seq"_q,
		u"payload_sha256"_q, u"record_sha256"_q,
	}) {
		auto bad = ledgerArray;
		auto object = bad[0].toObject();
		object.remove(field);
		bad[0] = object;
		malformed(bad);
	}
	for (const auto &[field, value] : std::vector<std::pair<QString, QJsonValue>>{
		{ u"message_id"_q, 0 },
		{ u"message_id"_q, QJsonValue(qint64(2147483648LL)) },
		{ u"seq"_q, 0 },
		{ u"seq"_q, 2 },
		{ u"stream"_q, u"library"_q },
		{ u"space"_q, u"invalid"_q },
		{ u"install"_q, u"in-"_q + QString(25, u'a') + u'e' },
		{ u"device"_q, u"other"_q },
		{ u"payload_sha256"_q, QString(64, u'A') },
		{ u"record_sha256"_q, QString(64, u'A') },
	}) {
		auto bad = ledgerArray;
		auto object = bad[0].toObject();
		object.insert(field, value);
		bad[0] = object;
		malformed(bad);
	}
	auto tooMany = QJsonArray();
	for (auto id = 1; id <= 257; ++id) {
		auto object = ledgerArray[0].toObject();
		object.insert(u"message_id"_q, id);
		tooMany.append(object);
	}
	malformed(tooMany);
	const auto second = Purple::BuildConfigRecord({
		"version = 1\nname = 'second'\n",
		{ first.version }, std::nullopt, state.space, state.install,
		state.createdDevice, u"macos"_q, u"Purple"_q, 2, 0,
	});
	CHECK(bool(second));
	auto advanced = withUnknownRead.state;
	advanced.config.seq = 2;
	advanced.config.confirmedSeq = 2;
	advanced.config.ownHash = second.payloadHash;
	advanced.configData.base = second.version.key;
	advanced.configData.baseLineage = second.version.lineage;
	const auto edited = Purple::RecordConfirmedOwnConfigMessage(
		advanced, 101, second.canonical);
	CHECK(bool(edited));
	CHECK(edited.changed);
	CHECK_EQ(edited.state.ownMessages[0].seq, uint64_t(2));
	CHECK(edited.state.ownMessages[0].payloadHash == second.payloadHash);
	CHECK(edited.state.ownMessages[0].preserved
		.value(u"future_entry"_q).toObject().value(u"x"_q).toInt() == 7);
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		edited.state, 101, second.canonical).error
		== Purple::SyncOwnMessageError::NotOlder);
	CHECK(bool(Purple::CheckOwnConfigMessageDeletion(
		edited.state, 102, first.canonical)));
	auto migrated = edited.state;
	migrated.space = u"sp-"_q + QString(26, u'e');
	const auto migratedSaved = Purple::SerializeSyncLocalState(migrated);
	CHECK(bool(migratedSaved));
	const auto migratedRead = Purple::ParseSyncLocalState(
		migratedSaved.canonical);
	CHECK(bool(migratedRead));
	CHECK(migratedRead.state.ownMessages[1].space == state.space);
	CHECK(bool(Purple::CheckOwnConfigMessageDeletion(
		migratedRead.state, 102, first.canonical)));
	CHECK(bool(Purple::RemoveAbsentOwnConfigMessage(
		migratedRead.state, 102,
		Purple::SyncOwnMessagePresence::Absent)));
	const auto newSpaceRecord = Purple::BuildConfigRecord({
		"version = 1\nname = 'second'\n",
		{ first.version }, std::nullopt, migrated.space, state.install,
		state.createdDevice, u"macos"_q, u"Purple"_q, 2, 0,
	});
	CHECK(bool(newSpaceRecord));
	CHECK(newSpaceRecord.payloadHash == migrated.config.ownHash);
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
		migratedRead.state, 101, newSpaceRecord.canonical).error
		== Purple::SyncOwnMessageError::IdConflict);
	const auto alteredMetadata = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space, state.install, state.createdDevice,
		u"macos"_q, u"Other"_q, 1, 0,
	});
	CHECK(bool(alteredMetadata));
	CHECK(alteredMetadata.payloadHash == first.payloadHash);
	CHECK(alteredMetadata.canonical != first.canonical);
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		edited.state, 102, alteredMetadata.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		edited.state, 102, second.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		edited.state, 102, first.canonical + " ").error
		== Purple::SyncOwnMessageError::InvalidRecord);
	auto conflictingId = recorded.state;
	conflictingId.ownMessages[0].payloadHash = QString(64, u'b');
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
		conflictingId, 101, first.canonical).error
		== Purple::SyncOwnMessageError::IdConflict);
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		edited.state, 999, first.canonical).error
		== Purple::SyncOwnMessageError::NotFound);
	const auto foreign = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space,
		u"in-"_q + QString(25, u'a') + u'e', state.createdDevice,
		u"macos"_q, u"Purple"_q, 1, 0,
	});
	CHECK(bool(foreign));
	CHECK(Purple::CheckOwnConfigMessageDeletion(
		edited.state, 102, foreign.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
		state, 105, foreign.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
		state, 105, first.canonical + " ").error
		== Purple::SyncOwnMessageError::InvalidRecord);
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
		state, 0, first.canonical).error
		== Purple::SyncOwnMessageError::InvalidMessageId);
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
		advanced, 105, first.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	CHECK(Purple::RemoveAbsentOwnConfigMessage(edited.state, 102,
		Purple::SyncOwnMessagePresence::Present).error
		== Purple::SyncOwnMessageError::NotAbsent);
	const auto removed = Purple::RemoveAbsentOwnConfigMessage(
		edited.state, 102, Purple::SyncOwnMessagePresence::Absent);
	CHECK(bool(removed));
	CHECK(removed.changed);
	CHECK_EQ(removed.state.ownMessages.size(), size_t(1));
	CHECK_EQ(removed.state.ownMessages[0].messageId, 101);
	CHECK(Purple::RemoveAbsentOwnConfigMessage(
		removed.state, 102, Purple::SyncOwnMessagePresence::Absent).error
		== Purple::SyncOwnMessageError::NotFound);
	CHECK(Purple::RemoveAbsentOwnConfigMessage(
		removed.state, 101, Purple::SyncOwnMessagePresence::Absent).error
		== Purple::SyncOwnMessageError::NotOlder);
	auto full = state;
	for (auto id = 1; id <= 256; ++id) {
		auto message = recorded.state.ownMessages.front();
		message.messageId = id;
		full.ownMessages.push_back(message);
	}
	CHECK(bool(Purple::SerializeSyncLocalState(full)));
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
		full, 257, first.canonical).error
		== Purple::SyncOwnMessageError::CapacityExceeded);
}

void TestIssuedRecordAdoption() {
	Begin("issued record adoption");
	auto state = Purple::SyncLocalState();
	state.install = u"in-"_q + QString(26, u'a');
	state.space = u"sp-"_q + QString(26, u'a');
	state.createdDevice = u"device-a"_q;
	const auto first = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space, state.install, state.createdDevice,
		u"macos"_q, u"Purple"_q, 1, 0,
	});
	CHECK(bool(first));
	state.config.seq = 1;
	state.config.pendingSeq = 1;
	state.config.ownHash = first.payloadHash;
	const auto appended = Purple::AppendIssuedConfigRecord(
		state, first.canonical);
	CHECK(bool(appended));
	CHECK(appended.changed);
	CHECK_EQ(appended.state.config.issuedRecords.size(), size_t(1));
	CHECK(!Purple::AppendIssuedConfigRecord(
			appended.state, first.canonical).changed);
	CHECK(Purple::AppendIssuedConfigRecord(state, first.canonical + " ").error
		== Purple::SyncIssueError::InvalidRecord);
	auto wrongPayloadHash = state;
	wrongPayloadHash.config.ownHash = QString(64, u'a');
	CHECK(Purple::AppendIssuedConfigRecord(
			wrongPayloadHash, first.canonical).error
		== Purple::SyncIssueError::RecordMismatch);
	const auto wrongSequence = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space, state.install, state.createdDevice,
		u"macos"_q, u"Purple"_q, 2, 0,
	});
	CHECK(bool(wrongSequence));
	CHECK(Purple::AppendIssuedConfigRecord(
			state, wrongSequence.canonical).error
		== Purple::SyncIssueError::RecordMismatch);
	const auto changedMetadata = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space, state.install, state.createdDevice,
		u"macos"_q, u"Other"_q, 1, 0,
	});
	CHECK(bool(changedMetadata));
	CHECK(Purple::AppendIssuedConfigRecord(
			appended.state, changedMetadata.canonical).error
		== Purple::SyncIssueError::RecordMismatch);
	const auto foreignInstall = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space,
		u"in-"_q + QString(25, u'a') + u'e', state.createdDevice,
		u"macos"_q, u"Purple"_q, 1, 0,
	});
	const auto foreignDevice = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space, state.install,
		u"device-b"_q, u"macos"_q, u"Purple"_q, 1, 0,
	});
	CHECK(bool(foreignInstall));
	CHECK(bool(foreignDevice));
	CHECK(Purple::AppendIssuedConfigRecord(
			state, foreignInstall.canonical).error
		== Purple::SyncIssueError::RecordMismatch);
	CHECK(Purple::AppendIssuedConfigRecord(
			state, foreignDevice.canonical).error
		== Purple::SyncIssueError::RecordMismatch);
	const auto saved = Purple::SerializeSyncLocalState(appended.state);
	CHECK(bool(saved));
	auto document = QJsonDocument::fromJson(saved.canonical).object();
	auto streams = document.value(u"streams"_q).toObject();
	auto config = streams.value(u"config"_q).toObject();
	auto issued = config.value(u"issued_records"_q).toArray();
	auto entry = issued[0].toObject();
	entry.insert(u"future_entry"_q, true);
	issued[0] = entry;
	config.insert(u"issued_records"_q, issued);
	streams.insert(u"config"_q, config);
	document.insert(u"streams"_q, streams);
	const auto withUnknown = Purple::ParseSyncLocalState(
		QJsonDocument(document).toJson(QJsonDocument::Compact));
	CHECK(bool(withUnknown));
	const auto rewritten = Purple::SerializeSyncLocalState(withUnknown.state);
	CHECK(bool(rewritten));
	CHECK(QJsonDocument::fromJson(rewritten.canonical).object()
		.value(u"streams"_q).toObject().value(u"config"_q).toObject()
		.value(u"issued_records"_q).toArray()[0].toObject()
		.value(u"future_entry"_q).toBool());
	auto libraryLog = withUnknown.state;
	libraryLog.library.seq = 1;
	libraryLog.library.pendingSeq = 1;
	libraryLog.library.ownHash = QString(64, u'a');
	libraryLog.library.issuedRecords.push_back({
		1, QString(64, u'b'), QJsonObject{ { u"future"_q, 4 } } });
	const auto librarySaved = Purple::SerializeSyncLocalState(libraryLog);
	CHECK(bool(librarySaved));
	const auto libraryRead = Purple::ParseSyncLocalState(
		librarySaved.canonical);
	CHECK(bool(libraryRead));
	CHECK(libraryRead.state.library.issuedRecords[0].preserved
		.value(u"future"_q).toInt() == 4);
	const auto malformed = [&](QJsonArray values) {
		auto changed = document;
		auto changedStreams = streams;
		auto changedConfig = config;
		changedConfig.insert(u"issued_records"_q, values);
		changedStreams.insert(u"config"_q, changedConfig);
		changed.insert(u"streams"_q, changedStreams);
		CHECK(Purple::ParseSyncLocalState(
			QJsonDocument(changed).toJson(QJsonDocument::Compact)).error
			== Purple::SyncLocalError::InvalidIssuedRecords);
	};
	malformed(QJsonArray{ issued[0], issued[0] });
	malformed(QJsonArray{ QJsonObject{ { u"seq"_q, 0 },
		{ u"record_sha256"_q, entry.value(u"record_sha256"_q) } } });
	malformed(QJsonArray{ QJsonObject{ { u"seq"_q, 2 },
		{ u"record_sha256"_q, entry.value(u"record_sha256"_q) } } });
	malformed(QJsonArray{ QJsonObject{ { u"seq"_q, 1 },
		{ u"record_sha256"_q, QString(64, u'A') } } });
	malformed(QJsonArray{ QJsonObject{ { u"seq"_q, 1 } } });
	auto tooMany = QJsonArray();
	for (auto i = 0; i != 33; ++i) {
		tooMany.append(issued[0]);
	}
	malformed(tooMany);
	auto confirmed = withUnknown.state;
	confirmed.config.pendingSeq = 0;
	confirmed.config.confirmedSeq = 1;
	const auto second = Purple::BuildConfigRecord({
		"version = 1\nname = 'second'\n",
		{ first.version }, std::nullopt, state.space, state.install,
		state.createdDevice, u"macos"_q, u"Purple"_q, 2, 0,
	});
	CHECK(bool(second));
	confirmed.config.seq = 2;
	confirmed.config.confirmedSeq = 2;
	confirmed.config.ownHash = second.payloadHash;
	CHECK(Purple::RecordConfirmedOwnConfigMessage(
			confirmed, 100, first.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	const auto adopted = Purple::AdoptIssuedOwnConfigMessage(
		confirmed, 100, first.canonical);
	CHECK(bool(adopted));
	CHECK(adopted.changed);
	CHECK(bool(Purple::CheckOwnConfigMessageDeletion(
		adopted.state, 100, first.canonical)));
	CHECK(!Purple::AdoptIssuedOwnConfigMessage(
		adopted.state, 100, first.canonical).changed);
	auto movedSpace = confirmed;
	movedSpace.space = u"sp-"_q + QString(25, u'a') + u'e';
	const auto oldSpaceAdopted = Purple::AdoptIssuedOwnConfigMessage(
		movedSpace, 104, first.canonical);
	CHECK(bool(oldSpaceAdopted));
	CHECK(oldSpaceAdopted.changed);
	CHECK(oldSpaceAdopted.state.ownMessages.back().space == state.space);
	CHECK(bool(Purple::CheckOwnConfigMessageDeletion(
		oldSpaceAdopted.state, 104, first.canonical)));
	const auto otherSpaceRecord = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, movedSpace.space, state.install,
		state.createdDevice, u"macos"_q, u"Purple"_q, 1, 0,
	});
	CHECK(bool(otherSpaceRecord));
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			movedSpace, 105, otherSpaceRecord.canonical).error
		== Purple::SyncOwnMessageError::UnissuedRecord);
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			adopted.state, 100, second.canonical).error
		== Purple::SyncOwnMessageError::UnissuedRecord);
	auto conflictingId = confirmed;
	const auto currentHead = Purple::RecordConfirmedOwnConfigMessage(
		conflictingId, 100, second.canonical);
	CHECK(bool(currentHead));
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			currentHead.state, 100, first.canonical).error
		== Purple::SyncOwnMessageError::IdConflict);
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			confirmed, 101, changedMetadata.canonical).error
		== Purple::SyncOwnMessageError::UnissuedRecord);
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			confirmed, 101, foreignInstall.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			confirmed, 101, foreignDevice.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	auto unlogged = confirmed;
	unlogged.config.issuedRecords.clear();
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			unlogged, 102, first.canonical).error
		== Purple::SyncOwnMessageError::UnissuedRecord);
	auto notYetConfirmed = withUnknown.state;
	notYetConfirmed.config.confirmedSeq = 0;
	CHECK(Purple::AdoptIssuedOwnConfigMessage(
			notYetConfirmed, 102, first.canonical).error
		== Purple::SyncOwnMessageError::RecordMismatch);
	CHECK(bool(Purple::RecordConfirmedOwnConfigMessage(
		unlogged, 103, second.canonical)));
	auto evict = confirmed;
	evict.config.seq = 33;
	evict.config.confirmedSeq = 32;
	evict.config.pendingSeq = 33;
	const auto thirtyThird = Purple::BuildConfigRecord({
		"version = 1\nname = 'first'\n",
		{}, std::nullopt, state.space, state.install, state.createdDevice,
		u"macos"_q, u"Purple"_q, 33, 0,
	});
	CHECK(bool(thirtyThird));
	evict.config.ownHash = thirtyThird.payloadHash;
	evict.config.issuedRecords.clear();
	for (auto seq = 1; seq <= 32; ++seq) {
		evict.config.issuedRecords.push_back({
			uint64_t(seq), QString(64, u'a') });
	}
	const auto evicted = Purple::AppendIssuedConfigRecord(
		evict, thirtyThird.canonical);
	CHECK(bool(evicted));
	CHECK_EQ(evicted.state.config.issuedRecords.size(), size_t(32));
	CHECK_EQ(evicted.state.config.issuedRecords.front().seq, uint64_t(2));
	CHECK_EQ(evicted.state.config.issuedRecords.back().seq, uint64_t(33));
}

void TestConfigConfirmationTransition() {
	Begin("config confirmation transition");
	auto state = Purple::SyncLocalState();
	state.install = u"in-"_q + QString(26, u'a');
	state.space = u"sp-"_q + QString(26, u'a');
	state.createdDevice = u"device-a"_q;
	const auto first = Purple::MakeConfigVersion("version = 1\n", {});
	const auto changed = Purple::MakeConfigVersion(
		"version = 1\nname = 'changed'\n", { *first });
	const auto same = Purple::MakeConfigVersion(
		"version = 1\nname = 'changed'\n", { *changed });
	CHECK(first.has_value());
	CHECK(changed.has_value());
	CHECK(same.has_value());
	state.configData.base = first->key;
	state.configData.equiv = { first->key };
	const auto other = u"in-"_q + QString(25, u'b') + u'a';
	state.configData.seenSeq[other] = 8;
	const auto hash = QString(64, u'a');
	const auto reserved = Purple::ReserveSyncSeq(
		state, Purple::SyncLocalStream::Config, hash);
	CHECK(bool(reserved));
	auto pending = reserved.state;
	pending.configData.pending = changed->key;
	const auto readBack = Purple::OwnRecordObservation{
		Purple::OwnRecordObservationKind::Present, 1, hash };
	const auto unknownDevice = Purple::ConfirmConfigReadBack(pending,
		QString(), readBack, *changed);
	CHECK(!unknownDevice.changed);
	CHECK(unknownDevice.verdict == Purple::SyncCloneVerdict::DeviceMismatch);
	const auto mismatched = Purple::ConfirmConfigReadBack(pending,
		u"device-a"_q, readBack, *same);
	CHECK(!mismatched.changed);
	CHECK(mismatched.verdict == Purple::SyncCloneVerdict::InvalidObservation);
	const auto confirmed = Purple::ConfirmConfigReadBack(pending,
		u"device-a"_q, readBack, *changed);
	CHECK(confirmed.changed);
	CHECK(confirmed.state.configData.base == changed->key);
	CHECK(confirmed.state.configData.baseLineage == changed->lineage);
	CHECK(confirmed.state.configData.equiv.empty());
	CHECK(confirmed.state.configData.pending.isEmpty());
	CHECK(confirmed.state.configData.seenSeq == state.configData.seenSeq);
	const auto next = Purple::ReserveSyncSeq(confirmed.state,
		Purple::SyncLocalStream::Config, hash);
	CHECK(bool(next));
	auto samePending = next.state;
	samePending.configData.pending = changed->key;
	samePending.configData.equiv = { same->key };
	const auto sameConfirmed = Purple::ConfirmConfigReadBack(samePending,
		u"device-a"_q, {
			Purple::OwnRecordObservationKind::Present, 2, hash }, *changed);
	CHECK(sameConfirmed.changed);
	CHECK(sameConfirmed.state.configData.equiv == samePending.configData.equiv);
}

void TestSyncSimulation() {
	Begin("sync simulation");
	const auto space = u"sp-"_q + QString(26, u'a');
	const auto installA = u"in-"_q + QString(26, u'a');
	const auto installB = u"in-"_q + QString(25, u'a') + u'e';
	const auto installC = u"in-"_q + QString(25, u'a') + u'i';
	const auto rootText = QByteArray("version = 1\nname = 'root'\n");
	const auto aText = QByteArray("version = 1\nname = 'a'\n");
	const auto bText = QByteArray("version = 1\nname = 'b'\n");
	const auto aSecondText = QByteArray("version = 1\nname = 'a2'\n");
	const auto root = *Purple::MakeConfigVersion(rootText, {});
	const auto aVersion = *Purple::MakeConfigVersion(aText, { root });
	const auto bVersion = *Purple::MakeConfigVersion(bText, { root });
	const auto aSecond = *Purple::MakeConfigVersion(aSecondText, { aVersion });
	struct Message {
		int id = 0;
		QByteArray bytes;
		bool deleted = false;
	};
	struct SavedMessages {
		std::vector<Message> messages;
		int nextId = 1;
		bool failUpload = false;
		bool failSearch = false;
		int searchVisibleThrough = 0;

		int post(const QByteArray &bytes) {
			if (std::exchange(failUpload, false)) {
				return 0;
			}
			const auto id = nextId++;
			messages.push_back({ id, bytes });
			return id;
		}

		bool edit(int id, const QByteArray &bytes) {
			if (std::exchange(failUpload, false)) {
				return false;
			}
			for (auto &message : messages) {
				if (message.id == id && !message.deleted) {
					message.bytes = bytes;
					return true;
				}
			}
			return false;
		}

		QByteArray live(int id) const {
			for (const auto &message : messages) {
				if (message.id == id && !message.deleted) {
					return message.bytes;
				}
			}
			return {};
		}

		std::optional<std::vector<Message>> search() {
			if (std::exchange(failSearch, false)) {
				return std::nullopt;
			}
			auto found = std::vector<Message>();
			for (const auto &message : messages) {
				if (!message.deleted && message.id <= searchVisibleThrough) {
					found.push_back(message);
				}
			}
			std::reverse(found.begin(), found.end());
			return found;
		}

		void erase(int id) {
			for (auto &message : messages) {
				if (message.id == id) {
					message.deleted = true;
				}
			}
		}
	};
	struct Device {
		Purple::SyncLocalState state;
		QByteArray durable;
		std::map<uint64_t, QByteArray> staged;
		int ownMessageId = 0;
	};
	const auto device = [&](const QString &install, const QString &name) {
		auto result = Device();
		result.state.install = install;
		result.state.createdDevice = name;
		result.state.space = space;
		result.state.configData.base = root.key;
		result.state.configData.baseLineage = root.lineage;
		result.durable = Purple::SerializeSyncLocalState(result.state).canonical;
		return result;
	};
	const auto payload = [](const Purple::ConfigVersion &version,
			const QByteArray &text) {
		auto parents = QJsonArray();
		auto lineage = QJsonArray();
		for (const auto &key : version.parents) {
			parents.append(key);
		}
		for (const auto &key : version.lineage) {
			lineage.append(key);
		}
		return QJsonObject{
			{ u"schema"_q, 1 }, { u"key"_q, version.key },
			{ u"parents"_q, parents }, { u"lineage"_q, lineage },
			{ u"warnings"_q, 0 }, { u"text"_q, QString::fromUtf8(text) },
		};
	};
	const auto makeBytes = [&](const Device &writer, uint64_t seq,
			const Purple::ConfigVersion &version, const QByteArray &text) {
		return Purple::SerializeSyncEnvelope(Purple::SyncEnvelope{
			QJsonObject{
				{ u"purple_sync"_q, 1 }, { u"stream"_q, u"config"_q },
				{ u"space"_q, space },
				{ u"writer"_q, QJsonObject{
					{ u"install"_q, writer.state.install },
					{ u"device"_q, writer.state.createdDevice },
					{ u"platform"_q, u"test"_q }, { u"app"_q, u"Purple"_q },
				} },
				{ u"seq"_q, QJsonValue(qint64(seq)) }, { u"at"_q, 0 },
				{ u"payload"_q, payload(version, text) },
			},
		});
	};
	const auto observe = [](const QByteArray &bytes) {
		const auto parsed = Purple::ParseSyncEnvelope(bytes);
		CHECK(bool(parsed));
		return Purple::OwnRecordObservation{
			Purple::OwnRecordObservationKind::Present,
			uint64_t(parsed.envelope.document.value(u"seq"_q).toDouble()),
			parsed.envelope.document.value(u"payload_sha256"_q).toString(),
		};
	};
	const auto head = [](const QByteArray &bytes) {
		const auto parsed = Purple::ParseSyncEnvelope(bytes);
		CHECK(bool(parsed));
		const auto inspected = Purple::InspectConfigPayload(parsed);
		CHECK(bool(inspected));
		const auto document = parsed.envelope.document;
		return Purple::ConfigHead{
			document.value(u"space"_q).toString(),
			document.value(u"writer"_q).toObject().value(u"install"_q).toString(),
			uint64_t(document.value(u"seq"_q).toDouble()),
			inspected.version.key, inspected.version.lineage,
		};
	};
	const auto classification = [&](const Device &reader,
			const QByteArray &text, const std::vector<Purple::ConfigHead> &heads) {
		const auto &local = reader.state;
		return Purple::ClassifyConfig(Purple::SettingsFingerprint(text),
			Purple::ConfigSyncState{
				local.space, local.install, local.configData.base,
				local.configData.baseLineage, local.configData.equiv,
				local.configData.pending, local.configData.seenSeq,
			}, heads);
	};
	const auto stageAndPersist = [&](Device &writer,
			const Purple::ConfigVersion &version, const QByteArray &text) {
		const auto bytes = makeBytes(writer, writer.state.config.seq + 1,
			version, text);
		CHECK(bool(bytes));
		const auto observation = observe(bytes.canonical);
		writer.staged[observation.seq] = bytes.canonical;
		const auto reserved = Purple::ReserveSyncSeq(writer.state,
			Purple::SyncLocalStream::Config, observation.payloadHash);
		CHECK(bool(reserved));
		CHECK_EQ(reserved.seq, observation.seq);
		writer.state = reserved.state;
		const auto durable = Purple::SerializeSyncLocalState(writer.state);
		CHECK(bool(durable));
		writer.durable = durable.canonical;
	};
	const auto confirm = [&](Device &writer, const QByteArray &readBack) {
		const auto result = Purple::ConfirmSyncReadBack(writer.state,
			writer.state.createdDevice, Purple::SyncLocalStream::Config,
			observe(readBack));
		CHECK(result.changed);
		CHECK(result.verdict == Purple::SyncCloneVerdict::NoClone);
		writer.state = result.state;
		writer.staged.erase(writer.state.config.seq);
		writer.durable = Purple::SerializeSyncLocalState(writer.state).canonical;
	};

	auto store = SavedMessages();
	auto a = device(installA, u"device-a"_q);
	auto b = device(installB, u"device-b"_q);
	auto c = device(installC, u"device-c"_q);
	stageAndPersist(a, root, rootText);
	const auto stagedRoot = a.staged.at(1);
	const auto persistedBeforeUpload = a.durable;
	a.state = device(installA, u"device-a"_q).state;
	CHECK_EQ(a.state.config.seq, uint64_t(0));
	const auto recovered = Purple::ParseSyncLocalState(persistedBeforeUpload);
	CHECK(bool(recovered));
	a.state = recovered.state;
	CHECK_EQ(a.state.config.pendingSeq, uint64_t(1));
	CHECK(a.staged.at(a.state.config.pendingSeq) == stagedRoot);
	CHECK(observe(a.staged.at(1)).payloadHash == a.state.config.ownHash);
	const auto conflictingReadBack = makeBytes(a, 1, bVersion, bText);
	CHECK(bool(conflictingReadBack));
	const auto rejectedConfirmation = Purple::ConfirmSyncReadBack(a.state,
		u"device-a"_q, Purple::SyncLocalStream::Config,
		observe(conflictingReadBack.canonical));
	CHECK(!rejectedConfirmation.changed);
	CHECK(rejectedConfirmation.verdict == Purple::SyncCloneVerdict::HashMismatch);
	CHECK_EQ(rejectedConfirmation.state.config.pendingSeq, uint64_t(1));
	store.failSearch = true;
	CHECK(!store.search().has_value());
	CHECK(Purple::CheckSyncClone(a.state, u"device-a"_q,
		Purple::SyncLocalStream::Config, {})
		== Purple::SyncCloneVerdict::PendingReconcile);
	const auto recoveredSearch = store.search();
	CHECK(recoveredSearch.has_value());
	CHECK(recoveredSearch->empty());
	const auto absent = Purple::OwnRecordObservation{
		Purple::OwnRecordObservationKind::Absent,
	};
	CHECK(Purple::CheckSyncClone(a.state, u"device-a"_q,
		Purple::SyncLocalStream::Config, absent)
		== Purple::SyncCloneVerdict::NoClone);
	store.failUpload = true;
	const auto failedPost = store.post(a.staged.at(1));
	CHECK_EQ(failedPost, 0);
	CHECK_EQ(a.state.config.pendingSeq, uint64_t(1));
	a.ownMessageId = store.post(a.staged.at(1));
	CHECK(a.ownMessageId > 0);
	CHECK(store.live(a.ownMessageId) == stagedRoot);
	confirm(a, store.live(a.ownMessageId));
	CHECK_EQ(a.state.config.pendingSeq, uint64_t(0));
	CHECK(a.staged.empty());
	store.searchVisibleThrough = a.ownMessageId;
	const auto delayedSearch = store.search();
	CHECK(delayedSearch.has_value());
	CHECK_EQ(delayedSearch->size(), size_t(1));

	stageAndPersist(a, aVersion, aText);
	const auto editedBytes = a.staged.at(2);
	CHECK(store.edit(a.ownMessageId, editedBytes));
	CHECK(store.live(a.ownMessageId) == editedBytes);
	CHECK(delayedSearch->front().bytes == stagedRoot);
	const auto liveHead = head(store.live(a.ownMessageId));
	const auto staleHead = head(delayedSearch->front().bytes);
	const auto liveResult = classification(b, rootText,
		{ staleHead, liveHead });
	CHECK_EQ(liveResult.heads.size(), size_t(1));
	CHECK_EQ(liveResult.heads.front().head.seq, uint64_t(2));
	CHECK(liveResult.heads.front().kind == Purple::ConfigHeadKind::Ahead);
	confirm(a, store.live(a.ownMessageId));
	CHECK_EQ(a.state.config.confirmedSeq, uint64_t(2));

	stageAndPersist(a, aSecond, aSecondText);
	const auto oldId = a.ownMessageId;
	const auto newId = store.post(a.staged.at(3));
	CHECK(newId > oldId);
	CHECK(!store.live(oldId).isEmpty());
	store.searchVisibleThrough = newId;
	const auto reordered = store.search();
	CHECK(reordered.has_value());
	const auto repostHeads = std::vector<Purple::ConfigHead>{
		head(reordered->front().bytes), head(reordered->back().bytes),
	};
	const auto repostResult = classification(b, rootText, repostHeads);
	CHECK_EQ(repostResult.heads.size(), size_t(1));
	CHECK_EQ(repostResult.heads.front().head.seq, uint64_t(3));
	CHECK(repostResult.heads.front().head.key == aSecond.key);
	confirm(a, store.live(newId));
	a.ownMessageId = newId;
	store.erase(oldId);
	CHECK(store.live(oldId).isEmpty());
	CHECK(!store.live(newId).isEmpty());
	const auto cleanedSearch = store.search();
	CHECK(cleanedSearch.has_value());
	CHECK(std::none_of(cleanedSearch->begin(), cleanedSearch->end(),
		[=](const auto &message) { return message.id == oldId; }));

	stageAndPersist(b, bVersion, bText);
	b.ownMessageId = store.post(b.staged.at(1));
	CHECK(b.ownMessageId > 0);
	confirm(b, store.live(b.ownMessageId));
	const auto split = classification(c, rootText,
		{ head(store.live(a.ownMessageId)), head(store.live(b.ownMessageId)) });
	CHECK(split.split);
	CHECK_EQ(split.heads.size(), size_t(2));
	const auto concurrent = classification(c, bText,
		{ head(store.live(a.ownMessageId)) });
	CHECK(!concurrent.split);
	CHECK_EQ(concurrent.heads.size(), size_t(1));
	CHECK(concurrent.heads.front().kind == Purple::ConfigHeadKind::Concurrent);
	CHECK(c.state.configData.base == root.key);

	const auto oldDurable = persistedBeforeUpload;
	const auto rewound = Purple::ParseSyncLocalState(oldDurable);
	CHECK(bool(rewound));
	CHECK(Purple::CheckSyncClone(rewound.state, u"device-a"_q,
		Purple::SyncLocalStream::Config, observe(store.live(a.ownMessageId)))
		== Purple::SyncCloneVerdict::RemoteAhead);
	const auto replacement = makeBytes(a, a.state.config.seq,
		bVersion, bText);
	CHECK(bool(replacement));
	CHECK(Purple::CheckSyncClone(a.state, u"device-a"_q,
		Purple::SyncLocalStream::Config, observe(replacement.canonical))
		== Purple::SyncCloneVerdict::HashMismatch);
	CHECK(Purple::CheckSyncClone(a.state, u"device-a"_q,
		Purple::SyncLocalStream::Config, observe(store.live(a.ownMessageId)))
		== Purple::SyncCloneVerdict::NoClone);
}

void TestSyncStatus() {
	Begin("sync status");
	using Status = Purple::SyncStatus;
	using Tier = Purple::SyncAttentionTier;
	using Action = Purple::SyncPrimaryAction;
	using Problem = Purple::SyncProblem;
	const auto ordered = std::array{
		Status::NeedsChoice,
		Status::PausedForProblem,
		Status::UpdateReady,
		Status::NotSyncingFileError,
		Status::CantSync,
		Status::WaitingForConnection,
		Status::Syncing,
		Status::UpToDate,
	};
	const auto withStatus = [](int index) {
		auto facts = Purple::SyncStatusFacts();
		facts.enabled = true;
		switch (index) {
		case 0: facts.needsChoice = true; break;
		case 1: facts.problem = Problem::AccountSignedOut; break;
		case 2: facts.updateReady = true; break;
		case 3: facts.fileError = true; break;
		case 4: facts.cantSync = true; break;
		case 5: facts.waitingForConnection = true; break;
		case 6: facts.syncing = true; break;
		case 7: break;
		}
		return facts;
	};
	for (auto higher = 0; higher != int(ordered.size()); ++higher) {
		for (auto lower = higher + 1; lower != int(ordered.size()); ++lower) {
			auto facts = withStatus(higher);
			const auto additional = withStatus(lower);
			facts.needsChoice |= additional.needsChoice;
			if (additional.problem != Problem::None) {
				facts.problem = additional.problem;
			}
			facts.updateReady |= additional.updateReady;
			facts.fileError |= additional.fileError;
			facts.cantSync |= additional.cantSync;
			facts.waitingForConnection |= additional.waitingForConnection;
			facts.syncing |= additional.syncing;
			CHECK(Purple::ResolveSyncStatus(facts).status == ordered[higher]);
		}
		auto facts = withStatus(higher);
		facts.enabled = false;
		CHECK(Purple::ResolveSyncStatus(facts).status == Status::Off);
		facts.enabled = true;
		facts.manuallyPaused = true;
		CHECK(Purple::ResolveSyncStatus(facts).status == Status::ManuallyPaused);
	}
	const auto check = [](const Purple::SyncStatusFacts &facts,
			Status status, Tier tier, Action action) {
		const auto result = Purple::ResolveSyncStatus(facts);
		CHECK(result.status == status);
		CHECK(result.tier == tier);
		CHECK(result.primaryAction == action);
	};
	auto facts = Purple::SyncStatusFacts();
	check(facts, Status::Off, Tier::StatusOnly, Action::TurnOn);
	facts.enabled = true;
	check(facts, Status::UpToDate, Tier::StatusOnly, Action::None);
	facts.syncing = true;
	check(facts, Status::Syncing, Tier::StatusOnly, Action::None);
	facts.syncing = false;
	facts.waitingForConnection = true;
	check(facts, Status::WaitingForConnection, Tier::StatusOnly,
		Action::None);
	facts.attentionDue = true;
	check(facts, Status::WaitingForConnection, Tier::Notice,
		Action::OpenDetails);
	facts.waitingForConnection = false;
	facts.cantSync = true;
	facts.attentionDue = false;
	check(facts, Status::CantSync, Tier::StatusOnly,
		Action::OpenDetails);
	facts.attentionDue = true;
	check(facts, Status::CantSync, Tier::Notice,
		Action::OpenDetails);
	facts.cantSync = false;
	facts.fileError = true;
	facts.attentionDue = false;
	check(facts, Status::NotSyncingFileError, Tier::StatusOnly,
		Action::OpenDetails);
	facts.attentionDue = true;
	check(facts, Status::NotSyncingFileError, Tier::Notice,
		Action::OpenDetails);
	facts.fileError = false;
	facts.updateReady = true;
	check(facts, Status::UpdateReady, Tier::Notice,
		Action::ReviewUpdate);
	facts.updateReady = false;
	facts.needsChoice = true;
	check(facts, Status::NeedsChoice, Tier::Card,
		Action::ChooseSettings);
	facts.needsChoice = false;
	for (const auto [problem, action] : std::array{
			std::pair(Problem::AccountSignedOut, Action::ChooseAccount),
			std::pair(Problem::OwnMessageDeleted, Action::KeepSyncing),
			std::pair(Problem::NewerClientNeeded, Action::UpdateClient),
			std::pair(Problem::Other, Action::OpenDetails),
		}) {
		facts.problem = problem;
		check(facts, Status::PausedForProblem, Tier::Card, action);
	}
	facts.problem = Problem::None;
	facts.manuallyPaused = true;
	check(facts, Status::ManuallyPaused, Tier::StatusOnly, Action::Resume);
}

void TestSyncPublishPlanner() {
	Begin("sync publish planner");
	using Action = Purple::SyncPublishAction;
	using Attempt = Purple::SyncPublishAttempt;
	using Stream = Purple::SyncLocalStream;
	const auto hashA = QString(64, u'a');
	const auto hashB = QString(64, u'b');
	const auto recordA = QString(64, u'c');
	const auto recordB = QString(64, u'd');
	const auto token = QByteArray(32, 'e');
	auto state = Purple::SyncLocalState();
	state.install = u"in-"_q + QString(26, u'a');
	state.createdDevice = u"device-1"_q;
	state.space = u"sp-"_q + QString(26, u'a');
	state.bindingToken = QString::fromLatin1(token);
	auto policy = Purple::SyncPublishPolicy();
	policy.enabled = true;
	policy.editEnabled = true;
	auto facts = Purple::SyncPublishObservations();
	facts.discoveryComplete = true;
	facts.ready = true;
	facts.ownRecord.kind = Purple::OwnRecordObservationKind::Absent;
	const auto plan = [&](const Purple::SyncLocalState &current,
			Stream stream = Stream::Config) {
		return Purple::PlanSyncPublish(current, token, u"device-1"_q,
			stream, hashB, policy, facts);
	};
	CHECK(bool(Purple::SerializeSyncLocalState(state)));
	CHECK(plan(state).action == Action::ReserveAndStage);
	CHECK(Purple::PlanSyncPublish(state, {}, u"device-1"_q,
		Stream::Config, hashB, policy, facts).action == Action::Pause);
	CHECK(Purple::PlanSyncPublish(state, QByteArray(32, 'f'),
		u"device-1"_q, Stream::Config, hashB, policy, facts).action
		== Action::Pause);
	CHECK(Purple::PlanSyncPublish(state, token, u"device-2"_q,
		Stream::Config, hashB, policy, facts).action == Action::Pause);
	facts.discoveryComplete = false;
	CHECK(plan(state).action == Action::Wait);
	facts.discoveryComplete = true;
	facts.ownRecord.kind = Purple::OwnRecordObservationKind::Unresolved;
	CHECK(plan(state).action == Action::Wait);
	facts.ownRecord.kind = Purple::OwnRecordObservationKind::Absent;
	facts.publishInFlight = true;
	CHECK(plan(state).action == Action::Wait);
	facts.publishInFlight = false;
	CHECK(plan(state, Stream::Library).action == Action::Pause);
	policy.libraryPayloadValidated = true;
	CHECK(plan(state, Stream::Library).action == Action::ReserveAndStage);
	policy.libraryPayloadValidated = false;

	state.config.seq = 1;
	state.config.confirmedSeq = 1;
	state.config.ownHash = hashA;
	facts.ownRecord = { Purple::OwnRecordObservationKind::Present,
		1, hashA };
	CHECK(bool(Purple::SerializeSyncLocalState(state)));
	CHECK(plan(state).action == Action::Reconcile);
	facts.ready = false;
	CHECK(plan(state).action == Action::Wait);
	facts.ready = true;
	state.ownMessages.push_back({ state.space, Stream::Config, 10,
		state.install, state.createdDevice, 1, hashA, recordA });
	CHECK(bool(Purple::SerializeSyncLocalState(state)));
	CHECK(plan(state).action == Action::ReserveAndStage);
	facts.ownRecord.payloadHash = hashB;
	CHECK(plan(state).action == Action::Pause);
	facts.ownRecord.payloadHash = hashA;
	facts.ownRecord.kind = Purple::OwnRecordObservationKind::Absent;
	CHECK(plan(state).action == Action::Pause);
	facts.ownRecord.kind = Purple::OwnRecordObservationKind::Present;
	const auto reserved = Purple::ReserveSyncSeq(state, Stream::Config, hashB);
	CHECK(bool(reserved));
	auto pending = reserved.state;
	pending.config.issuedRecords.push_back({ 2, recordB });
	CHECK(bool(Purple::SerializeSyncLocalState(pending)));
	facts.stagedRecordMatches = true;
	facts.stagedRecordHash = recordB;
	facts.attempt = Attempt::MayHaveReachedServer;
	CHECK(plan(pending).action == Action::Reconcile);
	facts.ready = false;
	CHECK(plan(pending).action == Action::Wait);
	facts.ready = true;
	facts.attempt = Attempt::None;
	CHECK(plan(pending).action == Action::Pause);
	facts.attempt = Attempt::Unsent;
	facts.stagedRecordHash = recordA;
	CHECK(plan(pending).action == Action::Pause);
	facts.stagedRecordHash = recordB;
	facts.ownHead = { 10, recordA, false };
	CHECK(plan(pending).action == Action::Reconcile);
	facts.ownHead.fresh = true;
	CHECK(plan(pending).action == Action::Edit);
	CHECK_EQ(plan(pending).messageId, 10);
	facts.ready = false;
	CHECK(plan(pending).action == Action::Wait);
	facts.ready = true;
	facts.ownHead.recordHash = recordB;
	CHECK(plan(pending).action == Action::Pause);
	facts.ownHead.recordHash = recordA;
	policy.editEnabled = false;
	CHECK(plan(pending).action == Action::Post);
	facts.ready = false;
	CHECK(plan(pending).action == Action::Wait);
	facts.ready = true;
	policy.editEnabled = true;
	facts.editRefused = true;
	CHECK(plan(pending).action == Action::Post);
	facts.editRefused = false;
	facts.ownRecord = { Purple::OwnRecordObservationKind::Present,
		2, hashB };
	CHECK(plan(pending).action == Action::Reconcile);
	facts.ownRecord.seq = 1;
	facts.stagedRecordMatches = false;
	CHECK(plan(pending).action == Action::Pause);
	facts.ready = false;
	CHECK(plan(pending).action == Action::Pause);
	facts.ready = true;

	state.config.seq = 2;
	state.config.confirmedSeq = 2;
	state.config.ownHash = hashB;
	state.ownMessages.push_back({ state.space, Stream::Config, 11,
		state.install, state.createdDevice, 2, hashB, recordB });
	facts.ownRecord = { Purple::OwnRecordObservationKind::Present,
		2, hashB };
	CHECK(bool(Purple::SerializeSyncLocalState(state)));
	CHECK(plan(state).action == Action::RetireCandidate);
	CHECK_EQ(plan(state).messageId, 10);
	facts.ready = false;
	CHECK(plan(state).action == Action::Wait);
	facts.ready = true;
	CHECK(Purple::CheckOwnConfigMessageDeletion(state, 999, {}).error
		== Purple::SyncOwnMessageError::NotFound);
}

void TestSetListMembersAndComments() {
	using namespace Purple;
	Begin("SetListMembers and inherited comments");
	const auto list = u"work.one"_q;
	const auto global = u"version = 1\n# global file\n[lists.'work.one'] # list note\n"
		"title = 'Work'\nkinds = ['groups']\nfuture = { x = [1, 2] }\n"
		"members  = [ # opening note\n"
		"  # independent note\n"
		"  11,  # Alpha\n"
		"  22,  # Beta\n"
		"] # closing note\n"
		"[lists.other]\nmembers = [99]\n"
		"[unknown]\ntext = '''\n[lists.fake]\n'''\n"_q;
	const auto comments = ListMemberComments(global, Path(), list);
	CHECK(comments == (std::map<PeerIdValue, QString>{
		{ 11, u"Alpha"_q }, { 22, u"Beta"_q } }));
	const auto title = [&](PeerIdValue id) {
		const auto i = comments.find(id);
		return i != comments.end() ? i->second : u"New chat"_q;
	};
	const auto appended = SetListMembers(global, Path(), list, { 11, 22, 33 }, title);
	CHECK(appended.ok());
	CHECK(appended.changed);
	CHECK_EQ(appended.text, QString(global).replace(
		u"  22,  # Beta\n"_q, u"  22,  # Beta\n  33, # New chat\n"_q));
	CHECK(ListMembers(appended.text, Path(), list)
		== (std::vector<PeerIdValue>{ 11, 22, 33 }));
	CHECK_EQ(SetListMembers(global, Path(), list, { 11, 22 }, {}).text, global);
	CHECK(!SetListMembers(global, Path(), list, { 11, 22 }, {}).changed);
	const auto removed = SetListMembers(appended.text, Path(), list, { 22, 33 }, {});
	CHECK(removed.ok());
	CHECK_EQ(removed.text, QString(appended.text).replace(u"  11,  # Alpha\n"_q, QString()));
	const auto reordered = SetListMembers(global, Path(), list, { 22, 11 }, {});
	CHECK(reordered.ok());
	CHECK_EQ(reordered.text, QString(global).replace(
		u"  11,  # Alpha\n  22,  # Beta\n"_q,
		u"  22,  # Beta\n  11,  # Alpha\n"_q));
	CHECK(ListMemberComments(reordered.text, Path(), list) == comments);
	const auto empty = SetListMembers(global, Path(), list, {}, {});
	CHECK(empty.ok());
	CHECK_EQ(empty.text, QString(global).replace(u"  11,  # Alpha\n"_q, QString())
		.replace(u"  22,  # Beta\n"_q, QString()));
	CHECK(ParseSettings(empty.text, Path()).ok());
	CHECK(ListMembers(empty.text, Path(), list).empty());
	const auto account = u"version = 2\n# account\n[last_seen]\ntrade_p = false # keep\n"
		"[unknown]\nfuture = [3, 4]\n"_q;
	const auto fork = SetListMembers(account, Path(), list, { 11, 33 }, title);
	CHECK(fork.ok());
	CHECK(fork.text.startsWith(account));
	CHECK(!fork.text.contains(u"title ="_q));
	CHECK(!fork.text.contains(u"kinds ="_q));
	CHECK(!fork.text.contains(u"lists.other"_q));
	CHECK(ListMemberComments(fork.text, Path(), list)
		== (std::map<PeerIdValue, QString>{ { 11, u"Alpha"_q }, { 33, u"New chat"_q } }));
	const auto own = LayerSettings(global, Path(), fork.text, u"account.toml"_q);
	CHECK(own.effective.ok());
	const auto work = own.effective.settings.list(list);
	CHECK(work && work->members == (std::vector<PeerIdValue>{ 11, 33 }));
	CHECK(work && work->title == u"Work"_q);
	const auto other = own.effective.settings.list(u"other"_q);
	CHECK(other && other->members == (std::vector<PeerIdValue>{ 99 }));
	auto options = SettingsLayerOptions();
	options.followListMembers = true;
	const auto follow = LayerSettings(global, Path(), fork.text, Path(), options);
	const auto followed = follow.effective.settings.list(list);
	CHECK(followed && followed->members == (std::vector<PeerIdValue>{ 11, 22 }));
	const auto unfork = RemoveTableKey(fork.text, Path(), u"lists.'work.one'"_q, u"members"_q);
	CHECK(unfork.ok());
	CHECK_EQ(unfork.text, account + '\n');
	const auto inherited = LayerSettings(global, Path(), unfork.text, Path());
	const auto restored = inherited.effective.settings.list(list);
	CHECK(restored && restored->members == (std::vector<PeerIdValue>{ 11, 22 }));
	CHECK_EQ(global, u"version = 1\n# global file\n[lists.'work.one'] # list note\n"
		"title = 'Work'\nkinds = ['groups']\nfuture = { x = [1, 2] }\n"
		"members  = [ # opening note\n  # independent note\n"
		"  11,  # Alpha\n  22,  # Beta\n] # closing note\n"
		"[lists.other]\nmembers = [99]\n[unknown]\ntext = '''\n[lists.fake]\n'''\n"_q);
	for (const auto name : { u"plain"_q, u"a.b"_q, u"a\"b\\c"_q, u"💜.work"_q,
			u"a] # b"_q, u" work "_q }) {
		const auto made = SetListMembers(u"version = 2\n"_q, Path(), name, { 7, -8 }, {});
		CHECK(made.ok());
		CHECK(ListMembers(made.text, Path(), name) == (std::vector<PeerIdValue>{ 7, -8 }));
		CHECK(!SetListMembers(made.text, Path(), name, { 7, -8 }, {}).changed);
	}
	const auto noMembers = u"[lists.work]\ntitle   = 'Work' # keep\nunknown = 1\n"_q;
	const auto added = SetListMembers(noMembers, Path(), u"work"_q, {}, {});
	CHECK(added.ok());
	CHECK_EQ(added.text, u"[lists.work]\nmembers = [\n]\ntitle   = 'Work' # keep\nunknown = 1\n"_q);
	const auto newEmpty = SetListMembers(QString(), Path(), list, {}, {});
	CHECK(newEmpty.ok());
	CHECK_EQ(newEmpty.text, u"[lists.\"work.one\"]\nmembers = [\n]\n"_q);
	const auto compact = u"[lists.work]\nmembers = [11, 22, # Beta\n"
		" # independent\n 33] # array note\nunknown = '# 9'\n"_q;
	const auto compactComments = ListMemberComments(compact, Path(), u"work"_q);
	CHECK(compactComments == (std::map<PeerIdValue, QString>{ { 22, u"Beta"_q } }));
	const auto expanded = SetListMembers(compact, Path(), u"work"_q, { 22, 44 }, {});
	CHECK(expanded.ok());
	CHECK_EQ(expanded.text, u"[lists.work]\nmembers = [\n  # independent\n"
		"  22, # Beta\n  44,\n] # array note\nunknown = '# 9'\n"_q);
	CHECK(ListMemberComments(expanded.text, Path(), u"work"_q) == compactComments);
	const auto unicode = u"lists.'💜.work'.members = [11, 22] # keep\nunknown = 3\n"_q;
	const auto unicodeEdit = SetListMembers(unicode, Path(), u"💜.work"_q, { 22 }, {});
	CHECK(unicodeEdit.ok());
	CHECK(unicodeEdit.text.startsWith(u"lists.'💜.work'.members = ["_q));
	CHECK(unicodeEdit.text.endsWith(u"] # keep\nunknown = 3\n"_q));
	CHECK(ListMembers(unicodeEdit.text, Path(), u"💜.work"_q) == (std::vector<PeerIdValue>{ 22 }));
	const auto spaced = u"[lists.work]\nmembers = [\n  1, # Alpha   team\tname\n]\n"_q;
	const auto spacedComments = ListMemberComments(spaced, Path(), u"work"_q);
	CHECK_EQ(spacedComments.at(1), u"Alpha   team\tname"_q);
	const auto spacedFork = SetListMembers(u"version = 2\n"_q, Path(), u"work"_q,
		{ 1 }, [&](PeerIdValue id) { return spacedComments.at(id); });
	CHECK(spacedFork.ok());
	CHECK(ListMemberComments(spacedFork.text, Path(), u"work"_q) == spacedComments);
	auto titleCalls = std::vector<PeerIdValue>();
	const auto freshOnly = SetListMembers(u"[lists.work]\nmembers = [1, 2]\n"_q,
		Path(), u"work"_q, { 2, 3 }, [&](PeerIdValue id) {
			titleCalls.push_back(id);
			return u"Fresh\nname"_q;
		});
	CHECK(freshOnly.ok());
	CHECK(titleCalls == (std::vector<PeerIdValue>{ 3 }));
	CHECK_EQ(ListMemberComments(freshOnly.text, Path(), u"work"_q).at(3), u"Fresh name"_q);
	const auto noComma = SetListMembers(u"[lists.work]\nmembers = [\n  11 # first\n]\n"_q,
		Path(), u"work"_q, { 11, 22 }, {});
	CHECK(noComma.ok());
	CHECK_EQ(noComma.text, u"[lists.work]\nmembers = [\n  11, # first\n  22,\n]\n"_q);
	const auto crlf = QString(global).replace(u"\n"_q, u"\r\n"_q);
	const auto crlfEdit = SetListMembers(crlf, Path(), list, { 22, 33 }, title);
	CHECK(crlfEdit.ok());
	CHECK(!QString(crlfEdit.text).remove(u"\r\n"_q).contains('\n'));
	CHECK(crlfEdit.text.contains(u"  33, # New chat\r\n"_q));
	const auto crlfFork = SetListMembers(u"version = 2\r\n"_q, Path(), list, { 11 }, title);
	CHECK(crlfFork.ok());
	CHECK(!QString(crlfFork.text).remove(u"\r\n"_q).contains('\n'));
	for (const auto bad : {
			u"[lists.work\n"_q, u"lists = 1\n"_q,
			u"lists = { work = { members = [1] } }\n"_q,
			u"[lists]\nwork = { members = [1] }\n"_q,
			u"[lists]\nwork = 1\n"_q,
			u"[lists.work]\nmembers = 'bad'\n"_q,
			u"[lists.work]\nmembers = [1, 'future']\n"_q,
			u"[lists.work]\nmembers = [[1]]\n"_q,
			u"[[lists.work]]\nmembers = [1]\n"_q }) {
		const auto refused = SetListMembers(bad, Path(), u"work"_q, { 2 }, {});
		CHECK(!refused.ok());
		CHECK(!refused.changed);
		CHECK_EQ(refused.text, bad);
	}
	const auto removeBeforeLast = SetListMembers(
		u"[lists.work]\nmembers = [\n  11, # first\n  22 # last\n]\n"_q,
		Path(), u"work"_q, { 22 }, {});
	CHECK(removeBeforeLast.ok());
	CHECK_EQ(removeBeforeLast.text,
		u"[lists.work]\nmembers = [\n  22 # last\n]\n"_q);
	const auto headless = SetListMembers(u"[lists.work]"_q, Path(), u"work"_q, { 1 }, {});
	CHECK(headless.ok());
	CHECK_EQ(headless.text, u"[lists.work]\nmembers = [\n  1,\n]\n"_q);
	const auto crlfHeadless = SetListMembers(u"version = 2\r\n[lists.work]"_q,
		Path(), u"work"_q, { 1 }, {});
	CHECK(crlfHeadless.ok());
	CHECK_EQ(crlfHeadless.text, u"version = 2\r\n[lists.work]\r\nmembers = [\r\n  1,\r\n]\r\n"_q);
	const auto literalReset = RemoveTableKey(
		u"[lists.\"work.one\"]\nmembers = []\n[lists.work]\nmembers = [9]\n"_q,
		Path(), u"lists.\"work.one\""_q, u"members"_q);
	CHECK(literalReset.ok());
	CHECK_EQ(literalReset.text, u"[lists.work]\nmembers = [9]\n"_q);
	const auto commentedReset = RemoveTableKey(
		u"[lists.\"work.one\"] # keep\nmembers = []\n"_q,
		Path(), u"lists.\"work.one\""_q, u"members"_q);
	CHECK(commentedReset.ok());
	CHECK_EQ(commentedReset.text, u"[lists.\"work.one\"] # keep\n"_q);
	for (const auto array : { u"[1, 2, 3]"_q, u"[\n1,\n2,\n3\n]"_q,
			u"[1, # first\n2, # second\n3, # third\n]"_q,
			u"[ # top\n # middle\n1, 2, 3\n # bottom\n]"_q,
			u"[0x1, 0o2, 0b11]"_q, u"[\n  1,\n  2,\n  3,\n]"_q }) {
		const auto original = u"version = 2\n[lists.'work.one']\n"
			"future = { nested = [1, 2] }\nmembers   = %1 # tail\n"
			"[unknown]\nkeep = 'unchanged'\n"_q.arg(array);
		for (const auto &ids : std::vector<std::vector<PeerIdValue>>{
				{}, { 1 }, { 2, 3 }, { 3, 2, 1 }, { 1, 2, 3 }, { 1, 2, 3, 4 },
				{ 4, 4, 2 }, { std::numeric_limits<PeerIdValue>::min(),
					std::numeric_limits<PeerIdValue>::max() } }) {
			const auto edited = SetListMembers(original, Path(), list, ids, {});
			CHECK(edited.ok());
			CHECK(ListMembers(edited.text, Path(), list) == ids);
			CHECK(edited.text.contains(u"future = { nested = [1, 2] }\n"_q));
			CHECK(edited.text.endsWith(u"] # tail\n[unknown]\nkeep = 'unchanged'\n"_q));
			CHECK(ParseSettings(edited.text, Path()).ok());
			const auto roundTrip = SetListMembers(edited.text, Path(), list, ids, {});
			CHECK(roundTrip.ok() && !roundTrip.changed);
			CHECK_EQ(roundTrip.text, edited.text);
			const auto comments = ListMemberComments(edited.text, Path(), list);
			const auto before = ListMemberComments(original, Path(), list);
			for (const auto &[id, comment] : before) {
				if (std::find(ids.begin(), ids.end(), id) != ids.end()) {
					const auto i = comments.find(id);
					CHECK(i != comments.end() && i->second == comment);
				}
			}
			for (const auto note : { u"# top"_q, u"# middle"_q, u"# bottom"_q }) {
				CHECK(!original.contains(note) || edited.text.contains(note));
			}
		}
	}
	CHECK(!SetListMembers(QString(), Path(), u"*reserved"_q, {}, {}).ok());
	CHECK(!SetListMembers(QString(), Path(), QString(), {}, {}).ok());
	CHECK(ListMemberComments(u"invalid = ["_q, Path(), list).empty());
	CHECK(ListMemberComments(global, Path(), u"missing"_q).empty());
}

void TestSpliceBomAndEscapedListNames() {
	using namespace Purple;
	Begin("BOM source offsets and escaped list names");
	const auto listInput = u"\ufefflists.work.members=[1]\n"_q;
	const auto listEdit = SetListMembers(listInput, Path(), u"work"_q, { 1, 2 }, {});
	CHECK(listEdit.ok() && listEdit.changed);
	CHECK(listEdit.text.toUtf8()
		== u"\ufefflists.work.members=[\n  1,\n  2,\n]\n"_q.toUtf8());
	CHECK(!SetListMembers(listEdit.text, Path(), u"work"_q, { 1, 2 }, {}).changed);
	const auto canonical = u"\ufefflists.work.members=[ # opening\n  1, # first\n]\n"_q;
	const auto canonicalEdit = SetListMembers(canonical, Path(), u"work"_q, { 1, 2 }, {});
	CHECK(canonicalEdit.ok() && canonicalEdit.changed);
	CHECK(canonicalEdit.text.toUtf8()
		== u"\ufefflists.work.members=[ # opening\n  1, # first\n  2,\n]\n"_q.toUtf8());
	CHECK_EQ(ListMemberComments(canonicalEdit.text, Path(), u"work"_q).at(1), u"first"_q);
	const auto account = AccountKey{ 0, 42 };
	const auto localInput = u"\ufeffaccount_work_mode.\"0-42\"=\"own\"\n"_q;
	const auto localEdit = SetAccountWorkMode(localInput, Path(), account, AccountWorkMode::Follow);
	CHECK(localEdit.ok() && localEdit.changed);
	CHECK(localEdit.text.toUtf8()
		== u"\ufeffaccount_work_mode.\"0-42\"=\"follow\"\n"_q.toUtf8());
	CHECK(!SetAccountWorkMode(localEdit.text, Path(), account, AccountWorkMode::Follow).changed);
	const auto inlineInput = u"\ufeffaccount_work_mode = { '💜' = 7, '0-42' = 'own' } # keep\n"_q;
	const auto inlineEdit = SetAccountWorkMode(inlineInput, Path(), account, AccountWorkMode::Stock);
	CHECK(inlineEdit.ok() && inlineEdit.changed);
	CHECK(inlineEdit.text.toUtf8()
		== u"\ufeffaccount_work_mode = { '💜' = 7, '0-42' = \"stock\" } # keep\n"_q.toUtf8());
	const auto laterInput = u"\ufeff# preamble\naccount_work_mode.'0-42' = 'own'\n"_q;
	const auto laterEdit = SetAccountWorkMode(laterInput, Path(), account, AccountWorkMode::Follow);
	CHECK(laterEdit.ok());
	CHECK(laterEdit.text.toUtf8()
		== u"\ufeff# preamble\naccount_work_mode.'0-42' = \"follow\"\n"_q.toUtf8());
	const auto embedded = u"[account_work_mode]\n'\ufeff' = 'future'\n'0-42' = 'own'\n"_q;
	const auto embeddedEdit = SetAccountWorkMode(embedded, Path(), account, AccountWorkMode::Stock);
	CHECK(embeddedEdit.ok());
	CHECK(embeddedEdit.text.toUtf8()
		== u"[account_work_mode]\n'\ufeff' = 'future'\n'0-42' = \"stock\"\n"_q.toUtf8());
	for (const auto &entry : std::vector<std::pair<QString, QString>>{
			{ u"work\nteam"_q, u"work\\nteam"_q },
			{ u" work\r\nteam "_q, u" work\\r\\nteam "_q },
			{ u"work\tteam"_q, u"work\\tteam"_q },
			{ u"work\b\fteam"_q, u"work\\b\\fteam"_q },
			{ u"work\u0001\u007fteam"_q, u"work\\u0001\\u007fteam"_q } }) {
		const auto &[name, escaped] = entry;
		const auto global = u"[lists.\"%1\"]\nmembers=[1]\n"_q.arg(escaped);
		CHECK(ParseSettings(global, Path()).ok());
		CHECK(ListMembers(global, Path(), name) == (std::vector<PeerIdValue>{ 1 }));
		const auto existing = SetListMembers(global, Path(), name, { 1, 2 }, {});
		CHECK(existing.ok() && existing.changed);
		CHECK(existing.text.toUtf8()
			== u"[lists.\"%1\"]\nmembers=[\n  1,\n  2,\n]\n"_q.arg(escaped).toUtf8());
		const auto fork = SetListMembers(u"version=2\n"_q, Path(), name, { 1, 2 }, {});
		CHECK(fork.ok() && fork.changed);
		CHECK(ListMembers(fork.text, Path(), name) == (std::vector<PeerIdValue>{ 1, 2 }));
		CHECK(ParseSettings(fork.text, Path()).ok());
		const auto layered = LayerSettings(global, Path(), fork.text, Path());
		const auto list = layered.effective.settings.list(name);
		CHECK(list && list->members == (std::vector<PeerIdValue>{ 1, 2 }));
		CHECK(!SetListMembers(fork.text, Path(), name, { 1, 2 }, {}).changed);
	}
	const auto exactName = u" work\r\nteam "_q;
	const auto exactFork = SetListMembers(u"version=2\n"_q, Path(), exactName, { 1, 2 }, {});
	CHECK(exactFork.ok());
	CHECK(exactFork.text.toUtf8()
		== u"version=2\n\n[lists.\" work\\u000d\\u000ateam \"]\nmembers = [\n  1,\n  2,\n]\n"_q.toUtf8());
}

void TestSetAccountWorkModeSplice() {
	using namespace Purple;
	Begin("Local Work Mode choice splice");
	const auto account = AccountKey{ 0, 42 };
	const auto global = AccountKey{ 0, 11 };
	const auto original = u"# local preamble\nroot_file_account = '0-11' # startup owner\n"
		"global_account = '0-11'\nunknown = [1, 2]\n"
		"[account_work_mode] # choices\n'0-42'  =  'own' # account note\n"
		"'1-42' = 'stock' # other environment\nfuture = { text = '# 💜' }\n"
		"[unknown_table]\ntext = '''\n[account_work_mode]\n'''\n"_q;
	for (const auto mode : { AccountWorkMode::Own, AccountWorkMode::Follow, AccountWorkMode::Stock }) {
		const auto edited = SetAccountWorkMode(original, u"local.toml"_q, account, mode);
		CHECK(edited.ok());
		CHECK(edited.changed == (mode != AccountWorkMode::Own));
		const auto value = mode == AccountWorkMode::Own ? u"own"_q
			: mode == AccountWorkMode::Follow ? u"follow"_q : u"stock"_q;
		CHECK_EQ(edited.text, mode == AccountWorkMode::Own ? original
			: QString(original).replace(u"'own' # account note"_q,
				u"\"%1\" # account note"_q.arg(value)));
		const auto parsed = ParseLocalChoice(edited.text, u"local.toml"_q);
		CHECK(parsed.ok());
		CHECK(AccountWorkModeFor(parsed.choice, account, global) == mode);
		CHECK(AccountWorkModeFor(parsed.choice, AccountKey{ 1, 42 }, global) == AccountWorkMode::Stock);
		CHECK(parsed.choice.rootFileAccount == global);
		CHECK(parsed.choice.globalAccount == global);
		CHECK(!SetAccountWorkMode(edited.text, Path(), account, mode).changed);
		const auto back = SetAccountWorkMode(edited.text, Path(), account, AccountWorkMode::Own);
		CHECK(back.ok());
		CHECK(AccountWorkModeFor(ParseLocalChoice(back.text, Path()).choice,
			account, global) == AccountWorkMode::Own);
	}
	const auto first = SetAccountWorkMode(QString(), Path(), account, AccountWorkMode::Own);
	CHECK(first.ok());
	CHECK_EQ(first.text, u"[account_work_mode]\n\"0-42\" = \"own\"\n"_q);
	const auto added = SetAccountWorkMode(u"[account_work_mode]"_q,
		Path(), account, AccountWorkMode::Stock);
	CHECK(added.ok());
	CHECK_EQ(added.text, u"[account_work_mode]\n\"0-42\" = \"stock\"\n"_q);
	const auto missing = SetAccountWorkMode(u"unknown = 7\r\n"_q, Path(), account, AccountWorkMode::Follow);
	CHECK(missing.ok());
	CHECK_EQ(missing.text, u"unknown = 7\r\n\r\n[account_work_mode]\r\n\"0-42\" = \"follow\"\r\n"_q);
	const auto crlf = QString(original).replace(u"\n"_q, u"\r\n"_q);
	const auto replaced = SetAccountWorkMode(crlf, Path(), account, AccountWorkMode::Stock);
	CHECK(replaced.ok());
	CHECK(!QString(replaced.text).remove(u"\r\n"_q).contains('\n'));
	const auto inserted = SetAccountWorkMode(crlf, Path(), AccountKey{ 0, 55 }, AccountWorkMode::Follow);
	CHECK(inserted.ok());
	CHECK(!QString(inserted.text).remove(u"\r\n"_q).contains('\n'));
	CHECK(inserted.text.contains(u"\"0-55\" = \"follow\"\r\n"_q));
	const auto dotted = u"account_work_mode.'0-42' = 'own' # keep\nunknown = 3\n"_q;
	const auto dottedEdit = SetAccountWorkMode(dotted, Path(), account, AccountWorkMode::Follow);
	CHECK(dottedEdit.ok());
	CHECK_EQ(dottedEdit.text, u"account_work_mode.'0-42' = \"follow\" # keep\nunknown = 3\n"_q);
	const auto inlineText = u"account_work_mode = { '💜' = 7, '0-42' = 'own' } # keep\n"_q;
	const auto inlineEdit = SetAccountWorkMode(inlineText, Path(), account, AccountWorkMode::Stock);
	CHECK(inlineEdit.ok());
	CHECK_EQ(inlineEdit.text, u"account_work_mode = { '💜' = 7, '0-42' = \"stock\" } # keep\n"_q);
	for (const auto bad : { u"[broken"_q, u"account_work_mode = 3\n"_q,
			u"account_work_mode = { '0-11' = 'own' }\n"_q,
			u"account_work_mode.'0-11' = 'own'\n"_q }) {
		const auto refused = SetAccountWorkMode(bad, Path(), account, AccountWorkMode::Follow);
		CHECK(!refused.ok());
		CHECK(!refused.changed);
		CHECK_EQ(refused.text, bad);
	}
	CHECK(!SetAccountWorkMode(original, Path(), AccountKey{ 2, 42 }, AccountWorkMode::Own).ok());
	CHECK(!SetAccountWorkMode(original, Path(), account, AccountWorkMode(-1)).ok());
	const auto globalFollow = SetAccountWorkMode(original, Path(), global, AccountWorkMode::Follow);
	CHECK(globalFollow.ok());
	const auto choice = ParseLocalChoice(globalFollow.text, Path());
	CHECK(AccountWorkModeFor(choice.choice, global, global) == AccountWorkMode::Own);
	CHECK(!choice.warnings.empty());
}

} // namespace

void TestSyncInventory() {
	Begin("sync inventory");
	using Page = Purple::SyncHistoryPageStatus;
	using Status = Purple::SyncCandidateStatus;
	using Read = Purple::SyncCandidateReadStatus;
	using Inventory = Purple::SyncAccountInventoryStatus;
	using Own = Purple::SyncOwnInventoryStatus;
	using Envelope = Purple::SyncEnvelopeStatus;

	CHECK_EQ(Purple::kSyncHistoryPageSize, 100);
	CHECK_EQ(Purple::kSyncRecordMaximumBytes, 4 * 1024 * 1024);
	CHECK_EQ(Purple::SyncRecordCaptionTag(), u"#purplesync"_q);
	CHECK_EQ(Purple::SyncSettingsRecordFileName(),
		u"Purple settings sync.json"_q);
	CHECK_EQ(Purple::SyncPlaylistsRecordFileName(),
		u"Purple playlists sync.json"_q);

	auto pages = Purple::SyncHistoryPages();
	CHECK_EQ(pages.offset(), 0);
	CHECK(pages.Add({ { 100, true }, { 99, false }, { 98, true } })
		== Page::More);
	CHECK_EQ(pages.offset(), 98);
	CHECK_EQ(pages.count(), uint64_t(3));
	CHECK(pages.candidates() == std::vector<int32_t>({ 100, 98 }));
	CHECK(pages.Add({ { 98, true } }) == Page::Stalled);
	CHECK(pages.Add({ { 97, true }, { 97, true } }) == Page::Stalled);
	CHECK(pages.Add({ { 50, true }, { 60, true } }) == Page::Stalled);
	CHECK(pages.Add({ { 0, true } }) == Page::Stalled);
	CHECK(pages.Add({ { -5, true } }) == Page::Stalled);
	CHECK(pages.Add({ { 97, true }, { 120, true } }) == Page::Stalled);
	CHECK_EQ(pages.offset(), 98);
	CHECK_EQ(pages.count(), uint64_t(3));
	CHECK(pages.candidates() == std::vector<int32_t>({ 100, 98 }));
	CHECK(pages.Add({ { 97, false }, { 1, true } }) == Page::More);
	CHECK_EQ(pages.offset(), 1);
	CHECK_EQ(pages.count(), uint64_t(5));
	CHECK(pages.candidates() == std::vector<int32_t>({ 100, 98, 1 }));
	CHECK(pages.Add({}) == Page::Complete);
	CHECK_EQ(pages.count(), uint64_t(5));
	auto top = Purple::SyncHistoryPages();
	const auto maxId = int64_t(std::numeric_limits<int32_t>::max());
	CHECK(top.Add({ { maxId + 1, true } }) == Page::Stalled);
	CHECK(top.Add({ { maxId, true } }) == Page::More);
	CHECK_EQ(top.offset(), std::numeric_limits<int32_t>::max());
	CHECK(top.Add({}) == Page::Complete);
	CHECK(Purple::SyncHistoryPages().Add({}) == Page::Complete);

	auto meta = Purple::SyncHistoryMessageMeta{
		.isMessage = true,
		.isDocument = true,
		.caption = u"#purplesync"_q,
	};
	CHECK(Purple::IsSyncHistoryCandidate(meta));
	meta.caption = u"Settings #purplesync from the laptop"_q;
	CHECK(Purple::IsSyncHistoryCandidate(meta));
	meta.caption = u"#PurpleSync"_q;
	CHECK(!Purple::IsSyncHistoryCandidate(meta));
	meta.caption = QString();
	CHECK(!Purple::IsSyncHistoryCandidate(meta));
	meta.fileNames = { u"Purple settings sync.json"_q };
	CHECK(Purple::IsSyncHistoryCandidate(meta));
	meta.fileNames = { u"Purple playlists sync.json"_q };
	CHECK(Purple::IsSyncHistoryCandidate(meta));
	meta.fileNames = { u"settings.toml"_q };
	CHECK(!Purple::IsSyncHistoryCandidate(meta));
	meta.fileNames = { u"purple settings sync.json"_q };
	CHECK(!Purple::IsSyncHistoryCandidate(meta));
	meta.fileNames = { u"notes.json"_q, u"Purple settings sync.json"_q };
	CHECK(Purple::IsSyncHistoryCandidate(meta));
	meta.caption = u"#purplesync"_q;
	auto forwarded = meta;
	forwarded.forwarded = true;
	CHECK(!Purple::IsSyncHistoryCandidate(forwarded));
	auto service = meta;
	service.isMessage = false;
	CHECK(!Purple::IsSyncHistoryCandidate(service));
	auto photo = meta;
	photo.isDocument = false;
	CHECK(!Purple::IsSyncHistoryCandidate(photo));

	const auto space = *Purple::FormatSyncSpaceId(QByteArray(16, 's'));
	const auto install = *Purple::FormatSyncInstallId(QByteArray(16, 'i'));
	const auto other = *Purple::FormatSyncInstallId(QByteArray(16, 'o'));
	const auto device = u"desktop:"_q + install;
	const auto userId = uint64_t(777);
	const auto textA = QByteArray("version = 1\n# a\n");
	const auto textB = QByteArray("version = 1\n# b\n");
	const auto textC = QByteArray("version = 1\n# c\n");
	const auto build = [&](
			const QByteArray &text,
			uint64_t seq,
			const QString &writer,
			const QString &writerDevice) {
		const auto built = Purple::BuildConfigRecord({
			.text = text,
			.space = space,
			.install = writer,
			.device = writerDevice,
			.platform = u"macOS"_q,
			.app = u"Purple"_q,
			.seq = seq,
			.at = 1700000000 + seq,
		});
		CHECK(bool(built));
		return built;
	};
	const auto sha = [](const QByteArray &bytes) {
		return QString::fromLatin1(QCryptographicHash::hash(
			bytes,
			QCryptographicHash::Sha256).toHex());
	};
	const auto ownA = build(textA, 1, install, device);
	const auto otherB = build(textB, 1, other, u"android-1"_q);

	const auto valid = Purple::ClassifySyncCandidate(7, ownA.canonical);
	CHECK(valid.status == Status::Valid);
	CHECK_EQ(valid.id, 7);
	CHECK(valid.bytes == ownA.canonical);
	CHECK(valid.header.has_value() && valid.header->seq == 1);
	CHECK(valid.envelopeError == Purple::SyncEnvelopeError::None);
	CHECK(valid.configError == Purple::ConfigPayloadError::None);
	CHECK_EQ(valid.documentId, uint64_t(0));

	const auto envelopeOf = [&](const QString &stream,
			const QJsonObject &payload) {
		return Purple::SerializeSyncEnvelope(Purple::SyncEnvelope{
			QJsonObject{
				{ u"purple_sync"_q, 1 },
				{ u"stream"_q, stream },
				{ u"space"_q, space },
				{ u"writer"_q, QJsonObject{
					{ u"install"_q, other },
					{ u"device"_q, u"android-1"_q },
					{ u"platform"_q, u"Android"_q },
					{ u"app"_q, u"Purple"_q },
				} },
				{ u"seq"_q, 3 },
				{ u"at"_q, 0 },
				{ u"payload"_q, payload },
			},
		}).canonical;
	};
	const auto payloadOf = [](const Purple::ConfigVersion &version,
			const QByteArray &text,
			int schema) {
		return QJsonObject{
			{ u"schema"_q, schema },
			{ u"key"_q, version.key },
			{ u"parents"_q, QJsonArray() },
			{ u"lineage"_q, QJsonArray() },
			{ u"warnings"_q, 0 },
			{ u"text"_q, QString::fromUtf8(text) },
		};
	};
	const auto newerText = QByteArray("version = 3\n");
	const auto newerRecord = envelopeOf(
		u"config"_q,
		payloadOf(*Purple::MakeConfigVersion(newerText, {}), newerText, 3));
	CHECK(!newerRecord.isEmpty());
	const auto newer = Purple::ClassifySyncCandidate(8, newerRecord);
	CHECK(newer.status == Status::NewerSchema);
	CHECK(newer.header.has_value());
	const auto wrongKey = Purple::ClassifySyncCandidate(9, envelopeOf(
		u"config"_q,
		payloadOf(*Purple::MakeConfigVersion(textB, {}), textA, 1)));
	CHECK(wrongKey.status == Status::Invalid);
	CHECK(wrongKey.header.has_value());
	CHECK(wrongKey.configError != Purple::ConfigPayloadError::None);
	const auto libraryRecord = envelopeOf(
		u"library"_q,
		QJsonObject{ { u"items"_q, QJsonArray() } });
	const auto library = Purple::ClassifySyncCandidate(10, libraryRecord);
	CHECK(library.status == Status::UnsupportedLibrary);
	CHECK(library.header.has_value());
	auto future = QJsonDocument::fromJson(ownA.canonical).object();
	future.insert(u"stream"_q, u"library.0"_q);
	const auto futureRecord = Purple::ClassifySyncCandidate(
		11,
		QJsonDocument(future).toJson(QJsonDocument::Compact));
	CHECK(futureRecord.status == Status::UnsupportedStream);
	CHECK(futureRecord.header.has_value());
	auto encoded = QJsonDocument::fromJson(ownA.canonical).object();
	encoded.insert(u"encoding"_q, u"gzip+base64"_q);
	const auto encodedRecord = Purple::ClassifySyncCandidate(
		12,
		QJsonDocument(encoded).toJson(QJsonDocument::Compact));
	CHECK(encodedRecord.status == Status::UnsupportedEncoding);
	CHECK(encodedRecord.header.has_value());
	auto major = QJsonDocument::fromJson(ownA.canonical).object();
	major.insert(u"purple_sync"_q, 2);
	CHECK(Purple::ClassifySyncCandidate(
		13,
		QJsonDocument(major).toJson(QJsonDocument::Compact)).status
			== Status::NewerMajor);
	const auto garbage = Purple::ClassifySyncCandidate(14, "not json");
	CHECK(garbage.status == Status::Invalid);
	CHECK(!garbage.header.has_value());
	CHECK(garbage.envelopeError != Purple::SyncEnvelopeError::None);
	const auto oversized = Purple::ClassifySyncCandidate(
		15,
		QByteArray(Purple::kSyncRecordMaximumBytes + 1, ' '));
	CHECK(oversized.status == Status::Oversized);
	CHECK(oversized.bytes.isEmpty());
	CHECK(!oversized.header.has_value());
	CHECK(Purple::ClassifySyncCandidate(
		16,
		QByteArray(Purple::kSyncRecordMaximumBytes, ' ')).status
			== Status::Invalid);

	const auto record = [](Status status, bool header) {
		auto result = Purple::SyncCandidateRecord{ .status = status };
		if (header) {
			result.header = Purple::SyncEnvelopeHeader();
		}
		return result;
	};
	const auto aggregate = [](
			const std::vector<Purple::SyncCandidateRecord> &records) {
		return Purple::AggregateSyncCandidateRead(records);
	};
	CHECK(aggregate({}) == Read::Complete);
	CHECK(aggregate({ valid, valid }) == Read::Complete);
	CHECK(aggregate({ valid, library, futureRecord, encodedRecord })
		== Read::Complete);
	for (const auto status : {
		Status::UnsupportedStream,
		Status::UnsupportedEncoding,
		Status::UnsupportedLibrary,
	}) {
		CHECK(aggregate({ record(status, true) }) == Read::Complete);
		CHECK(aggregate({ record(status, false) }) == Read::NeedsReview);
	}
	for (const auto status : {
		Status::NewerSchema,
		Status::NewerMajor,
		Status::Invalid,
		Status::Vanished,
		Status::Changed,
		Status::Oversized,
	}) {
		CHECK(aggregate({ valid, record(status, true) }) == Read::NeedsReview);
	}
	for (const auto status : {
		Status::RequestFailed,
		Status::Inaccessible,
		Status::Cancelled,
	}) {
		CHECK(aggregate({ record(status, false) }) == Read::Incomplete);
		CHECK(aggregate({ record(Status::Invalid, false), record(status, false) })
			== Read::Incomplete);
		CHECK(aggregate({ record(status, false), record(Status::Invalid, false) })
			== Read::Incomplete);
	}

	const auto directoryOf = [](Purple::SyncCandidateRecord value) {
		value.documentId = 44;
		value.editDate = 55;
		return Purple::SyncDirectoryCandidateOf(value);
	};
	const auto validCandidate = directoryOf(valid);
	CHECK(validCandidate.status == Envelope::Valid);
	CHECK(validCandidate.payloadValidated);
	CHECK_EQ(validCandidate.messageId, int64_t(7));
	CHECK_EQ(validCandidate.documentId, uint64_t(44));
	CHECK_EQ(validCandidate.editDate, uint64_t(55));
	CHECK(validCandidate.original);
	CHECK_EQ(validCandidate.recordHash, sha(ownA.canonical));
	CHECK(validCandidate.header.has_value());
	const auto libraryCandidate = directoryOf(library);
	CHECK(libraryCandidate.status == Envelope::Valid);
	CHECK(!libraryCandidate.payloadValidated);
	CHECK_EQ(libraryCandidate.recordHash, sha(libraryRecord));
	CHECK(directoryOf(futureRecord).status == Envelope::UnsupportedStream);
	CHECK(directoryOf(encodedRecord).status == Envelope::UnsupportedEncoding);
	CHECK(directoryOf(record(Status::NewerMajor, false)).status
		== Envelope::NewerMajor);
	CHECK(directoryOf(newer).status == Envelope::Invalid);
	CHECK(!directoryOf(newer).payloadValidated);
	CHECK(!directoryOf(newer).recordHash.isEmpty());
	CHECK(directoryOf(garbage).status == Envelope::Invalid);
	CHECK(directoryOf(garbage).recordHash.isEmpty());
	CHECK(directoryOf(oversized).recordHash.isEmpty());
	for (const auto status : {
		Status::Vanished,
		Status::Changed,
		Status::Inaccessible,
		Status::RequestFailed,
		Status::Cancelled,
	}) {
		CHECK(directoryOf(record(status, false)).status == Envelope::Invalid);
	}

	const auto scanOf = [](
			const std::vector<Purple::SyncCandidateRecord> &records,
			Purple::SyncHistoryScanStatus status
				= Purple::SyncHistoryScanStatus::Complete) {
		auto scan = Purple::SyncHistoryScanResult{ .status = status };
		for (const auto &value : records) {
			scan.candidateIds.push_back(value.id);
		}
		scan.scannedCount = records.size() + 3;
		return scan;
	};
	const auto finish = [&](
			std::vector<Purple::SyncCandidateRecord> records,
			std::optional<Read> readStatus = std::nullopt,
			Purple::SyncHistoryScanStatus scanStatus
				= Purple::SyncHistoryScanStatus::Complete) {
		for (auto &value : records) {
			value.documentId = uint64_t(value.id) + 5000;
		}
		const auto status = readStatus.value_or(aggregate(records));
		return Purple::FinishSyncAccountInventory(
			userId,
			scanOf(records, scanStatus),
			Purple::SyncCandidateReadResult{
				.status = status,
				.records = std::move(records),
			});
	};
	const auto unread = Purple::FinishSyncAccountInventory(
		userId,
		scanOf({}, Purple::SyncHistoryScanStatus::Cancelled),
		std::nullopt);
	CHECK(unread.status == Inventory::Incomplete);
	CHECK_EQ(unread.accountUserId, userId);
	CHECK(!unread.read.has_value());
	CHECK(!unread.directory.complete);
	CHECK(unread.scan.status == Purple::SyncHistoryScanStatus::Cancelled);
	const auto empty = finish({});
	CHECK(empty.status == Inventory::Complete);
	CHECK(empty.directory.complete);
	CHECK(empty.directory.canCreateSpace);
	CHECK(!empty.directory.selectedSpace.has_value());
	CHECK_EQ(empty.scan.scannedCount, uint64_t(3));
	auto otherRecord = Purple::ClassifySyncCandidate(20, otherB.canonical);
	const auto single = finish({ otherRecord });
	CHECK(single.status == Inventory::Complete);
	CHECK(single.directory.selectedSpace == space);
	CHECK(single.directory.publishableSpace == space);
	CHECK(single.read.has_value() && single.read->records.size() == 1);
	const auto stalled = finish(
		{ otherRecord },
		std::nullopt,
		Purple::SyncHistoryScanStatus::Stalled);
	CHECK(stalled.status == Inventory::Incomplete);
	CHECK(!stalled.directory.complete);
	CHECK(finish({ otherRecord }, Read::Incomplete).status
		== Inventory::Incomplete);
	CHECK(!finish({ otherRecord }, Read::Incomplete).directory.complete);
	CHECK(finish({ otherRecord, newer }).status == Inventory::NeedsReview);
	auto invalidRecord = garbage;
	invalidRecord.id = 21;
	const auto unreadable = finish({ otherRecord, invalidRecord }, Read::Complete);
	CHECK(unreadable.directory.unreadableCandidate);
	CHECK(unreadable.status == Inventory::NeedsReview);
	auto sameId = Purple::ClassifySyncCandidate(20, ownA.canonical);
	const auto collision = finish({ otherRecord, sameId });
	CHECK(collision.directory.messageIdCollision);
	CHECK(collision.status == Inventory::NeedsReview);
	const auto otherFork = Purple::ClassifySyncCandidate(
		22,
		build(textC, 1, other, u"android-1"_q).canonical);
	const auto ambiguous = finish({ otherRecord, otherFork });
	CHECK(ambiguous.directory.selectedSpace == space);
	CHECK(!ambiguous.directory.publishableSpace.has_value());
	CHECK(ambiguous.status == Inventory::NeedsReview);
	auto opaque = library;
	opaque.id = 23;
	const auto opaqueOnly = finish({ opaque });
	CHECK(opaqueOnly.directory.selectedSpace == space);
	CHECK(!opaqueOnly.directory.canCreateSpace);
	CHECK(opaqueOnly.status == Inventory::Complete);

	auto state = Purple::SyncLocalState();
	state.install = install;
	state.createdDevice = device;
	state.space = space;
	CHECK(bool(Purple::SerializeSyncLocalState(state)));
	const auto reconcile = [&](
			const Purple::SyncLocalState &local,
			const Purple::SyncAccountInventoryResult &inventory,
			const QByteArray &staged = {},
			uint64_t user = 777) {
		return Purple::ReconcileOwnConfigInventory(
			local,
			inventory,
			user,
			staged);
	};
	CHECK(reconcile(state, single, {}, 0).status == Own::NeedsReview);
	CHECK(reconcile(state, single, {}, userId + 1).status == Own::NeedsReview);
	CHECK(reconcile(state, stalled).status == Own::Incomplete);
	CHECK(reconcile(state, unread).status == Own::Incomplete);
	CHECK(reconcile(state, finish({ otherRecord }, Read::Incomplete)).status
		== Own::Incomplete);
	CHECK(reconcile(state, ambiguous).status == Own::NeedsReview);
	CHECK(reconcile(state, empty).status == Own::NeedsReview);
	auto emptySelected = empty;
	emptySelected.directory.selectedSpace = space;
	emptySelected.directory.publishableSpace = space;
	const auto absent = reconcile(state, emptySelected);
	CHECK(absent.status == Own::Absent);
	CHECK(absent.observation.kind == Purple::OwnRecordObservationKind::Absent);
	CHECK(absent.cloneVerdict == Purple::SyncCloneVerdict::NoClone);
	CHECK(!absent.pendingMessageId.has_value());
	CHECK(reconcile(state, single).status == Own::Absent);
	auto broken = state;
	broken.install = u"not an install"_q;
	CHECK(reconcile(broken, single).status == Own::NeedsReview);
	auto elsewhere = state;
	elsewhere.space = *Purple::FormatSyncSpaceId(QByteArray(16, 'e'));
	CHECK(reconcile(elsewhere, single).status == Own::NeedsReview);

	const auto reserved = Purple::ReserveSyncSeq(
		state,
		Purple::SyncLocalStream::Config,
		ownA.payloadHash);
	CHECK(bool(reserved));
	CHECK_EQ(reserved.seq, uint64_t(1));
	const auto issued = Purple::AppendIssuedConfigRecord(
		reserved.state,
		ownA.canonical);
	CHECK(bool(issued));
	const auto pending = issued.state;
	CHECK_EQ(pending.config.pendingSeq, uint64_t(1));
	const auto confirmed = Purple::ConfirmSyncReadBack(
		pending,
		device,
		Purple::SyncLocalStream::Config,
		{ Purple::OwnRecordObservationKind::Present, 1, ownA.payloadHash });
	CHECK(confirmed.verdict == Purple::SyncCloneVerdict::NoClone);
	const auto posted = confirmed.state;
	CHECK_EQ(posted.config.pendingSeq, uint64_t(0));

	auto ownFirst = Purple::ClassifySyncCandidate(30, ownA.canonical);
	const auto present = reconcile(posted, finish({ otherRecord, ownFirst }));
	CHECK(present.status == Own::Present);
	CHECK(present.observation.kind
		== Purple::OwnRecordObservationKind::Present);
	CHECK_EQ(present.observation.seq, uint64_t(1));
	CHECK_EQ(present.observation.payloadHash, ownA.payloadHash);
	CHECK_EQ(present.head.messageId, 30);
	CHECK_EQ(present.head.recordHash, sha(ownA.canonical));
	CHECK(present.head.fresh);
	CHECK(present.cloneVerdict == Purple::SyncCloneVerdict::NoClone);
	CHECK(present.duplicateHeadMessageIds.empty());
	auto ownLater = ownFirst;
	ownLater.id = 34;
	auto ownEarlier = ownFirst;
	ownEarlier.id = 26;
	const auto duplicated = reconcile(
		posted,
		finish({ ownLater, otherRecord, ownFirst, ownEarlier }));
	CHECK(duplicated.status == Own::Present);
	CHECK_EQ(duplicated.head.messageId, 26);
	CHECK(duplicated.duplicateHeadMessageIds
		== std::vector<int32_t>({ 30, 34 }));
	CHECK(reconcile(state, finish({ ownFirst })).status
		== Own::CloneDetected);
	CHECK(reconcile(state, finish({ ownFirst })).cloneVerdict
		== Purple::SyncCloneVerdict::RemoteAhead);
	const auto ownSecond = Purple::ClassifySyncCandidate(
		31,
		build(textB, 2, install, device).canonical);
	const auto ahead = reconcile(posted, finish({ ownFirst, ownSecond }));
	CHECK(ahead.status == Own::CloneDetected);
	CHECK(ahead.cloneVerdict == Purple::SyncCloneVerdict::RemoteAhead);
	const auto rewritten = Purple::ClassifySyncCandidate(
		32,
		build(textB, 1, install, device).canonical);
	const auto mismatch = reconcile(posted, finish({ rewritten }));
	CHECK(mismatch.status == Own::CloneDetected);
	CHECK(mismatch.cloneVerdict == Purple::SyncCloneVerdict::HashMismatch);
	const auto impostor = Purple::ClassifySyncCandidate(
		33,
		build(textB, 2, install, u"desktop:someone-else"_q).canonical);
	const auto clone = reconcile(posted, finish({ ownFirst, impostor }));
	CHECK(clone.status == Own::CloneDetected);
	CHECK(clone.cloneVerdict == Purple::SyncCloneVerdict::DeviceMismatch);
	auto ownInvalid = ownFirst;
	ownInvalid.status = Status::NewerSchema;
	CHECK(reconcile(posted, finish({ ownInvalid }, Read::Complete)).status
		== Own::NeedsReview);
	auto ownZero = ownFirst;
	ownZero.id = 0;
	CHECK(reconcile(posted, finish({ ownZero })).status == Own::NeedsReview);

	CHECK(reconcile(pending, emptySelected).status == Own::NeedsReview);
	CHECK(reconcile(pending, emptySelected, ownA.canonical).status
		== Own::Absent);
	CHECK(reconcile(pending, emptySelected, rewritten.bytes).status
		== Own::NeedsReview);
	CHECK(reconcile(pending, emptySelected, ownSecond.bytes).status
		== Own::NeedsReview);
	CHECK(reconcile(pending, emptySelected, otherB.canonical).status
		== Own::NeedsReview);
	auto stagedLater = ownFirst;
	stagedLater.id = 40;
	auto stagedEarlier = ownFirst;
	stagedEarlier.id = 35;
	const auto found = reconcile(
		pending,
		finish({ stagedLater, otherRecord, stagedEarlier }),
		ownA.canonical);
	CHECK(found.status == Own::PendingFound);
	CHECK(found.pendingMessageId == std::optional<int32_t>(35));
	CHECK_EQ(found.head.messageId, 35);
	CHECK(found.duplicateHeadMessageIds == std::vector<int32_t>({ 40 }));
	CHECK(reconcile(pending, finish({ rewritten }), ownA.canonical).status
		== Own::NeedsReview);
	CHECK(reconcile(pending, finish({ otherRecord }), ownA.canonical).status
		== Own::Absent);
}

void TestAccountIdentityAndLocalChoice() {
	using namespace Purple;
	Begin("Account identity and device-local choices");
	const auto production = AccountKey{ 0, 42 };
	const auto test = AccountKey{ 1, 42 };
	const auto other = AccountKey{ 0, 73 };
	CHECK(production != test);
	for (const auto environment : { 0, 1 }) {
		for (const auto id : { int64(1), int64(42),
				std::numeric_limits<int64>::max() }) {
			const auto text = AccountKeyText(environment, id);
			CHECK(text.has_value());
			if (text) {
				CHECK(ParseAccountKey(*text) == (AccountKey{ environment, id }));
			}
		}
	}
	CHECK_EQ(*AccountKeyText(0, 42), u"0-42"_q);
	CHECK_EQ(*AccountKeyText(1, 42), u"1-42"_q);
	CHECK(!AccountKeyText(0, 0));
	CHECK(!AccountKeyText(1, -1));
	CHECK(!AccountKeyText(-1, 42));
	CHECK(!AccountKeyText(2, 42));
	for (const auto text : {
			u""_q, u"0"_q, u"0-"_q, u"0-0"_q, u"0--1"_q,
			u"0-+1"_q, u"0-01"_q, u"00-1"_q, u"2-1"_q,
			u"-1-42"_q, u"0-9223372036854775808"_q,
			u"1-18446744073709551615"_q, u"0-1e3"_q, u"0-1.0"_q,
			u"0-1/../../settings.toml"_q, u"../0-42"_q,
			u"0-42\\settings.toml"_q, u"0-42:extra"_q,
			u" 0-42"_q, u"0-42 "_q, u"0-42\n"_q,
			u"0-\u0661"_q, u"\uff10-42"_q }) {
		CHECK(!ParseAccountKey(text));
	}
	CHECK(!ParseAccountKey(QString::fromUtf16(u"0-42\0tail", 9)));
	const auto empty = ParseLocalChoice(QString(), u"local.toml"_q);
	CHECK(empty.ok());
	CHECK(empty.warnings.empty());
	CHECK(!empty.choice.globalAccount);
	CHECK(!empty.choice.rootFileAccount);
	CHECK(empty.choice.accountWorkMode.empty());
	CHECK(GlobalAccountFor(empty.choice, production) == production);
	CHECK(!GlobalAccountFor(empty.choice, AccountKey{ 0, 0 }));
	CHECK(AccountWorkModeFor(empty.choice, test, production)
		== AccountWorkMode::Own);
	CHECK(ParseOwnerRecord(QString(), u"root.toml"_q).status
		== OwnerRecordStatus::Missing);
	CHECK(ParseOwnerRecord(u"# no owner yet\n"_q, u"root.toml"_q).status
		== OwnerRecordStatus::Missing);
	const auto text = u"global_account = '1-42'\n"
		"root_file_account = '0-42'\n"
		"[account_work_mode]\n"
		"'0-42' = 'stock'\n"
		"'1-42' = 'follow'\n"
		"'0-73' = 'own'\n"_q;
	const auto parsed = ParseLocalChoice(text, u"local.toml"_q);
	CHECK(parsed.ok());
	CHECK(parsed.choice.globalAccount == test);
	CHECK(parsed.choice.rootFileAccount == production);
	CHECK(parsed.choice.accountWorkMode.size() == 3);
	CHECK(parsed.warnings.size() == 1);
	CHECK(GlobalAccountFor(parsed.choice, other) == test);
	CHECK(AccountWorkModeFor(parsed.choice, production, test)
		== AccountWorkMode::Stock);
	CHECK(AccountWorkModeFor(parsed.choice, test, test)
		== AccountWorkMode::Own);
	CHECK(AccountWorkModeFor(parsed.choice, test, production)
		== AccountWorkMode::Follow);
	CHECK(AccountWorkModeFor(parsed.choice, other, test)
		== AccountWorkMode::Own);
	const auto owner = ParseOwnerRecord(text, u"local.toml"_q);
	CHECK(owner.ok());
	CHECK(owner.account == production);
	const auto otherOwner = ParseOwnerRecord(
		u"root_file_account = '1-42'\n"_q, u"root.toml"_q);
	CHECK(otherOwner.ok());
	CHECK(otherOwner.account == test);
	CHECK(otherOwner.account != owner.account);
	const auto fallback = ParseLocalChoice(
		u"global_account = '../0-73'\nroot_file_account = '1-42'\n"_q,
		u"local.toml"_q);
	CHECK(fallback.ok());
	CHECK(fallback.warnings.size() == 1);
	CHECK(!fallback.choice.globalAccount);
	CHECK(GlobalAccountFor(fallback.choice, production) == production);
	CHECK(fallback.choice.rootFileAccount == test);
	for (const auto value : {
			u"42"_q, u"true"_q, u"[]"_q, u"{}"_q, u"'0-0'"_q,
			u"'2-42'"_q, u"'0-042'"_q, u"'0-42/other'"_q }) {
		const auto local = ParseLocalChoice(
			u"global_account = %1\nroot_file_account = %1\n"_q.arg(value),
			u"local.toml"_q);
		CHECK(local.ok());
		CHECK(local.warnings.size() == 2);
		CHECK(!local.choice.globalAccount);
		CHECK(!local.choice.rootFileAccount);
		CHECK(GlobalAccountFor(local.choice, production) == production);
		const auto invalid = ParseOwnerRecord(
			u"root_file_account = %1\n"_q.arg(value), u"root.toml"_q);
		CHECK(invalid.status == OwnerRecordStatus::Invalid);
		CHECK(!invalid.account);
		CHECK(!invalid.error.isEmpty());
	}
	for (const auto broken : {
			u"global_account = \""_q,
			u"root_file_account = '0-42'\nroot_file_account = '1-42'\n"_q,
			u"[account_work_mode\n"_q,
			u"root_file_account = '\u0001'\n"_q }) {
		const auto local = ParseLocalChoice(broken, u"local.toml"_q);
		CHECK(!local.ok());
		CHECK(!local.choice.globalAccount);
		CHECK(!local.choice.rootFileAccount);
		CHECK(local.choice.accountWorkMode.empty());
		const auto invalid = ParseOwnerRecord(broken, u"root.toml"_q);
		CHECK(invalid.status == OwnerRecordStatus::Invalid);
		CHECK(!invalid.account);
	}
	const auto unknown = ParseLocalChoice(
		u"future = { option = 7 }\nversion = 99\n"
		"global_account = '0-42'\nroot_file_account = '1-42'\n"
		"[future_section]\nmode = 'future'\n"_q, u"local.toml"_q);
	CHECK(unknown.ok());
	CHECK(unknown.warnings.empty());
	CHECK(unknown.choice.globalAccount == production);
	CHECK(unknown.choice.rootFileAccount == test);
	CHECK(ParseOwnerRecord(
		u"root_file_account = '0-42'\nfuture = { x = 1 }\n"_q,
		u"root.toml"_q).account == production);
	const auto modes = ParseLocalChoice(
		u"[account_work_mode]\n'0-42' = 'stock'\n'1-42' = 'follow'\n"
		"'0-73' = 'OWN'\n'0-74' = 3\n'0-75' = { mode = 'stock' }\n"
		"'../0-76' = 'stock'\n'0-77' = 'future'\n"_q, u"local.toml"_q);
	CHECK(modes.ok());
	CHECK(modes.warnings.size() == 5);
	CHECK(modes.choice.accountWorkMode.size() == 2);
	CHECK(AccountWorkModeFor(modes.choice, production, other)
		== AccountWorkMode::Stock);
	CHECK(AccountWorkModeFor(modes.choice, test, other)
		== AccountWorkMode::Follow);
	CHECK(AccountWorkModeFor(modes.choice, other, production)
		== AccountWorkMode::Own);
	const auto wrongTable = ParseLocalChoice(
		u"account_work_mode = ['stock']\n"_q, u"local.toml"_q);
	CHECK(wrongTable.ok());
	CHECK(wrongTable.warnings.size() == 1);
	CHECK(wrongTable.choice.accountWorkMode.empty());
	const auto written = SerializeLocalChoice(parsed.choice);
	CHECK(written.has_value());
	if (written) {
		const auto roundTrip = ParseLocalChoice(*written, u"local.toml"_q);
		CHECK(roundTrip.ok());
		CHECK(roundTrip.choice.globalAccount == test);
		CHECK(roundTrip.choice.rootFileAccount == production);
		CHECK(roundTrip.choice.accountWorkMode == parsed.choice.accountWorkMode);
		CHECK(written->contains(u"accounts/1-42/settings.toml"_q));
	}
	const auto named = SerializeLocalChoice(parsed.choice, [](const AccountKey &) {
		return u"Synthetic\nroot_file_account = '1-999'\r\t\u0001\u007f\u2028name"_q;
	});
	CHECK(named.has_value());
	if (named) {
		const auto roundTrip = ParseLocalChoice(*named, u"local.toml"_q);
		CHECK(roundTrip.ok());
		CHECK(roundTrip.choice.rootFileAccount == production);
		CHECK(roundTrip.choice.globalAccount == test);
		CHECK(roundTrip.choice.accountWorkMode == parsed.choice.accountWorkMode);
		CHECK(ParseOwnerRecord(*named, u"local.toml"_q).account == production);
	}
	for (const auto key : { production, test }) {
		const auto record = SerializeOwnerRecord(key);
		CHECK(record.has_value());
		if (record) {
			const auto decoded = ParseOwnerRecord(*record, u"root.toml"_q);
			CHECK(decoded.ok());
			CHECK(decoded.account == key);
		}
	}
	CHECK(!SerializeOwnerRecord(AccountKey{ 2, 42 }));
	CHECK(!SerializeOwnerRecord(AccountKey{ 0, 0 }));
	const auto files = SerializeLocalChoice(parsed.choice, {},
		{ production, test, other });
	CHECK(files.has_value());
	if (files) {
		CHECK(files->contains(u"#   accounts/1-42/settings.toml"_q));
		CHECK(files->contains(u"#   accounts/0-73/settings.toml"_q));
		CHECK(!files->contains(u"#   accounts/0-42/settings.toml"_q));
		CHECK(ParseLocalChoice(*files, u"local.toml"_q)
			.choice.accountWorkMode == parsed.choice.accountWorkMode);
	}
	CHECK(!SerializeLocalChoice(parsed.choice, {}, { AccountKey{ 2, 42 } }));
	CHECK(!SerializeLocalChoice(empty.choice));
	auto choice = LocalChoice();
	choice.rootFileAccount = production;
	const auto defaultWritten = SerializeLocalChoice(choice);
	CHECK(defaultWritten.has_value());
	if (defaultWritten) {
		const auto defaults = ParseLocalChoice(*defaultWritten, u"local.toml"_q);
		CHECK(defaults.choice.globalAccount == production);
		CHECK(defaultWritten->contains(u"# That account's file on this device: settings.toml"_q));
		CHECK(defaults.choice.accountWorkMode.empty());
	}
	choice.globalAccount = AccountKey{ 2, 42 };
	CHECK(!SerializeLocalChoice(choice));
	choice.globalAccount = test;
	choice.accountWorkMode.emplace(u"0-042"_q, AccountWorkMode::Stock);
	CHECK(!SerializeLocalChoice(choice));
	choice.accountWorkMode.clear();
	choice.accountWorkMode.emplace(u"0-42"_q, AccountWorkMode(99));
	CHECK(!SerializeLocalChoice(choice));
}

void TestSettingsScopeAndRemoval() {
	using namespace Purple;
	Begin("Settings scope registry and lossless removal");
	const auto parsed = Parse(QString());
	CHECK(parsed.ok());
	CHECK(!parsed.readRoots.empty());
	for (const auto &root : parsed.readRoots) {
		const auto &registry = SettingsScopeRegistry();
		CHECK(std::any_of(registry.begin(), registry.end(), [&](const auto &entry) {
			return entry.name == root && !entry.future;
		}));
		CHECK(SettingsScope(QString(), root) != SettingScope::Unknown);
	}
	auto incomplete = SettingsScopeRegistry();
	incomplete.erase(std::remove_if(incomplete.begin(), incomplete.end(), [](const auto &entry) {
		return entry.name == u"peek"_q;
	}), incomplete.end());
	auto missing = std::vector<QString>();
	for (const auto &root : parsed.readRoots) {
		if (std::none_of(incomplete.begin(), incomplete.end(), [&](const auto &entry) {
			return entry.name == root;
		})) {
			missing.push_back(root);
		}
	}
	CHECK(missing == std::vector<QString>{ u"peek"_q });
	CHECK(SettingsScope(u"notifications"_q, u"preview_always"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"notifications"_q, u"future_key"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"last_seen"_q, u"reasons_p"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"last_seen"_q, u"trade_p"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"last_seen"_q, u"trade_hold"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"last_seen"_q, u"trade_remember"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"last_seen"_q, u"trade_cooldown"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"lists.work"_q, u"members"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"lists.\"work.one\""_q, u"members"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"lists"_q, u"members"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"lists.work"_q, u"title"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"lists.work.future"_q, u"members"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"presets.work.views"_q, u"lists"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"schedule.rulesets.rules"_q, u"from"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"screen_time.budgets"_q, u"target"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"playlists"_q, u"auto_sync_p"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"playlists"_q, u"menu_item_p"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"playlists"_q, u"keep_downloaded_p"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"music"_q, u"private_listening_p"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(QString(), u"version"_q) == SettingScope::FileLocal);
	CHECK(SettingsScope(QString(), u"list_order"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"sync"_q, u"send_after_save_p"_q) == SettingScope::FileLocal);
	CHECK(SettingsScope(u"suggestions"_q, u"pinned"_q) == SettingScope::FileLocal);
	CHECK(SettingsScope(u"suggestions"_q, u"pinned_when_off_p"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"suggestions"_q, u"hide_invisible_p"_q) == SettingScope::AppWide);
	CHECK(SettingsScope(u"sync.future"_q, u"unknown"_q) == SettingScope::FileLocal);
	CHECK(SettingsScope(u"unknown.peek"_q, u"auto_off"_q) == SettingScope::Unknown);
	CHECK(SettingsScope(u"notifications.unknown"_q, u"x"_q) == SettingScope::Unknown);
	CHECK(SettingsScope(u"\"lists.work\""_q, u"members"_q) == SettingScope::Unknown);
	CHECK(!SettingsTablePath(u"peek] # injected"_q));
	CHECK(!SettingsTablePath(u"peek\n[other"_q));
	CHECK(!SettingsTablePath(u"lists..work"_q));
	CHECK(SettingsTablePath(u"lists.'work.one'"_q)
		== (std::vector<QString>{ u"lists"_q, u"work.one"_q }));
	const auto two = u"# preamble\n[last_seen]\ntrade_p = false # owned\n"
		"trade_hold  = '7s' # retain\n"_q;
	const auto reset = RemoveTableKey(two, Path(), u"last_seen"_q, u"trade_p"_q);
	CHECK(reset.ok());
	CHECK(reset.changed);
	CHECK_EQ(reset.text, u"# preamble\n[last_seen]\ntrade_hold  = '7s' # retain\n"_q);
	CHECK_EQ(RemoveTableKey(two, Path(), u"last_seen"_q, u"missing"_q).text, two);
	CHECK(!RemoveTableKey(two, Path(), u"last_seen"_q, u"missing"_q).changed);
	CHECK_EQ(RemoveTableKey(two, Path(), u"unknown"_q, u"x"_q).text, two);
	CHECK_EQ(RemoveTableKey(u"[last_seen]\ntrade_p = true"_q,
		Path(), u"last_seen"_q, u"trade_p"_q).text, QString());
	CHECK_EQ(RemoveTableKey(u"[last_seen]\n# keep explanation\ntrade_p = true\n"_q,
		Path(), u"last_seen"_q, u"trade_p"_q).text,
		u"[last_seen]\n# keep explanation\n"_q);
	CHECK_EQ(RemoveTableKey(u"[last_seen] # keep header\ntrade_p = true\n"_q,
		Path(), u"last_seen"_q, u"trade_p"_q).text,
		u"[last_seen] # keep header\n"_q);
	const auto quoted = u"[\"last_seen\"]\n\"trade_p\" = true\nother = '# trade_p = false'\n"_q;
	CHECK_EQ(RemoveTableKey(quoted, Path(), u"last_seen"_q, u"trade_p"_q).text,
		u"[\"last_seen\"]\nother = '# trade_p = false'\n"_q);
	CHECK_EQ(RemoveTableKey(u"[custom]\n\"a=b#c\" = 'owned'\nkeep = 7\n"_q,
		Path(), u"custom"_q, u"a=b#c"_q).text,
		u"[custom]\nkeep = 7\n"_q);
	const auto nested = u"# outside\n[lists.'work.one']\nmembers = [\n  1,\n  # owned array note\n  2,\n]\n"
		"[unknown]\nkeep = 4\n"_q;
	CHECK_EQ(RemoveTableKey(nested, Path(), u"lists.'work.one'"_q, u"members"_q).text,
		u"# outside\n[unknown]\nkeep = 4\n"_q);
	const auto emptyArray = RemoveTableKey(u"[lists.work]\nmembers = []\n"_q,
		Path(), u"lists.work"_q, u"members"_q);
	CHECK(emptyArray.ok());
	CHECK_EQ(emptyArray.text, QString());
	for (const auto text : {
			u"last_seen = { trade_p = true }\n"_q,
			u"last_seen.trade_p = true\n"_q,
			u"[[last_seen]]\ntrade_p = true\n"_q,
			u"[last_seen]\ntrade_p = { x = true }\n"_q,
			u"[last_seen]\ntrade_p = [ { x = true } ]\n"_q,
			u"[last_seen\ntrade_p = true\n"_q }) {
		const auto refused = RemoveTableKey(text, Path(), u"last_seen"_q, u"trade_p"_q);
		CHECK(!refused.ok());
		CHECK(!refused.changed);
		CHECK_EQ(refused.text, text);
	}
	const auto crlf = QString(two).replace(u"\n"_q, u"\r\n"_q);
	CHECK_EQ(RemoveTableKey(crlf, Path(), u"last_seen"_q, u"trade_p"_q).text,
		u"# preamble\r\n[last_seen]\r\ntrade_hold  = '7s' # retain\r\n"_q);
	const auto keptA = u"# outside preamble\nversion  = 1 # schema\n"
		"[notifications]\npreview_always = [] # account\n"
		"[last_seen]\ntrade_p = false\ntrade_hold = '7s'\nfuture_key = 'keep'\n"_q;
	const auto keptB = u"[lists.work]\nmembers = [1, 2]\n"_q;
	const auto keptC = u"[unknown]\nraw = '''\n[peek]\nauto_off = 'fake'\n'''\n"
		"[sync]\nsend_after_save_p = true\nfuture = 'file-local'\n"
		"[playlists]\nauto_sync_p = false\n"
		"[music]\nprivate_listening_p = true\n"_q;
	const auto mixed = keptA + u"trade_remember = '1h' # removed\ntrade_cooldown = '2m'\n"_q
		+ keptB + u"title = 'Work'\nfuture_global = 3\n"
		"[lists.work.extra]\nvalue = 9\n"
		"[peek]\n# inside removed table\nauto_off = '2m'\n"_q
		+ QString(keptC).replace(u"[music]\n"_q,
			u"menu_item_p = false\nkeep_downloaded_p = true\n[music]\n"_q)
		+ u"[[schedule.rules]]\nfrom = '09:00'\nto = '10:00'\npreset = 'work'\n"
		"[[presets.work.views]]\nname = 'view'\nlists = []\n"_q;
	const auto expected = QString(keptA).replace(u"version  = 1"_q, u"version  = 2"_q)
		+ keptB + keptC;
	const auto removed = RemoveAppWideSettings(mixed, Path());
	CHECK(removed.ok());
	CHECK(removed.changed);
	CHECK_EQ(removed.text, expected);
	CHECK(Parse(removed.text).ok());
	CHECK_EQ(Parse(removed.text).settings.version, 2);
	const auto again = RemoveAppWideSettings(removed.text, Path());
	CHECK(again.ok());
	CHECK(!again.changed);
	CHECK_EQ(again.text, removed.text);
	const auto mixedCrlf = QString(mixed).replace(u"\n"_q, u"\r\n"_q);
	const auto removedCrlf = RemoveAppWideSettings(mixedCrlf, Path());
	CHECK(removedCrlf.ok());
	CHECK_EQ(removedCrlf.text, QString(expected).replace(u"\n"_q, u"\r\n"_q));
	CHECK_EQ(RemoveAppWideSettings(u"[peek]\nauto_off = '2m'\n"_q, Path()).text,
		u"version = 2\n"_q);
	CHECK_EQ(RemoveAppWideSettings(QString(), Path()).text, u"version = 2\n"_q);
	CHECK_EQ(RemoveAppWideSettings(u"# retained\n[unknown]\nx = 3"_q, Path()).text,
		u"version = 2\n# retained\n[unknown]\nx = 3"_q);
	CHECK_EQ(RemoveAppWideSettings(u"peek = { auto_off = '2m' }\n[unknown]\nx = 3\n"_q, Path()).text,
		u"version = 2\n[unknown]\nx = 3\n"_q);
	CHECK_EQ(RemoveAppWideSettings(u"[presets.work]\n"
		"list_order = [{list = 'work', show = 'show'}]\n"
		"folders = [{name = 'Groups'}]\n"
		"[[presets.work.views]]\nname = 'view'\n"
		"lists = [{list = 'work'}]\n[unknown]\nkeep = nan\n"_q, Path()).text,
		u"version = 2\n[unknown]\nkeep = nan\n"_q);
	for (const auto text : {
			u"peek.auto_off = '2m'\n"_q,
			u"last_seen = { trade_p = false, trade_remember = '1h' }\n"_q,
			u"lists = { work = { members = [1], title = 'Work' } }\n"_q,
			u"[[lists.work]]\nmembers = [1]\ntitle = 'Work'\n"_q,
			u"version = 3\n[peek]\nauto_off = '2m'\n"_q,
			u"version = '1'\n"_q,
			u"version = 0\n"_q,
			u"[peek\n"_q }) {
		const auto refused = RemoveAppWideSettings(text, Path());
		CHECK(!refused.ok());
		CHECK(!refused.changed);
		CHECK_EQ(refused.text, text);
	}
	CHECK_EQ(Parse(QString()).settings.version, 1);
	CHECK_EQ(kSettingsVersion, 1);
}

void TestStructuredScopeExceptionRefusal() {
	using namespace Purple;
	struct ExceptionCase {
		QString table;
		QString key;
		SettingScope scope = SettingScope::Unknown;
	};
	const auto cases = std::vector<ExceptionCase>{
		{ u"lists.work"_q, u"members"_q, SettingScope::PerAccount },
		{ u"lists.\"work.one\""_q, u"members"_q, SettingScope::PerAccount },
		{ u"last_seen"_q, u"trade_remember"_q, SettingScope::AppWide },
		{ u"last_seen"_q, u"trade_cooldown"_q, SettingScope::AppWide },
		{ u"playlists"_q, u"menu_item_p"_q, SettingScope::AppWide },
		{ u"playlists"_q, u"keep_downloaded_p"_q, SettingScope::AppWide },
	};
	for (const auto &item : cases) {
		const auto path = SettingsTablePath(item.table);
		CHECK(path.has_value());
		if (!path) {
			continue;
		}
		CHECK(SettingsScopeOverride(*path, item.key) == item.scope);
		CHECK(SettingsScope(*path, item.key) == item.scope);
		const auto header = u"[%1]\n"_q.arg(item.table);
		const auto child = item.table + '.' + item.key;
		const auto shapes = std::vector<QString>{
			u"[%1]\nvalue = 7\n"_q.arg(child),
			u"[%1]\n"_q.arg(child),
			u"[[%1]]\nvalue = 7\n[[%1]]\nvalue = 8\n"_q.arg(child),
			header + item.key + u" = { value = 7 }\n"_q,
			header + item.key + u" = { nested = { value = 7 } }\n"_q,
			header + item.key + u" = [{ value = 7 }, { value = 8 }]\n"_q,
			header + item.key + u" = [7, { value = 8 }]\n"_q,
			header + item.key + u" = [[7]]\n"_q,
			header + item.key + u" = [[{ value = 7 }]]\n"_q,
			header + item.key + u" = [[], 7]\n"_q,
		};
		for (const auto &shape : shapes) {
			for (const auto crlf : { false, true }) {
				auto text = u"# outside\nversion = 1 # original\n[peek]\nauto_off = '2m'\n"_q
					+ shape + u"[unknown]\npreserved = { value = 9 } # exact\n"_q;
				if (crlf) {
					text.replace(u"\n"_q, u"\r\n"_q);
				}
				CHECK(ParseSettings(text, Path()).error.isEmpty());
				const auto refused = RemoveAppWideSettings(text, Path());
				CHECK(!refused.ok());
				CHECK(!refused.error.isEmpty());
				CHECK(!refused.changed);
				CHECK_EQ(refused.text, text);
			}
		}
		const auto dotted = u"version = 1\n"_q + child
			+ u".value = 7\n[peek]\nauto_off = '2m'\n"_q;
		CHECK(ParseSettings(dotted, Path()).error.isEmpty());
		const auto refusedDotted = RemoveAppWideSettings(dotted, Path());
		CHECK(!refusedDotted.ok());
		CHECK(!refusedDotted.changed);
		CHECK_EQ(refusedDotted.text, dotted);
		for (const auto &value : { u"false"_q, u"7"_q, u"[1, 2]"_q, u"[]"_q }) {
			const auto assignment = item.key + u" = "_q + value + '\n';
			const auto outside = u"[unknown]\nvalue = { nested = [1, 2] } # exact\n"_q;
			const auto text = u"version = 1\n"_q + header + assignment + outside;
			CHECK(ParseSettings(text, Path()).error.isEmpty());
			const auto removed = RemoveAppWideSettings(text, Path());
			CHECK(removed.ok());
			CHECK(removed.changed);
			CHECK_EQ(removed.text, u"version = 2\n"_q + header
				+ (item.scope == SettingScope::PerAccount ? assignment : QString()) + outside);
		}
	}
	for (const auto &text : {
			u"version = 1\nlists = { work = { members = { value = 7 } } }\n"_q,
			u"version = 1\nlists = { work = { members = [7, { value = 8 }] } }\n"_q,
			u"version = 1\nlast_seen = { trade_remember = { value = 7 } }\n"_q,
			u"version = 1\nplaylists = { menu_item_p = [[7]] }\n"_q,
			u"version = 1\n[[lists.work]]\nmembers = { value = 7 }\n"_q }) {
		CHECK(ParseSettings(text, Path()).error.isEmpty());
		const auto refused = RemoveAppWideSettings(text, Path());
		CHECK(!refused.ok());
		CHECK(!refused.changed);
		CHECK_EQ(refused.text, text);
	}
	CHECK(!SettingsScopeOverride({}, u"members"_q));
	CHECK(!SettingsScopeOverride({ u"unknown"_q }, u"members"_q));
	CHECK(!SettingsScopeOverride({ u"lists.work"_q }, u"members"_q));
	CHECK(!SettingsScopeOverride({ u"lists"_q, u"work"_q, u"future"_q }, u"members"_q));
	const auto unknown = u"[unknown.members]\nvalue = 7\n"
		"[\"lists.work\"]\nmembers = { value = 8 }\n"
		"[notifications.unknown]\ntrade_remember = [[7]]\n"_q;
	const auto text = u"version = 1\n[peek]\nauto_off = '2m'\n"_q + unknown;
	const auto removed = RemoveAppWideSettings(text, Path());
	CHECK(removed.ok());
	CHECK_EQ(removed.text, u"version = 2\n"_q + unknown);
}

void TestVersionAwareLayerSettings() {
	using namespace Purple;
	Begin("version-aware account layering");
	const auto globalPath = u"global/settings.toml"_q;
	const auto accountPath = u"account/settings.toml"_q;
	CHECK_EQ(kDefaultSettingsVersion, 1);
	CHECK_EQ(kSettingsVersion, 1);
	CHECK_EQ(kHighestSettingsVersion, 2);
	CHECK_EQ(Settings().version, 1);
	CHECK_EQ(ParseSettings(QString(), accountPath).settings.version, 1);
	for (const auto version : { 1, 2 }) {
		const auto parsed = ParseSettings(u"version = %1\n"_q.arg(version), accountPath);
		CHECK(parsed.ok());
		CHECK(parsed.warnings.empty());
		CHECK_EQ(parsed.settings.version, version);
	}
	CHECK(WarnsAbout(ParseSettings(u"version = 3\n"_q, accountPath), u"version 3"_q));
	auto record = ConfigRecordBuildInput();
	record.space = *FormatSyncSpaceId(QByteArray(16, 's'));
	record.install = *FormatSyncInstallId(QByteArray(16, 'i'));
	record.device = u"fixture"_q;
	record.platform = u"core"_q;
	record.app = u"Purple"_q;
	record.seq = 1;
	for (const auto version : { 0, 1, 2 }) {
		record.text = version ? QString(u"version = %1\n"_q.arg(version)).toUtf8()
			: QByteArray("[last_seen]\ntrade_p = false\n");
		const auto built = BuildConfigRecord(record);
		CHECK(bool(built));
		const auto inspected = InspectConfigPayload(ParseSyncEnvelope(built.canonical));
		CHECK(inspected.status == ConfigPayloadStatus::Valid);
		CHECK_EQ(inspected.schema, version ? version : 1);
	}
	record.text = "version = 3\n";
	CHECK(BuildConfigRecord(record).status == ConfigRecordBuildStatus::NewerSchema);
	const auto global = uR"(version = 2
[notifications]
preview_always = ['private:1', 'group:2']
[last_seen]
reasons_p = true
trade_p = true
trade_hold = '7s'
trade_remember = '2h'
trade_cooldown = '3m'
[premium]
enabled_p = false
[sync]
send_after_save_p = true
[lists.z]
title = 'Global Z'
kinds = ['channels']
members = [10, 11]
[lists.a]
members = [20]
[lists."work.one"]
members = [30]
[list_sets.z]
list_order = [{ list = 'z' }]
[list_sets.a]
list_order = [{ list = 'a' }]
[folder_sets.z]
folders = [{ name = 'Z' }]
[folder_sets.a]
folders = [{ name = 'A' }]
[presets.z]
list_order = ['*z', '*a', { list = 'work.one' }]
folders = ['*z', '*a']
[presets.a]
list_order = [{ list = 'a' }]
)"_q;
	const auto account = uR"(version = 1
[notifications]
preview_always = []
[last_seen]
trade_p = false
trade_remember = '1s'
[premium]
enabled_p = true
[lists.z]
title = 'Own inactive title'
kinds = ['private']
members = []
[lists."work.one"]
members = [99]
[lists.missing]
members = [88]
[unknown]
future = { nested = [1, 2] }
)"_q;
	const auto beforeGlobal = global;
	const auto beforeAccount = account;
	const auto layered = LayerSettings(global, globalPath, account, accountPath);
	CHECK(layered.effective.ok());
	CHECK(layered.effective.warnings.empty());
	CHECK(layered.global.current.parsed.ok());
	CHECK(layered.account.current.parsed.ok());
	CHECK(layered.global.usable && layered.account.usable);
	CHECK_EQ(layered.global.current.path, globalPath);
	CHECK_EQ(layered.account.current.path, accountPath);
	CHECK_EQ(layered.effective.settings.version, 1);
	CHECK(layered.effective.settings.notifications.previewAlways.empty());
	CHECK(!layered.effective.settings.notifications.magicBots);
	CHECK(!layered.effective.settings.lastSeen.trade);
	CHECK(layered.effective.settings.lastSeen.reasons);
	CHECK_EQ(layered.effective.settings.lastSeen.tradeHoldSeconds, 7);
	CHECK_EQ(layered.effective.settings.lastSeen.tradeRememberSeconds, 7200);
	CHECK_EQ(layered.effective.settings.lastSeen.tradeCooldownSeconds, 180);
	CHECK(!layered.effective.settings.premium.enabled);
	CHECK(!layered.effective.settings.sync.sendAfterSave);
	CHECK_EQ(ListNames(layered.effective.settings).join(','), u"z,a,work.one"_q);
	const auto z = layered.effective.settings.list(u"z"_q);
	const auto a = layered.effective.settings.list(u"a"_q);
	const auto quoted = layered.effective.settings.list(u"work.one"_q);
	CHECK(z && a && quoted);
	if (z && a && quoted) {
		CHECK(z->members.empty());
		CHECK_EQ(z->title, u"Global Z"_q);
		CHECK((z->kinds == std::vector<ChatKind>{ ChatKind::Channel }));
		CHECK((a->members == std::vector<PeerIdValue>{ 20 }));
		CHECK((quoted->members == std::vector<PeerIdValue>{ 99 }));
	}
	CHECK(!layered.effective.settings.list(u"missing"_q));
	CHECK_EQ(layered.effective.settings.presets.size(), size_t(2));
	if (layered.effective.settings.presets.size() == 2) {
		CHECK_EQ(layered.effective.settings.presets[0].name, u"z"_q);
		CHECK_EQ(layered.effective.settings.presets[1].name, u"a"_q);
		const auto &preset = layered.effective.settings.presets[0];
		CHECK_EQ(preset.listOrder.size(), size_t(3));
		if (preset.listOrder.size() == 3) {
			CHECK_EQ(preset.listOrder[0].list, u"z"_q);
			CHECK_EQ(preset.listOrder[1].list, u"a"_q);
			CHECK_EQ(preset.listOrder[2].list, u"work.one"_q);
		}
		CHECK_EQ(preset.folders.size(), size_t(2));
		if (preset.folders.size() == 2) {
			CHECK_EQ(preset.folders[0].name, u"Z"_q);
			CHECK_EQ(preset.folders[1].name, u"A"_q);
		}
	}
	const auto resolved = Resolve(layered.effective.settings, u"z"_q);
	CHECK(resolved.has_value());
	if (resolved) {
		const auto byKind = MatchList(layered.effective.settings, *resolved, 777, ChatKind::Channel);
		CHECK(byKind && byKind->list == u"z"_q);
		CHECK(!MatchList(layered.effective.settings, *resolved, 10, ChatKind::Private));
	}
	CHECK(std::any_of(layered.inactive.begin(), layered.inactive.end(), [&](const auto &fact) {
		return fact.reason == SettingsInactiveReason::UndefinedGlobalList
			&& fact.source.key == u"members"_q && fact.source.path == accountPath;
	}));
	CHECK(std::any_of(layered.inactive.begin(), layered.inactive.end(), [&](const auto &fact) {
		return fact.reason == SettingsInactiveReason::AppWide
			&& fact.source.key == u"trade_remember"_q && fact.source.path == accountPath;
	}));
	CHECK(std::any_of(layered.applied.begin(), layered.applied.end(), [&](const auto &source) {
		return source.key == u"preview_always"_q && source.path == accountPath
			&& source.line == 3 && source.column > 0;
	}));
	CHECK_EQ(global, beforeGlobal);
	CHECK_EQ(account, beforeAccount);
	CHECK(layered.effective.readRoots == ParseSettings(global, globalPath).readRoots);
	auto follow = SettingsLayerOptions();
	follow.followListMembers = true;
	const auto followed = LayerSettings(global, globalPath, account, accountPath, follow);
	const auto followedZ = followed.effective.settings.list(u"z"_q);
	CHECK(followedZ);
	if (followedZ) {
		CHECK((followedZ->members == std::vector<PeerIdValue>{ 10, 11 }));
	}
	CHECK(!followed.effective.settings.lastSeen.trade);
	CHECK(followed.effective.settings.notifications.previewAlways.empty());
	CHECK(std::count_if(followed.inactive.begin(), followed.inactive.end(), [](const auto &fact) {
		return fact.reason == SettingsInactiveReason::FollowListMembers;
	}) == 3);
	const auto other = LayerSettings(global, globalPath,
		u"[lists.z]\nmembers = [55]\n[notifications]\npreview_always = ['private:9']\n"_q,
		u"other/settings.toml"_q);
	const auto otherZ = other.effective.settings.list(u"z"_q);
	CHECK(otherZ);
	if (otherZ) {
		CHECK((otherZ->members == std::vector<PeerIdValue>{ 55 }));
	}
	CHECK_EQ(other.effective.settings.notifications.previewAlways.size(), size_t(1));
	CHECK_EQ(layered.effective.settings.notifications.previewAlways.size(), size_t(0));
	for (const auto &own : { QString(), u"[last_seen]\ntrade_p = false\n"_q }) {
		const auto inherited = LayerSettings(global, globalPath, own, accountPath);
		CHECK_EQ(inherited.effective.settings.notifications.previewAlways.size(), size_t(2));
		CHECK(!inherited.effective.settings.sync.sendAfterSave);
		CHECK_EQ(inherited.effective.settings.version, 1);
		CHECK_EQ(inherited.effective.settings.lastSeen.trade, own.isEmpty());
	}
	const auto ownSync = LayerSettings(global, globalPath,
		u"version = 2\n[sync]\nsend_after_save_p = true\n"_q, accountPath);
	CHECK(ownSync.effective.settings.sync.sendAfterSave);
	CHECK_EQ(ownSync.effective.settings.version, 2);
	const auto bad = u"[last_seen\n"_q;
	auto fallback = SettingsLayerOptions();
	fallback.accountGood = SettingsLayerText{
		u"[last_seen]\ntrade_p = false\n"_q, u"account/settings.toml.good"_q };
	const auto good = LayerSettings(global, globalPath, bad, accountPath, fallback);
	CHECK(!good.account.current.parsed.ok());
	CHECK_EQ(good.account.current.path, accountPath);
	CHECK(good.account.usedGood && good.account.usable && good.account.good);
	CHECK(!good.effective.settings.lastSeen.trade);
	CHECK_EQ(good.effective.settings.notifications.previewAlways.size(), size_t(2));
	CHECK(!good.effective.settings.sync.sendAfterSave);
	CHECK(std::any_of(good.applied.begin(), good.applied.end(), [](const auto &source) {
		return source.key == u"trade_p"_q && source.path == u"account/settings.toml.good"_q
			&& source.line == 2;
	}));
	fallback.accountGood->text = u"[broken\n"_q;
	const auto badGood = LayerSettings(global, globalPath, bad, accountPath, fallback);
	CHECK(!badGood.account.usedGood && !badGood.account.usable);
	CHECK(badGood.account.good && !badGood.account.good->parsed.ok());
	CHECK(badGood.effective.settings.lastSeen.trade);
	CHECK_EQ(badGood.effective.settings.notifications.previewAlways.size(), size_t(2));
	const auto noGood = LayerSettings(global, globalPath, bad, accountPath);
	CHECK(!noGood.account.current.parsed.ok() && !noGood.account.good);
	CHECK(noGood.effective.settings.lastSeen.trade);
	fallback.accountGood->text = u"[last_seen]\ntrade_p = false\n"_q;
	const auto empty = LayerSettings(global, globalPath, QString(), accountPath, fallback);
	CHECK(empty.account.current.present && empty.account.usable && !empty.account.usedGood);
	CHECK(!empty.account.good);
	CHECK(empty.effective.settings.lastSeen.trade);
	fallback.accountPresent = false;
	const auto missing = LayerSettings(global, globalPath, bad, accountPath, fallback);
	CHECK(!missing.account.current.present && !missing.account.usable && !missing.account.usedGood);
	CHECK(missing.account.current.parsed.ok() && !missing.account.good);
	CHECK(missing.effective.settings.lastSeen.trade);
	fallback.accountPresent = true;
	fallback.globalGood = SettingsLayerText{ global, u"global/settings.toml.good"_q };
	const auto bothGood = LayerSettings(bad, globalPath, bad, accountPath, fallback);
	CHECK(bothGood.global.usedGood && bothGood.account.usedGood);
	CHECK_EQ(bothGood.global.current.path, globalPath);
	CHECK(bothGood.global.good.has_value());
	if (bothGood.global.good) {
		CHECK_EQ(bothGood.global.good->path, u"global/settings.toml.good"_q);
	}
	CHECK(!bothGood.effective.settings.lastSeen.trade);
	CHECK_EQ(ListNames(bothGood.effective.settings).join(','), u"z,a,work.one"_q);
	fallback.globalGood->text = bad;
	const auto neitherGood = LayerSettings(bad, globalPath, bad, accountPath, fallback);
	CHECK(!neitherGood.global.usable && neitherGood.account.usable);
	CHECK(neitherGood.effective.settings.lists.empty());
	CHECK(!neitherGood.effective.settings.lastSeen.trade);
	const auto diagnostics = LayerSettings(
		u"[last_seen]\ntrade_p = 'bad'\n"_q, globalPath,
		u"[premium]\nenabled_p = 'bad'\n[unknown]\nvalue = 7\n"_q, accountPath);
	CHECK(WarnsAbout(diagnostics.global.current.parsed, u"line 2"_q));
	CHECK(WarnsAbout(diagnostics.account.current.parsed, u"line 2"_q));
	CHECK_EQ(diagnostics.global.current.path, globalPath);
	CHECK_EQ(diagnostics.account.current.path, accountPath);
	CHECK(diagnostics.effective.warnings.empty());
	CHECK(diagnostics.inactive.size() == 1);
	const auto structured = LayerSettings(global, globalPath,
		u"[lists.z.members]\nvalue = 7\n[last_seen.trade_remember]\nvalue = 8\n"_q, accountPath);
	CHECK(structured.effective.ok());
	CHECK(!structured.account.current.parsed.warnings.empty());
	CHECK(std::any_of(structured.applied.begin(), structured.applied.end(), [](const auto &source) {
		return source.key == u"members"_q;
	}));
	CHECK(std::any_of(structured.inactive.begin(), structured.inactive.end(), [](const auto &fact) {
		return fact.source.key == u"trade_remember"_q
			&& fact.reason == SettingsInactiveReason::AppWide;
	}));
	for (const auto &own : { u"last_seen = 7\n"_q, u"last_seen = [7]\n"_q,
			u"[[last_seen]]\ntrade_p = false\n"_q }) {
		const auto result = LayerSettings(global, globalPath, own, accountPath);
		CHECK(!result.account.current.parsed.warnings.empty());
		CHECK(result.effective.settings.lastSeen.trade);
		CHECK_EQ(result.effective.settings.lastSeen.tradeRememberSeconds, 7200);
	}
	const auto invalidKeyType = LayerSettings(
		u"[last_seen]\ntrade_p = false\ntrade_remember = '2h'\n"_q, globalPath,
		u"[last_seen.trade_p]\nvalue = 7\n"_q, accountPath);
	CHECK(invalidKeyType.effective.settings.lastSeen.trade);
	CHECK_EQ(invalidKeyType.effective.settings.lastSeen.tradeRememberSeconds, 7200);
	CHECK(!invalidKeyType.account.current.parsed.warnings.empty());
	fallback.accountGood->text = QString();
	const auto emptyGood = LayerSettings(global, globalPath, bad, accountPath, fallback);
	CHECK(emptyGood.account.usedGood && emptyGood.account.usable);
	CHECK(emptyGood.effective.settings.lastSeen.trade);
	CHECK_EQ(emptyGood.effective.settings.notifications.previewAlways.size(), size_t(2));
	for (const auto &base : { Example(), global }) {
		const auto parsed = ParseSettings(base, globalPath);
		const auto ordered = LayerSettings(base, globalPath, u"[last_seen]\ntrade_p = false\n"_q, accountPath);
		CHECK_EQ(ListNames(ordered.effective.settings).join(','), ListNames(parsed.settings).join(','));
		CHECK_EQ(ordered.effective.settings.presets.size(), parsed.settings.presets.size());
		for (auto i = size_t(0); i < std::min(parsed.settings.presets.size(),
				ordered.effective.settings.presets.size()); ++i) {
			const auto &expected = parsed.settings.presets[i];
			const auto &actual = ordered.effective.settings.presets[i];
			CHECK_EQ(actual.name, expected.name);
			CHECK(actual.listOrder == expected.listOrder);
			CHECK(actual.folders == expected.folders);
		}
	}
}


void TestAccountFilesAndStartupOwner() {
	using namespace Purple;
	Section = "AccountFiles and startup owner";
	const auto a = AccountKey{ 0, 101 };
	const auto b = AccountKey{ 0, 202 };
	const auto test = AccountKey{ 1, 101 };
	const auto ownerA = u"root_file_account = '0-101'\n"_q;
	const auto ownerB = u"root_file_account = '0-202'\n"_q;
	const auto localA = u"global_account = '1-101'\nroot_file_account = '0-101'\n"
		u"[account_work_mode]\n'0-202' = 'stock'\n"_q;
	const auto device = DeviceAccountFiles();
	CHECK(device.state == u"state.toml"_q);
	CHECK(device.localChoice == u"local.toml"_q);
	CHECK(device.ownerRecord == u"accounts/root.toml"_q);
	for (const auto layout : { AccountFileLayout::Desktop, AccountFileLayout::Android }) {
		const auto root = ResolveAccountFiles(a, a, layout);
		CHECK(root.has_value());
		CHECK(root->directory.isEmpty());
		CHECK(root->settings == u"settings.toml"_q);
		CHECK(root->good == u"settings.toml.good"_q);
		CHECK(root->backup == u"settings.toml.bak"_q);
		CHECK(root->importBackup == u"settings.toml.import.bak"_q);
		CHECK(root->syncDirectory == u"sync"_q);
		CHECK(root->syncStore == u"sync/state.json"_q);
		CHECK(root->history == (layout == AccountFileLayout::Desktop
			? u"sync/history"_q : u"sync-history"_q));
		CHECK(root->fingerprintFile == u"state.toml"_q);
		CHECK(root->fingerprintStorage == AccountFingerprintStorage::DeviceState);
		for (const auto account : { b, test }) {
			const auto files = ResolveAccountFiles(account, a, layout);
			const auto prefix = (account == b) ? u"accounts/0-202/"_q : u"accounts/1-101/"_q;
			CHECK(files.has_value());
			CHECK(files->directory == ((account == b) ? u"accounts/0-202"_q : u"accounts/1-101"_q));
			CHECK(files->settings == prefix + u"settings.toml"_q);
			CHECK(files->good == prefix + u"settings.toml.good"_q);
			CHECK(files->backup == prefix + u"settings.toml.bak"_q);
			CHECK(files->importBackup == prefix + u"settings.toml.import.bak"_q);
			CHECK(files->syncDirectory == prefix + u"sync"_q);
			CHECK(files->syncStore == prefix + u"sync/state.json"_q);
			CHECK(files->history == prefix + ((layout == AccountFileLayout::Desktop)
				? u"sync/history"_q : u"sync-history"_q));
			CHECK(files->fingerprintFile == prefix + u"send-state.toml"_q);
			CHECK(files->fingerprintStorage == AccountFingerprintStorage::AccountSendState);
		}
		const auto testRoot = ResolveAccountFiles(test, test, layout);
		CHECK(testRoot && testRoot->settings == u"settings.toml"_q);
		CHECK(!ResolveAccountFiles(a, std::nullopt, layout));
		for (const auto bad : { AccountKey{ -1, 101 }, AccountKey{ 2, 101 }, AccountKey{ 0, 0 }, AccountKey{ 1, -2 } }) {
			CHECK(!ResolveAccountFiles(bad, a, layout));
			CHECK(!ResolveAccountFiles(a, bad, layout));
		}
	}
	CHECK(!ResolveAccountFiles(a, a, static_cast<AccountFileLayout>(9)));
	const auto held = [&](const AccountOwnerStartupPlan &plan) {
		CHECK(plan.permissions.rootSettingsForAllAccounts);
		CHECK(!plan.permissions.loadAccountFiles);
		CHECK(!plan.permissions.settingsSync);
		CHECK(!plan.permissions.launchOffers);
		CHECK(!plan.permissions.messageImports);
		CHECK(!plan.permissions.automaticSend);
		CHECK(plan.permissions.manualSend);
		CHECK(plan.permissions.manualShare);
	};
	const auto ordered = [&](const AccountOwnerStartupPlan &plan, const AccountKey &owner) {
		CHECK(plan.status == AccountOwnerStartupStatus::PendingOwnerWrites);
		CHECK(!plan.startupOwner);
		CHECK(plan.pendingOwner == owner);
		CHECK(plan.writes.size() == 2);
		if (plan.writes.size() == 2) {
			CHECK(plan.writes[0].target == AccountOwnerWriteTarget::OwnerRecordCopy2);
			CHECK(plan.writes[0].relativePath == u"accounts/root.toml"_q);
			CHECK(plan.writes[1].target == AccountOwnerWriteTarget::LocalChoiceCopy1);
			CHECK(plan.writes[1].relativePath == u"local.toml"_q);
			CHECK(ParseOwnerRecord(plan.writes[0].text, u"fixture"_q).account == owner);
			const auto local = ParseLocalChoice(plan.writes[1].text, u"fixture"_q);
			CHECK(local.ok());
			CHECK(local.choice.rootFileAccount == owner);
			CHECK(local.choice.globalAccount == owner);
		}
		held(plan);
	};
	const auto snapshots = std::vector<OwnerFileSnapshot>{
		{ false, {} }, { true, {} }, { true, u"not toml ["_q },
		{ true, u"root_file_account = '0-001'"_q }, { true, ownerA }, { true, ownerB },
	};
	for (auto first = 0; first != int(snapshots.size()); ++first) {
		for (auto second = 0; second != int(snapshots.size()); ++second) {
			auto input = AccountOwnerStartupInput();
			input.localChoice = snapshots[first];
			input.ownerRecord = snapshots[second];
			const auto plan = PlanAccountOwnerStartup(input);
			if (first >= 4 || second >= 4) {
				const auto owner = ((second >= 4) ? second : first) == 4 ? a : b;
				CHECK(plan.status == AccountOwnerStartupStatus::Owned);
				CHECK(plan.startupOwner == owner);
				CHECK(!plan.pendingOwner);
				CHECK(plan.globalAccount == owner);
				CHECK(!plan.permissions.rootSettingsForAllAccounts);
				CHECK(plan.permissions.loadAccountFiles && plan.permissions.settingsSync);
				CHECK(plan.permissions.launchOffers && plan.permissions.messageImports);
				CHECK(plan.permissions.automaticSend);
				CHECK(plan.permissions.manualSend && plan.permissions.manualShare);
				const auto disagree = first >= 4 && second >= 4 && first != second;
				CHECK(plan.restoredHandEditedOwnerNotice == disagree);
				const auto writeCount = (second < 4 || first < 4 || disagree) ? 1 : 0;
				CHECK(plan.writes.size() == writeCount);
				if (writeCount) {
					const auto copy2 = second < 4;
					CHECK(plan.writes[0].target == (copy2 ? AccountOwnerWriteTarget::OwnerRecordCopy2
						: AccountOwnerWriteTarget::LocalChoiceCopy1));
					CHECK(ParseOwnerRecord(plan.writes[0].text, u"fixture"_q).account == owner);
				}
			} else {
				CHECK(!plan.startupOwner && !plan.pendingOwner);
				CHECK(plan.writes.empty());
				CHECK(plan.status == ((first || second) ? AccountOwnerStartupStatus::SingleFileError
					: AccountOwnerStartupStatus::WaitingForFirstSignIn));
				CHECK(plan.error.isEmpty() == !(first || second));
				held(plan);
			}
		}
	}
	auto input = AccountOwnerStartupInput();
	input.localChoice = { true, localA };
	input.ownerRecord = { true, ownerB };
	auto plan = PlanAccountOwnerStartup(input);
	CHECK(plan.startupOwner == b);
	CHECK(plan.globalAccount == test);
	CHECK(plan.restoredHandEditedOwnerNotice);
	CHECK(plan.localChoice.accountWorkMode.at(u"0-202"_q) == AccountWorkMode::Stock);
	const auto repaired = ParseLocalChoice(plan.writes[0].text, u"fixture"_q);
	CHECK(repaired.choice.globalAccount == test);
	CHECK(repaired.choice.rootFileAccount == b);
	CHECK(repaired.choice.accountWorkMode.at(u"0-202"_q) == AccountWorkMode::Stock);
	input.localChoice.text = plan.writes[0].text;
	plan = PlanAccountOwnerStartup(input);
	CHECK(!plan.restoredHandEditedOwnerNotice && plan.writes.empty());
	CHECK(plan.startupOwner == b && plan.globalAccount == test);
	input.chosenAccount = a;
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input = {};
	input.localChoice = { true, u"global_account='1-101'\nroot_file_account='bad'\n[account_work_mode]\n'0-202'='stock'"_q };
	input.ownerRecord = { true, ownerA };
	plan = PlanAccountOwnerStartup(input);
	CHECK(plan.startupOwner == a && plan.globalAccount == test);
	CHECK(plan.localChoice.accountWorkMode.at(u"0-202"_q) == AccountWorkMode::Stock);
	input = {};
	input.accountsDirectoryPresent = true;
	input.signedInAccounts = { { a, false, true } };
	plan = PlanAccountOwnerStartup(input);
	CHECK(plan.status == AccountOwnerStartupStatus::SingleFileError);
	CHECK(!plan.pendingOwner);
	held(plan);
	input.chosenAccount = a;
	ordered(PlanAccountOwnerStartup(input), a);
	input.signedInAccounts[0].hasAccountDirectory = true;
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input.signedInAccounts = { { b, false, false } };
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input = {};
	for (const auto account : { a, test }) {
		input.signedInAccounts = { { account, false, false } };
		ordered(PlanAccountOwnerStartup(input), account);
	}
	input.signedInAccounts = { { a, false, false }, { b, false, false }, { test, false, false } };
	plan = PlanAccountOwnerStartup(input);
	CHECK(plan.status == AccountOwnerStartupStatus::NeedsChoice);
	CHECK(plan.eligibleChoices.size() == 3);
	held(plan);
	input.signedInAccounts[2].rootBindingMatches = true;
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::NeedsChoice);
	input.signedInAccounts[2].rootBindingMatches = false;
	input.signedInAccounts[1].rootBindingMatches = true;
	ordered(PlanAccountOwnerStartup(input), b);
	input.signedInAccounts[0].rootBindingMatches = true;
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::NeedsChoice);
	input.chosenAccount = test;
	plan = PlanAccountOwnerStartup(input);
	ordered(plan, test);
	auto interrupted = AccountOwnerStartupInput();
	interrupted.ownerRecord = { true, plan.writes[0].text };
	interrupted.signedInAccounts = { { a, false, false } };
	const auto resumed = PlanAccountOwnerStartup(interrupted);
	CHECK(resumed.status == AccountOwnerStartupStatus::Owned);
	CHECK(resumed.startupOwner == test);
	CHECK(resumed.writes.size() == 1);
	CHECK(resumed.writes[0].target == AccountOwnerWriteTarget::LocalChoiceCopy1);
	interrupted.localChoice = { true, resumed.writes[0].text };
	const auto later = PlanAccountOwnerStartup(interrupted);
	CHECK(later.startupOwner == test && later.writes.empty());
	input = {};
	input.signedInAccounts = { { a, false, false }, { a, false, true } };
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input.signedInAccounts = { { AccountKey{ 2, 101 }, false, false } };
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input.signedInAccounts = { { a, true, false } };
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input = {};
	input.localChoice = { false, ownerA };
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input = {};
	input.ownerRecord = { false, ownerA };
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input = {};
	input.ownerRecord = { true, {} };
	input.signedInAccounts = { { a, false, true } };
	plan = PlanAccountOwnerStartup(input);
	CHECK(plan.status == AccountOwnerStartupStatus::SingleFileError);
	CHECK(!plan.pendingOwner && plan.writes.empty());
	held(plan);
	input.chosenAccount = b;
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
	input = {};
	input.chosenAccount = AccountKey{ 0, 0 };
	CHECK(PlanAccountOwnerStartup(input).status == AccountOwnerStartupStatus::InvalidInput);
}

void TestConfigChangeImpact() {
	Section = "config change impact";
	using namespace Purple;
	using Kind = ConfigImpactKind;
	using Use = ConfigImpactUse;
	using Status = ConfigImpactStatus;
	const auto findings = [](const ConfigChangeImpact &impact, Kind kind) {
		auto result = std::vector<const ConfigImpactFinding*>();
		for (const auto &finding : impact.findings) {
			if (finding.kind == kind) {
				result.push_back(&finding);
			}
		}
		return result;
	};
	const auto value = [&](const ConfigChangeImpact &impact,
			const QString &table, const QString &key) {
		for (const auto found : findings(impact, Kind::ValueChanged)) {
			if (found->change.table == table && found->change.key == key
				&& found->change.addressKind == ConfigChangeAddressKind::Key) {
				return found;
			}
		}
		return static_cast<const ConfigImpactFinding*>(nullptr);
	};
	auto input = ConfigImpactInput();
	input.current.text = "[last_seen]\nreasons_p = true\ntrade_remember = '1h'\n";
	input.proposed.text = "[last_seen]\nreasons_p = false\ntrade_remember = '2h'\n";
	auto impact = AnalyzeConfigChange(input);
	CHECK(impact.status == Status::Ready);
	CHECK(impact.summary.parsed);
	CHECK(!impact.dangerous);
	CHECK(findings(impact, Kind::ValueChanged).size() == 2);
	CHECK(value(impact, u"last_seen"_q, u"reasons_p"_q)->afterUse == Use::Used);
	CHECK(value(impact, u"last_seen"_q, u"trade_remember"_q)->afterUse == Use::Used);
	CHECK(*value(impact, u"last_seen"_q, u"reasons_p"_q)->change.beforeValue
		== u"true"_q);
	input.role = ConfigImpactFileRole::Layered;
	impact = AnalyzeConfigChange(input);
	CHECK(impact.status == Status::Ready);
	CHECK(value(impact, u"last_seen"_q, u"reasons_p"_q)->afterUse == Use::Used);
	CHECK(value(impact, u"last_seen"_q, u"trade_remember"_q)->afterUse
		== Use::AppWideElsewhere);
	CHECK(findings(impact, Kind::Pinned).empty());
	input.current.text = "version = 2\n";
	input.proposed.text = "version = 2\n[notifications]\npreview_always = []\n";
	input.global.text = "[notifications]\npreview_always = []\n";
	input.global.present = true;
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::Pinned).size() == 1);
	CHECK(!impact.dangerous);
	CHECK(findings(impact, Kind::Pinned).front()->beforeUse == Use::Absent);
	CHECK(findings(impact, Kind::Pinned).front()->afterUse == Use::Used);
	std::swap(input.current, input.proposed);
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::Unpinned).size() == 1);
	CHECK(!impact.dangerous);
	CHECK(!findings(impact, Kind::Unpinned).front()->change.afterValue);

	input.current.text = "version = 2\n";
	input.proposed.text = "version = 2\n[lists.\"w.仕事\"]\nmembers = [2]\n";
	input.global.text = "[lists.\"w.仕事\"]\nmembers = [1]\n";
	for (const auto mode : { AccountWorkMode::Own,
			AccountWorkMode::Follow, AccountWorkMode::Stock }) {
		input.workMode = mode;
		impact = AnalyzeConfigChange(input);
		const auto pinned = findings(impact, Kind::Pinned);
		CHECK(pinned.size() == 1);
		CHECK(pinned.front()->afterUse == (mode == AccountWorkMode::Own
			? Use::Used : mode == AccountWorkMode::Follow ? Use::Follow : Use::Stock));
		CHECK(findings(impact, Kind::ListLoss).empty());
	}
	input.workMode = AccountWorkMode::Own;
	input.global.text.clear();
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::Pinned).front()->afterUse == Use::UndefinedList);
	input.role = ConfigImpactFileRole::Global;
	input.workMode = AccountWorkMode::Follow;
	impact = AnalyzeConfigChange(input);
	CHECK(value(impact, u"lists.\"w.仕事\""_q, u"members"_q)->afterUse == Use::Used);
	CHECK(findings(impact, Kind::Pinned).empty());
	input.workMode = AccountWorkMode::Stock;
	impact = AnalyzeConfigChange(input);
	CHECK(value(impact, u"lists.\"w.仕事\""_q, u"members"_q)->afterUse == Use::Stock);
	input.accounts = { { u"B"_q, { {}, false }, AccountWorkMode::Own } };
	impact = AnalyzeConfigChange(input);
	CHECK(value(impact, u"lists.\"w.仕事\""_q, u"members"_q)->afterUse == Use::Used);
	input.accounts[0].file = { input.proposed.text, true };
	impact = AnalyzeConfigChange(input);
	CHECK(value(impact, u"lists.\"w.仕事\""_q, u"members"_q)->afterUse == Use::Stock);
	input.accounts[0].workMode = AccountWorkMode::Follow;
	impact = AnalyzeConfigChange(input);
	CHECK(value(impact, u"lists.\"w.仕事\""_q, u"members"_q)->afterUse == Use::Used);
	input.accounts[0].workMode = AccountWorkMode::Stock;
	impact = AnalyzeConfigChange(input);
	CHECK(value(impact, u"lists.\"w.仕事\""_q, u"members"_q)->afterUse == Use::Stock);

	input = ConfigImpactInput();
	input.current.text = "[lists.work]\nmembers = [1, 2]\n";
	input.proposed.text = "[lists.work]\n";
	impact = AnalyzeConfigChange(input);
	CHECK(impact.dangerous);
	CHECK(findings(impact, Kind::DefinedListEmptied).size() == 1);
	CHECK(findings(impact, Kind::DefinedListEmptied).front()->beforeCount == 2);
	CHECK(findings(impact, Kind::DefinedListEmptied).front()->dangerous);
	CHECK(findings(impact, Kind::ListLoss).empty());
	input.role = ConfigImpactFileRole::Layered;
	input.global = { "[lists.work]\nmembers = [99]\n", true };
	impact = AnalyzeConfigChange(input);
	CHECK(impact.dangerous);
	CHECK(findings(impact, Kind::DefinedListEmptied).size() == 1);
	CHECK(findings(impact, Kind::Unpinned).size() == 1);
	input.current.text.prepend("version = 2\n");
	input.proposed.text = "version = 2\n";
	impact = AnalyzeConfigChange(input);
	CHECK(!impact.dangerous);
	CHECK(findings(impact, Kind::DefinedListEmptied).empty());
	CHECK(findings(impact, Kind::ListLoss).empty());
	CHECK(findings(impact, Kind::Unpinned).size() == 1);
	input.current.text = "version = 2\n[lists.work]\ntitle = 'Work'\nmembers = [1]\n";
	input.proposed.text = "version = 2\n[lists.work]\ntitle = 'Work'\nmembers = []\n";
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::DefinedListEmptied).size() == 1);
	CHECK(impact.dangerous);
	input.proposed.text += "kinds = ['groups']\n";
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::DefinedListEmptied).empty());
	CHECK(!impact.dangerous);
	input.current.text = "[lists.work]\nkinds = ['groups']\n";
	input.proposed.text = "[lists.work]\nkinds = []\n";
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::DefinedListEmptied).size() == 1);

	input = ConfigImpactInput();
	input.current.text = "[lists.work]\nmembers = [1]\n";
	input.proposed.text = "[lists.job]\nmembers = [1]\n";
	const auto accountBytes = QByteArray("version = 2\n# B's text\n[lists.work]\nmembers = [2, 3]\n[future]\nkeep = 'exact'\n");
	input.accounts = {
		{ u"B"_q, { accountBytes, true }, AccountWorkMode::Own },
		{ u"C"_q, { "version = 2\n[lists.work]\nmembers = [4]\n", true },
			AccountWorkMode::Follow },
	};
	impact = AnalyzeConfigChange(input);
	CHECK(impact.status == Status::Ready);
	CHECK(findings(impact, Kind::ListLoss).size() == 1);
	CHECK(findings(impact, Kind::StrandedMembers).size() == 2);
	const auto stranded = findings(impact, Kind::StrandedMembers);
	CHECK(stranded[0]->account == u"B"_q);
	CHECK(stranded[0]->beforeCount == 2);
	CHECK(stranded[0]->beforeUse == Use::Used);
	CHECK(stranded[0]->afterUse == Use::UndefinedList);
	CHECK(stranded[0]->change.beforeValue == stranded[0]->change.afterValue);
	CHECK(stranded[1]->beforeUse == Use::Follow);
	CHECK(stranded[1]->afterUse == Use::Follow);
	CHECK(input.accounts[0].file.text == accountBytes);
	CHECK(impact.proposedText == input.proposed.text);
	const auto edit = SetListMembers(QString::fromUtf8(input.current.text),
		u"A.toml"_q, u"work"_q, { 5 }, {});
	CHECK(edit.error.isEmpty());
	input.proposed.text = edit.text.toUtf8();
	impact = AnalyzeConfigChange(input);
	CHECK(impact.status == Status::Ready);
	CHECK(input.accounts[0].file.text == accountBytes);
	CHECK(findings(impact, Kind::StrandedMembers).empty());

	input = ConfigImpactInput();
	input.current.text = "[presets.work]\nlist_order = []\n[schedule]\noutside = 'normal'\n[[schedule.rulesets]]\nname = 'daily'\n[[schedule.rulesets.rules]]\nfrom = '09:00'\ntill = '10:00'\npreset = 'work'\n";
	input.proposed.text = "version = 2\n";
	impact = AnalyzeConfigChange(input);
	CHECK(impact.dangerous);
	CHECK(findings(impact, Kind::PresetLoss).size() == 1);
	CHECK(findings(impact, Kind::ScheduleLoss).size() == 1);
	CHECK(!findings(impact, Kind::AppWideLoss).empty());
	input.role = ConfigImpactFileRole::Layered;
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::PresetLoss).front()->beforeUse == Use::AppWideElsewhere);
	CHECK(impact.dangerous);
	input.current.text = "[schedule]\nrules = [{from='09:00', till='10:00', preset='work'}, {from='11:00', till='12:00', preset='work'}]\n";
	input.proposed.text = "[schedule]\nrules = [{from='11:00', till='12:00', preset='work'}]\n";
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::ScheduleLoss).size() == 1);
	CHECK(impact.dangerous);
	input.proposed.text = "[schedule]\nrules = [{from='11:00', till='12:00', preset='work'}, {from='09:00', till='10:00', preset='work'}]\n";
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::ScheduleLoss).empty());
	CHECK(!impact.dangerous);

	input = ConfigImpactInput();
	input.current.text = "# unknown bytes\n[future]\n\"\" = { x = 'hello' }\n";
	input.proposed.text = "# retained exactly\n[future]\nkeep = \"雪\" # spacing\n";
	impact = AnalyzeConfigChange(input);
	CHECK(impact.status == Status::Ready);
	CHECK(!impact.dangerous);
	CHECK(findings(impact, Kind::UnknownRemoval).size() == 1);
	CHECK(findings(impact, Kind::AppWideLoss).empty());
	CHECK(findings(impact, Kind::UnknownRemoval).front()->beforeUse == Use::Unknown);
	CHECK(impact.proposedText == input.proposed.text);
	input.current.text = "[premium]\nfuture_flag = true\n";
	input.proposed.text.clear();
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::AppWideLoss).size() == 1);
	CHECK(findings(impact, Kind::UnknownRemoval).empty());
	input.current.text = "[lists.work]\nmembers = [1]\n";
	input.proposed.text = "version = 2\n[lists.work]\nmembers = [1]\n";
	impact = AnalyzeConfigChange(input);
	CHECK(findings(impact, Kind::ListLoss).size() == 1);
	CHECK(impact.dangerous);
	CHECK(ParseSettings(QString::fromUtf8(input.current.text), {}).settings.version == 1);
	CHECK(kDefaultSettingsVersion == 1);
	CHECK(kHighestSettingsVersion == 2);

	input = ConfigImpactInput();
	input.current = { "not valid = [", false };
	input.proposed = { "# empty but present\n", true };
	impact = AnalyzeConfigChange(input);
	CHECK(impact.status == Status::Ready);
	CHECK(impact.findings.empty());
	input.current.present = true;
	CHECK(AnalyzeConfigChange(input).status == Status::InvalidCurrent);
	input.current = { {}, false };
	input.proposed.text = "bad = [";
	CHECK(AnalyzeConfigChange(input).status == Status::InvalidProposed);
	input.proposed = { "version = 3", true };
	CHECK(AnalyzeConfigChange(input).status == Status::NewerSchema);
	input.proposed = { {}, true };
	input.role = ConfigImpactFileRole::Layered;
	input.global = { "bad = [", true };
	CHECK(AnalyzeConfigChange(input).status == Status::InvalidGlobal);
	input.global.present = false;
	CHECK(AnalyzeConfigChange(input).status == Status::Ready);
	input.role = ConfigImpactFileRole::Global;
	input.accounts = { { u"B"_q, { "bad = [", true } } };
	CHECK(AnalyzeConfigChange(input).status == Status::InvalidAccount);
	input.accounts[0].file = { "version = 3", true };
	CHECK(AnalyzeConfigChange(input).status == Status::NewerSchema);
	input.accounts[0].file = { {}, false };
	CHECK(AnalyzeConfigChange(input).status == Status::Ready);
	input.accounts.push_back(input.accounts.front());
	CHECK(AnalyzeConfigChange(input).status == Status::InvalidContext);
	input.accounts.clear();
	input.workMode = static_cast<AccountWorkMode>(99);
	CHECK(AnalyzeConfigChange(input).status == Status::InvalidContext);
	input = ConfigImpactInput();
	input.current.text = "[last_seen]\nreasons_p=true\n";
	input.proposed.text = "# cosmetic\n[last_seen]\nreasons_p = true # same\n";
	impact = AnalyzeConfigChange(input);
	CHECK(impact.status == Status::Ready);
	CHECK(impact.findings.empty());
	CHECK(!impact.dangerous);
}

void TestConfigImpactReviewFixes() {
	Section = "config impact review fixes";
	using namespace Purple;
	const auto checkNewer = [](const ConfigImpactInput &input) {
		const auto impact = AnalyzeConfigChange(input);
		CHECK(impact.status == ConfigImpactStatus::NewerSchema);
		CHECK(impact.findings.empty());
		CHECK(!impact.summary.parsed);
	};
	for (const auto &version : { QByteArray("3"), QByteArray("2147483647"),
			QByteArray("2147483648"), QByteArray("9223372036854775807") }) {
		const auto text = QByteArray("version=") + version + '\n';
		auto input = ConfigImpactInput();
		input.proposed.text = text;
		checkNewer(input);
		input = ConfigImpactInput();
		input.current.text = text;
		checkNewer(input);
		input = ConfigImpactInput();
		input.role = ConfigImpactFileRole::Layered;
		input.global = { text, true };
		checkNewer(input);
		input = ConfigImpactInput();
		input.accounts = { { u"B"_q, { text, true }, AccountWorkMode::Own } };
		checkNewer(input);
		CHECK(AnalyzeConfigChange(input).account == u"B"_q);
		input.accounts[0].file.present = false;
		CHECK(AnalyzeConfigChange(input).status == ConfigImpactStatus::Ready);
	}
	for (const auto &text : { QByteArray(), QByteArray("version='invalid'\n"),
			QByteArray("version=0\n"), QByteArray("version=-1\n"),
			QByteArray("version=-2147483649\n"), QByteArray("version=1.5\n"),
			QByteArray("version=[]\n"), QByteArray("version={ schema=3 }\n") }) {
		auto input = ConfigImpactInput();
		input.proposed.text = text;
		CHECK(AnalyzeConfigChange(input).status == ConfigImpactStatus::Ready);
		CHECK(ParseSettings(QString::fromUtf8(text), {}).settings.version == 1);
		input.current = input.proposed;
		CHECK(AnalyzeConfigChange(input).status == ConfigImpactStatus::Ready);
		input.role = ConfigImpactFileRole::Layered;
		input.global = input.proposed;
		CHECK(AnalyzeConfigChange(input).status == ConfigImpactStatus::Ready);
		input.role = ConfigImpactFileRole::Global;
		input.accounts = { { u"B"_q, input.proposed, AccountWorkMode::Own } };
		CHECK(AnalyzeConfigChange(input).status == ConfigImpactStatus::Ready);
	}
	CHECK(kDefaultSettingsVersion == 1);
	CHECK(kHighestSettingsVersion == 2);
	CHECK(ParseSettings(u"version=2147483648\n"_q, {}).settings.version == 1);

	auto input = ConfigImpactInput();
	input.current.text = "[schedule]\n[[schedule.rulesets]]\nname='daily'\nrules=[{from='09:00',till='10:00',preset='work'},{from='11:00',till='12:00',preset='work'}]\n[presets.work]\nlist_order=[]\n";
	input.proposed.text = "[schedule]\n[[schedule.rulesets]]\nname='daily'\nrules=[{from='11:00',till='12:00',preset='work'},{from='09:00',till='10:00',preset='work'}]\n[presets.work]\nlist_order=[]\n";
	const auto hasScheduleLoss = [](const ConfigChangeImpact &impact) {
		return std::any_of(impact.findings.begin(), impact.findings.end(),
			[](const ConfigImpactFinding &finding) {
				return finding.kind == ConfigImpactKind::ScheduleLoss;
			});
	};
	auto impact = AnalyzeConfigChange(input);
	CHECK(impact.status == ConfigImpactStatus::Ready);
	CHECK(!hasScheduleLoss(impact));
	CHECK(!impact.dangerous);
	const auto oldSettings = ParseSettings(QString::fromUtf8(input.current.text), {}).settings;
	const auto newSettings = ParseSettings(QString::fromUtf8(input.proposed.text), {}).settings;
	auto unequalTargets = 0;
	for (auto day = 0; day != 7; ++day) {
		for (auto minute = 0; minute != 1440; ++minute) {
			const auto at = QDateTime(QDate(2026, 10, 19).addDays(day),
				QTime(minute / 60, minute % 60));
			unequalTargets += ScheduleTarget(oldSettings.schedule, at)
				!= ScheduleTarget(newSettings.schedule, at);
		}
	}
	CHECK(unequalTargets == 0);
	const auto reversed = input.proposed.text;
	input.proposed.text = input.current.text;
	input.proposed.text.replace(
		",{from='11:00',till='12:00',preset='work'}", "");
	impact = AnalyzeConfigChange(input);
	CHECK(hasScheduleLoss(impact));
	CHECK(impact.dangerous);
	input.proposed.text = reversed;
	input.proposed.text.replace("till='12:00'", "till='13:00'");
	impact = AnalyzeConfigChange(input);
	CHECK(hasScheduleLoss(impact));
	CHECK(impact.dangerous);
	input.proposed.text = reversed;
	input.proposed.text.replace("name='daily'", "name='renamed'");
	impact = AnalyzeConfigChange(input);
	CHECK(hasScheduleLoss(impact));
	CHECK(impact.dangerous);
	input.proposed.text = reversed;
	input.current.text.replace("name='daily'", "name='daily'\nextra=[1,2]");
	input.proposed.text.replace("name='daily'", "name='daily'\nextra=[2,1]");
	impact = AnalyzeConfigChange(input);
	CHECK(hasScheduleLoss(impact));
	CHECK(impact.dangerous);
	input.proposed.text.replace("extra=[2,1]", "extra=[1,2]");
	impact = AnalyzeConfigChange(input);
	CHECK(!hasScheduleLoss(impact));
	CHECK(!impact.dangerous);
}

void TestArchiveV2PolicyAndReduction() {
	using namespace Purple;
	using namespace Purple::ArchiveV2;
	Begin("archive v2 policy, account layers and event reduction");
	const auto defaults = ParseSettings({}, u"archive-fixture.toml"_q).settings.archive;
	CHECK(defaults.valid);
	CHECK(defaults.daysFor(ChatClass::Unknown) == 90);
	CHECK(defaults.totalMiB == 512 && defaults.timedMiB == 256 && defaults.ordinaryFileMiB == 16);
	CHECK(defaults.timedFor(ChatClass::Direct).download == TimedDownload::OnOpen);
	CHECK(defaults.timedFor(ChatClass::Direct).source == PolicySource::BuiltIn);

	const auto global = uR"toml(
[archive]
days = 91
total_mib = 16
timed_media_mib = 65536
ordinary_file_mib = 11
timed_download = "on_arrival"
[archive.days_by_class]
bot = 1
channel = 36500
[archive.timed_download_by_class]
bot = "off"
channel = "on_arrival"
[archive.chats."user:17"]
ordinary_on_arrival = true
timed_download = "off"
)toml"_q;
	const auto own = uR"toml(
[archive]
days = 10
timed_media_mib = 0
[archive.chats."user:17"]
timed_download = "on_arrival"
[archive.chats."chat:12"]
ordinary_on_arrival = true
)toml"_q;
	const auto first = LayerSettings(global, u"global.toml"_q, own, u"one.toml"_q, { .traceReads = true });
	const auto second = LayerSettings(global, u"global.toml"_q, {}, u"two.toml"_q, { .traceReads = true });
	const auto &policy = first.effective.settings.archive;
	CHECK(policy.valid && policy.totalMiB == 16 && policy.timedMiB == 65536 && policy.ordinaryFileMiB == 11);
	CHECK(policy.daysFor(ChatClass::Bot) == 1 && policy.daysFor(ChatClass::Channel) == 36500);
	CHECK(policy.daysFor(ChatClass::Direct) == 91);
	CHECK(!first.effective.traceIncomplete && !second.effective.traceIncomplete);
	CHECK(policy.timedFor(ChatClass::Bot, u"user:17"_q).source == PolicySource::Chat);
	CHECK(policy.timedFor(ChatClass::Bot, u"user:17"_q).download == TimedDownload::OnOpen);
	CHECK(policy.timedFor(ChatClass::Bot, u"user:18"_q).download == TimedDownload::Off);
	CHECK(policy.timedFor(ChatClass::Bot, u"user:18"_q).source == PolicySource::Class);
	CHECK(policy.timedFor(ChatClass::Unknown).source == PolicySource::Global);
	CHECK(!policy.chats.at(u"user:17"_q).ordinaryOnArrival);
	CHECK(policy.chats.at(u"chat:12"_q).ordinaryOnArrival);
	CHECK(second.effective.settings.archive.chats.empty());
	CHECK(first.global.current.parsed.settings.archive.chats.at(u"user:17"_q).ordinaryOnArrival);
	CHECK(WarnsAbout(first.global.current.parsed, u"requires the two-account receipt gate"_q));
	CHECK(WarnsAbout(first.account.current.parsed, u"using on_open"_q));
	CHECK(EffectiveSettingValue(first.effective.settings, {
		u"archive"_q, u"timed_download_by_class"_q, u"bot"_q }).toString() == u"off"_q);
	CHECK(SettingsScope(u"archive.chats.\"user:17\""_q, u"timed_download"_q) == SettingScope::PerAccount);
	CHECK(SettingsScope(u"archive.days_by_class"_q, u"channel"_q) == SettingScope::AppWide);
	const auto invalid = ParseSettings(uR"toml(
[archive]
days = 1.0
total_mib = 16
timed_media_mib = 65537
ordinary_file_mib = 17
[archive.chats."user:001"]
ordinary_on_arrival = 1
)toml"_q, u"invalid.toml"_q);
	CHECK(invalid.ok() && !invalid.settings.archive.valid);
	CHECK(invalid.settings.archive.chats.empty());
	CHECK(WarnsAbout(invalid, u"requires a whole number"_q));
	const auto timedOff = ParseSettings(u"[archive]\ntimed_media_mib = 0\n"_q, u"zero.toml"_q);
	CHECK(timedOff.settings.archive.valid && timedOff.settings.archive.timedMiB == 0);

	CHECK(Reduce({}, Observation::Baseline, "A", false, false, false) == Mutation::Append);
	CHECK(Reduce(Head{ MessageStatus::Live, "A" }, Observation::Baseline, "A", false, false, false)
		== Mutation::Ignore);
	CHECK(Reduce(Head{ MessageStatus::Live, "A" }, Observation::Baseline, "A", false, true, false)
		== Mutation::FillMissing);
	CHECK(Reduce({}, Observation::Edit, "B", false, false, true) == Mutation::AppendWithPreimage);
	CHECK(Reduce(Head{ MessageStatus::Live, "A" }, Observation::Edit, "B", false, false, false)
		== Mutation::Append);
	CHECK(Reduce(Head{ MessageStatus::Live, "B" }, Observation::Edit, "A", false, false, false)
		== Mutation::Append);
	CHECK(Reduce(Head{ MessageStatus::Live, "B" }, Observation::Edit, "A", true, false, false)
		== Mutation::Ignore);
	CHECK(Reduce(Head{ MessageStatus::Live, "A" }, Observation::Edit, "A", false, false, false)
		== Mutation::Ignore);
	CHECK(Reduce({}, Observation::Delete, {}, false, false, false) == Mutation::End);
	CHECK(Reduce(Head{ MessageStatus::Deleted, "A" }, Observation::Baseline, "B", false, true, false)
		== Mutation::Ignore);
	const auto dm = MessageIdentity{ { PeerTokenKind::User, 17 }, 5 };
	const auto channel = MessageIdentity{ { PeerTokenKind::Channel, 18 }, 5 };
	const auto group = MessageIdentity{ { PeerTokenKind::Chat, 19 }, 5 };
	CHECK(ResolveDelete(std::array{ dm, channel }, 5) == dm);
	CHECK(!ResolveDelete(std::array{ dm, channel, group }, 5));
	CHECK(!ResolveDelete(std::array{ dm, channel }, 6));
}

void TestArchiveV2MediaPolicy() {
	using namespace Purple;
	using namespace Purple::ArchiveV2;
	Begin("archive v2 timed whole-file gate runs before any request");
	auto policy = Policy();
	auto facts = MediaFacts{ .kind = MediaKind::Photo, .trigger = MediaTrigger::Arrival,
		.timed = true, .current = true, .complete = true, .reference = true, .size = 128 };
	CHECK(DecideMedia(policy, ChatClass::Bot, u"user:17"_q, facts).action == MediaAction::Describe);
	facts.trigger = MediaTrigger::ExplicitOpen;
	CHECK(DecideMedia(policy, ChatClass::Bot, u"user:17"_q, facts).action == MediaAction::Adopt);
	facts.trigger = MediaTrigger::WholeFileAvailable;
	CHECK(DecideMedia(policy, ChatClass::Bot, u"user:17"_q, facts).action == MediaAction::Describe);
	facts.admitted = true;
	CHECK(DecideMedia(policy, ChatClass::Bot, u"user:17"_q, facts).action == MediaAction::Adopt);
	policy.timed = TimedDownload::Off;
	CHECK(DecideMedia(policy, ChatClass::Bot, u"user:17"_q, facts).action == MediaAction::Describe);
	facts.current = false;
	CHECK(DecideMedia(policy, ChatClass::Bot, u"user:17"_q, facts).reason == MediaReason::ScopeRetired);
}

void TestPrivacyWorldClocks() {
	const auto config = Purple::ParseSettings(QStringLiteral(R"(
[privacy_screen]
world_clocks = [
  { zone = "Asia/Tehran", label = "Tehran" },
  { zone = "Not/AZone" },
  { zone = "Asia/Kathmandu" },
]
)"), {});
	CHECK(config.ok());
	CHECK(config.settings.worldClocks.size() == 2);
	if (config.settings.worldClocks.size() == 2) {
		CHECK(config.settings.worldClocks[0].label == QStringLiteral("Tehran"));
		CHECK(config.settings.worldClocks[1].zone == QStringLiteral("Asia/Kathmandu"));
	}
	CHECK(!config.warnings.empty());
}

void TestPrivacyWeatherTown() {
	const auto town = [](const QString &line) {
		return Purple::ParseSettings(u"[privacy_screen]\n"_q + line, {});
	};
	CHECK(!town({}).settings.weatherTown);
	const auto set = town(u"weather_town = \"  San   Jose, US \""_q);
	CHECK(set.warnings.empty());
	CHECK(set.settings.weatherTown == u"San Jose, US"_q);
	CHECK(set.settings.worldClocks.empty());
	const auto blank = town(u"weather_town = \"\""_q);
	CHECK(blank.settings.weatherTown == QString());
	const auto wrong = town(u"weather_town = 5"_q);
	CHECK(!wrong.settings.weatherTown);
	CHECK(!wrong.warnings.empty());
}

void TestLocalWeatherTown() {
	const auto parse = [](const QString &text) {
		return Purple::ParseLocalChoice(text, u"local.toml"_q);
	};
	const auto owner = u"root_file_account = \"0-42\"\n"_q;
	const auto none = parse(owner);
	CHECK(none.choice.weatherTown.isEmpty());
	CHECK(none.warnings.empty());
	const auto written = SerializeLocalChoice(none.choice);
	CHECK(written && !written->contains(u"weather_town"_q));
	const auto set = parse(owner
		+ u"[privacy_screen]\nweather_town = '  a \"b\\c  '\n"_q);
	CHECK(set.warnings.empty());
	CHECK(set.choice.weatherTown == u"a \"b\\c"_q);
	// Repairing the owner record rewrites the whole file, so it must survive.
	const auto kept = SerializeLocalChoice(set.choice);
	CHECK(kept.has_value());
	if (kept) {
		const auto again = parse(*kept);
		CHECK(again.ok() && again.warnings.empty());
		CHECK(again.choice.weatherTown == set.choice.weatherTown);
	}
	for (const auto &bad : { u"privacy_screen = 5\n"_q,
			u"[privacy_screen]\nweather_town = 5\n"_q }) {
		const auto wrong = parse(bad);
		CHECK(wrong.ok() && wrong.warnings.size() == 1);
		CHECK(wrong.choice.weatherTown.isEmpty());
	}
	CHECK(parse(u"[privacy_screen]\nother = 5\n"_q).warnings.empty());
}

int main() {
	TestSuggestionPins();
	TestPrivacyWorldClocks();
	TestPrivacyWeatherTown();
	TestLocalWeatherTown();
	TestSpliceBomAndEscapedListNames();
	TestSetListMembersAndComments();
	TestSetAccountWorkModeSplice();
	TestAccountFilesAndStartupOwner();
	TestVersionAwareLayerSettings();
	TestStructuredScopeExceptionRefusal();
	TestSettingsScopeAndRemoval();
	TestAccountIdentityAndLocalChoice();
	TestSyncStatus();
	TestSyncJson();
	TestSyncIdFormatting();
	TestTimeOrderedSyncSpaceIds();
	TestSyncEnvelope();
	TestSyncDirectory();
	TestSyncInventory();
	TestConfigPayload();
	TestConfigRecordBuilder();
	TestSyncLocalState();
	TestSyncPublishPlanner();
	TestSyncAccountBinding();
	TestOwnMessageLedger();
	TestIssuedRecordAdoption();
	TestConfigConfirmationTransition();
	TestSyncSimulation();
	TestConfigVersions();
	TestConfigClassification();
	TestConfigSyncPlanner();
	TestConfigAdoption();
	TestConfigChoice();
	TestConfigChoiceSettles();
	TestConfigOwnHead();
	TestConfigConvergence();
	TestConfigDiff();
	TestConfigChangeSummary();
	TestScopedConfigChangesAndFileFingerprints();
	TestConfigChangeImpact();
	TestConfigImpactReviewFixes();
	TestScopeDefinitionAndEmptyKeyRegressions();
	TestScopeVersionFallbackFacts();
	TestStructuredVersionFactCarrier();
	TestPersianKeyboardToEnglish();
	TestLists();
	TestKinds();
	TestPresets();
	TestListReferenceCase();
	TestPresetPolicies();
	TestSpread();
	TestFolderSelection();
	TestShowModes();
	TestViews();
	TestMembers();
	TestScheduleAndFocus();
	TestScalarParsers();
	TestPremiumStillParses();
	TestNotificationPreviews();
	TestVersion();
	TestBrokenFile();
	TestSpliceAdd();
	TestSpliceRemove();
	TestSpliceCanonicalises();
	TestSpliceMissingArray();
	TestSpliceStability();
	TestSpliceOddFormatting();
	TestSpliceCrlf();
	TestNameSanitising();
	TestSpliceAddList();
	TestSplicePresetPinned();
	TestSpliceViewPinned();
	TestSetTableBool();
	TestScheduleRuleIdentity();
	TestSpliceScheduleSet();
	TestSpliceScheduleAppend();
	TestSpliceScheduleRemove();
	TestSpliceRulesets();
	TestSpliceRulesetRules();
	TestBudgetIdentity();
	TestSpliceBudgetAppend();
	TestSpliceBudgetSet();
	TestSpliceBudgetRemove();
	TestSetTableBoolImplicitHeader();
	TestBooleanKeysAreStrict();
	TestSetTableString();
	TestStateRoundTrip();
	TestStateDefaults();
	TestStateQuoting();
	TestAutoSend();
	TestResolveBasics();
	TestResolveViewName();
	TestFallThrough();
	TestMatchPriority();
	TestViewMembership();
	TestMentionGate();
	TestPeek();
	TestPeekLengths();
	TestPeekControls();
	TestPeekReadyTimeout();
	TestPeekLocks();
	TestPeekState();
	TestAccountPeeks();
	TestNamedExplicitly();
	TestPresetHotkeys();
	TestOverrides();
	TestSuggestionsAndArchive();
	TestArchiveV2PolicyAndReduction();
	TestArchiveV2MediaPolicy();
	TestAddStoryButton();
	TestSyncAndRecommended();
	TestPlayback();
	TestCallSnapshotSettings();
	TestHintSettings();
	TestPlaybackSeekStep();
	TestFloatingRoundSize();
	TestCopyMarkdownStructure();
	TestTimePulse();
	TestRecording();
	TestReservedHotkeys();
	TestStories();
	TestRecent();
	TestHideScope();
	TestScheduleTarget();
	TestScheduleOutside();
	TestRulesets();
	TestActiveSchedule();
	TestDevices();
	TestSchedulePauseUntil();
	TestScheduleStep();
	TestScheduleStatus();
	TestFocusStep();
	TestResolvedCache();
	TestCacheFallbackKeepsLists();
	TestCacheSnapshotViewsAndMembers();
	TestCacheSnapshotFreshness();
	TestCacheListDefsRoundTrip();
	TestLastSeenKeys();
	TestLastSeenReasons();
	TestLastSeenTrades();
	TestTradeCooldownLeft();
	TestLastSeenNote();
	TestScreenTimeSettings();
	TestScreenTimeLog();
	TestScreenTimeSessions();
	TestScreenTimePeeks();
	TestScreenTimeTotals();
	TestScreenTimeBudgets();
	TestFormatSpan();
	TestNestedWindows();

	std::printf("%d checks, %d failures\n", Checks, Failures);
	return Failures ? 1 : 0;
}
