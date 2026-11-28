/*
purple-core - the Work Mode core shared by Purple Telegram apps.
https://github.com/NightMachinery/purple-core

Licensed under the GNU General Public License, version 2 or (at your
option) any later version.
*/
#include "purple/purple_state.h"
#include "purple/purple_local_choice.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QStringList>

#include <algorithm>

#define TOML_EXCEPTIONS 0
#include <toml.hpp>

namespace Purple {
namespace {

[[nodiscard]] QString Text(std::string_view value) {
	return QString::fromUtf8(value.data(), int(value.size()));
}

// Preset, folder and list names and list titles come from settings.toml,
// which the user writes, so they can hold quotes and backslashes even though
// they rarely will.
//
// Every other control character is escaped too, because TOML refuses one
// written raw in a basic string, and a state.toml that does not parse comes
// back as an empty state: Normal, with every hidden chat back in view. The
// user's file can only hold one escaped, but it can hold one.
[[nodiscard]] QString Quoted(const QString &value) {
	auto escaped = QString();
	escaped.reserve(value.size() + 2);
	for (const auto ch : value) {
		if (ch == '"' || ch == '\\') {
			escaped += '\\';
			escaped += ch;
		} else if (ch == '\n') {
			escaped += u"\\n"_q;
		} else if (ch == '\r') {
			escaped += u"\\r"_q;
		} else if (ch == '\t') {
			escaped += u"\\t"_q;
		} else if (ch.unicode() < 0x20 || ch.unicode() == 0x7f) {
			escaped += u"\\u%1"_q.arg(int(ch.unicode()), 4, 16, QChar('0'));
		} else {
			escaped += ch;
		}
	}
	return '"' + escaped + '"';
}

[[nodiscard]] QString Boolean(bool value) {
	return value ? u"true"_q : u"false"_q;
}

[[nodiscard]] QString ReadString(
		const toml::table &table,
		std::string_view key,
		const QString &fallback = QString()) {
	const auto node = table.get(key);
	if (!node) {
		return fallback;
	}
	const auto value = node->value<std::string_view>();
	return value ? Text(*value) : fallback;
}

[[nodiscard]] bool ReadBool(
		const toml::table &table,
		std::string_view key,
		bool fallback) {
	const auto node = table.get(key);
	return node ? node->value_or(fallback) : fallback;
}

[[nodiscard]] QString SerializeOverrides(
		const std::vector<Override> &overrides) {
	if (overrides.empty()) {
		return QString();
	}
	auto result = u"\noverrides = [\n"_q;
	for (const auto &entry : overrides) {
		result += u"  { peer = %1, kind = %2, "
			"started = %3, until = %4, preset = %5 },\n"_q
			.arg(QString::number(entry.peer))
			.arg(Quoted(OverrideKindName(entry.kind)))
			.arg(QString::number(entry.startedUnix))
			.arg(QString::number(entry.untilUnix))
			.arg(Quoted(entry.preset));
	}
	return result + u"]\n"_q;
}

[[nodiscard]] QString SerializeLists(const std::vector<ResolvedList> &lists) {
	auto result = u"lists = [\n"_q;
	for (const auto &list : lists) {
		// show is written only when the entry said something. Writing a
		// collapsed value would freeze the chat-kind default into the cache,
		// so a restored resolution would stop following it.
		auto fields = u"list = %1"_q.arg(Quoted(list.list));
		if (list.show) {
			fields += u", show = %1"_q.arg(Quoted(ShowModeName(*list.show)));
		}
		fields += u", notify = %1"_q.arg(Boolean(list.notify));
		if (list.stories) {
			fields += u", stories = %1"_q.arg(
				Quoted(StoryModeName(*list.stories)));
		}
		result += u"  { %1 },\n"_q.arg(fields);
	}
	return result + u"]\n"_q;
}

void ReadOptionalBool(
		const toml::table &table,
		std::string_view key,
		std::optional<bool> &into) {
	if (const auto node = table.get(key)) {
		if (const auto value = node->value<bool>()) {
			into = *value;
		}
	}
}

[[nodiscard]] std::vector<ResolvedList> ReadResolvedLists(
		const toml::table &table,
		std::string_view key) {
	auto result = std::vector<ResolvedList>();
	const auto node = table.get(key);
	const auto array = node ? node->as_array() : nullptr;
	if (!array) {
		return result;
	}
	for (auto &&element : *array) {
		const auto fields = element.as_table();
		if (!fields) {
			continue;
		}
		auto entry = ResolvedList();
		entry.list = ReadString(*fields, "list");
		if (entry.list.isEmpty()) {
			continue;
		}
		if (const auto show = fields->get("show")) {
			if (const auto text = show->value<std::string_view>()) {
				entry.show = ParseShowMode(Text(*text));
			}
		}
		entry.notify = ReadBool(*fields, "notify", true);
		if (const auto stories = fields->get("stories")) {
			if (const auto text = stories->value<std::string_view>()) {
				entry.stories = ParseStoryMode(Text(*text));
			}
		}
		result.push_back(std::move(entry));
	}
	return result;
}

[[nodiscard]] std::vector<Override> ReadOverrides(const toml::table &root) {
	auto result = std::vector<Override>();
	const auto node = root.get("overrides");
	const auto array = node ? node->as_array() : nullptr;
	if (!array) {
		return result;
	}
	for (auto &&element : *array) {
		const auto fields = element.as_table();
		if (!fields) {
			continue;
		}
		auto entry = Override();
		const auto peer = fields->get("peer");
		const auto until = fields->get("until");
		const auto kind = fields->get("kind");
		entry.peer = peer ? peer->value<int64>().value_or(0) : 0;
		entry.untilUnix = until ? until->value<int64>().value_or(0) : 0;
		const auto started = fields->get("started");
		entry.startedUnix = started ? started->value<int64>().value_or(0) : 0;
		const auto name = kind
			? kind->value<std::string_view>()
			: std::optional<std::string_view>();
		const auto parsed = name
			? ParseOverrideKind(Text(*name))
			: std::nullopt;
		if (!entry.peer || !entry.untilUnix || !parsed) {
			// Skipped rather than fought over, like every other reader here:
			// the file is ours and a line we cannot read is one lost decision.
			continue;
		}
		entry.kind = *parsed;
		entry.preset = ReadString(*fields, "preset");
		result.push_back(std::move(entry));
	}
	return result;
}

// How many trades are written out at most. RememberTrade already keeps one
// record per person, so this only ever bites for somebody who has traded with
// hundreds of people - and a state.toml is rewritten whole on every change,
// so an unbounded array here would be paid for on every write forever.
//
// The newest reads are the ones kept: they are the only ones a status line can
// still use.
constexpr auto kMaxLastSeenTrades = 200;

[[nodiscard]] QString SerializeLastSeenTrades(
		std::vector<LastSeenTrade> trades) {
	// Pruning on the way out rather than on the way in, because this is the
	// one place that sees the whole list at once and the one place where its
	// size costs anything.
	auto kept = std::vector<LastSeenTrade>();
	kept.reserve(trades.size());
	for (auto &trade : trades) {
		if (trade.peer && trade.readAtUnix) {
			kept.push_back(std::move(trade));
		}
	}
	if (kept.size() > kMaxLastSeenTrades) {
		std::stable_sort(kept.begin(), kept.end(), [](
				const LastSeenTrade &a,
				const LastSeenTrade &b) {
			return a.readAtUnix > b.readAtUnix;
		});
		kept.resize(kMaxLastSeenTrades);
	}
	auto result = QString();
	for (const auto &trade : kept) {
		// Its own table rather than an inline one in an array, because this is
		// the shape the file already uses for anything a person might read
		// back while wondering what the app thinks it knows.
		result += u"\n[[last_seen_trades]]\n"_q;
		result += u"peer = %1\n"_q.arg(QString::number(trade.peer));
		result += u"read_at = %1\n"_q.arg(QString::number(trade.readAtUnix));
		result += u"was_online = %1\n"_q
			.arg(QString::number(trade.wasOnlineUnix));
	}
	return result;
}

[[nodiscard]] std::vector<LastSeenTrade> ReadLastSeenTrades(
		const toml::table &root) {
	auto result = std::vector<LastSeenTrade>();
	const auto node = root.get("last_seen_trades");
	const auto array = node ? node->as_array() : nullptr;
	if (!array) {
		return result;
	}
	for (auto &&element : *array) {
		const auto fields = element.as_table();
		if (!fields) {
			continue;
		}
		auto trade = LastSeenTrade();
		if (const auto peer = fields->get("peer")) {
			trade.peer = peer->value<int64>().value_or(0);
		}
		if (const auto readAt = fields->get("read_at")) {
			trade.readAtUnix = readAt->value<int64>().value_or(0);
		}
		if (const auto online = fields->get("was_online")) {
			trade.wasOnlineUnix = online->value<int64>().value_or(0);
		}
		if (!trade.peer || !trade.readAtUnix) {
			// Skipped rather than fought over, like every other reader here.
			continue;
		}
		result.push_back(trade);
	}
	return result;
}

// The list snapshot, one table per list. Tables rather than inline ones for
// the reason the views use them: `members' can run long, and an inline table
// has to fit on one line.
//
// The title is written only when there is one, and members and kinds always,
// empty or not - an empty list is a real definition, the placeholder a user
// fills in from the chat menu, and it must restore as one.
[[nodiscard]] QString SerializeListDefs(const std::vector<List> &lists) {
	auto result = QString();
	for (const auto &list : lists) {
		result += u"\n[[resolved_cache.list_defs]]\n"_q;
		result += u"name = %1\n"_q.arg(Quoted(list.name));
		if (!list.title.isEmpty()) {
			result += u"title = %1\n"_q.arg(Quoted(list.title));
		}
		auto members = QStringList();
		for (const auto id : list.members) {
			members.push_back(QString::number(id));
		}
		result += u"members = [%1]\n"_q.arg(members.join(u", "_q));
		auto kinds = QStringList();
		for (const auto kind : list.kinds) {
			kinds.push_back(Quoted(ChatKindName(kind)));
		}
		result += u"kinds = [%1]\n"_q.arg(kinds.join(u", "_q));
	}
	return result;
}

// Absent in a file written before the snapshot existed, which reads as an
// empty one: the cache then restores names only, exactly as it always did.
// A table with no name is skipped, and so is a kind this build cannot spell,
// on the terms of every other reader here.
[[nodiscard]] std::vector<List> ReadListDefs(const toml::table &table) {
	auto result = std::vector<List>();
	const auto node = table.get("list_defs");
	const auto array = node ? node->as_array() : nullptr;
	if (!array) {
		return result;
	}
	for (auto &&element : *array) {
		const auto fields = element.as_table();
		if (!fields) {
			continue;
		}
		auto list = List();
		list.name = ReadString(*fields, "name");
		if (list.name.isEmpty()) {
			continue;
		}
		list.title = ReadString(*fields, "title");
		if (const auto members = fields->get("members")) {
			if (const auto ids = members->as_array()) {
				for (auto &&id : *ids) {
					if (const auto value = id.value<int64>()) {
						list.members.push_back(*value);
					}
				}
			}
		}
		if (const auto kinds = fields->get("kinds")) {
			if (const auto names = kinds->as_array()) {
				for (auto &&name : *names) {
					const auto text = name.value<std::string_view>();
					const auto kind = text
						? ParseChatKind(Text(*text))
						: std::nullopt;
					if (kind) {
						list.kinds.push_back(*kind);
					}
				}
			}
		}
		result.push_back(std::move(list));
	}
	return result;
}

[[nodiscard]] ResolvedCache ReadResolvedCache(const toml::table &root) {
	auto result = ResolvedCache();
	const auto node = root.get("resolved_cache");
	const auto table = node ? node->as_table() : nullptr;
	if (!table) {
		return result;
	}
	result.preset = ReadString(*table, "preset");
	if (result.preset.isEmpty()) {
		return result;
	}
	result.viewName = ReadString(*table, "view_name");
	if (result.viewName.isEmpty()) {
		result.viewName = DefaultViewName(result.preset);
	}
	result.hideEverywhere = ReadBool(*table, "hide_everywhere", false);
	result.hideArchive = ReadBool(*table, "hide_archive", true);
	result.hideAddStory = ReadBool(*table, "hide_add_story", true);
	if (const auto stories = table->get("stories")) {
		if (const auto text = stories->value<std::string_view>()) {
			// Falls back to Follow, which is also the default, so a file
			// written by an older build restores unchanged.
			result.stories = ParseStoryPolicy(Text(*text))
				.value_or(StoryPolicy::Follow);
		}
	}
	if (const auto pinned = table->get("pinned")) {
		if (const auto array = pinned->as_array()) {
			for (auto &&element : *array) {
				if (const auto id = element.value<int64>()) {
					result.pinned.push_back(*id);
				}
			}
		}
	}
	result.lists = ReadResolvedLists(*table, "lists");
	if (const auto folders = table->get("folders")) {
		if (const auto array = folders->as_array()) {
			for (auto &&element : *array) {
				const auto fields = element.as_table();
				if (!fields) {
					continue;
				}
				auto folder = PresetFolder();
				folder.name = ReadString(*fields, "name");
				if (folder.name.isEmpty()) {
					continue;
				}
				ReadOptionalBool(*fields, "enabled", folder.enabled);
				ReadOptionalBool(*fields, "show", folder.show);
				ReadOptionalBool(*fields, "notify", folder.notify);
				ReadOptionalBool(*fields, "badge", folder.badge);
				if (const auto stories = fields->get("stories")) {
					if (const auto text = stories->value<std::string_view>()) {
						folder.stories = ParseStoryMode(Text(*text));
					}
				}
				if (const auto mode = fields->get("show_mode")) {
					if (const auto text = mode->value<std::string_view>()) {
						folder.showMode = ParseShowMode(Text(*text));
					}
				}
				if (const auto include = fields->get("include_in_main_view")) {
					if (const auto text
						= include->value<std::string_view>()) {
						folder.include = ParseFolderInclude(Text(*text));
					}
				}
				result.folders.push_back(std::move(folder));
			}
		}
	}
	if (const auto views = table->get("views")) {
		if (const auto array = views->as_array()) {
			for (auto &&element : *array) {
				const auto fields = element.as_table();
				if (!fields) {
					continue;
				}
				auto view = ResolvedCacheView();
				view.name = ReadString(*fields, "name");
				view.lists = ReadResolvedLists(*fields, "lists");
				if (view.name.isEmpty() || view.lists.empty()) {
					continue;
				}
				if (const auto pinned = fields->get("pinned")) {
					if (const auto ids = pinned->as_array()) {
						for (auto &&id : *ids) {
							if (const auto value = id.value<int64>()) {
								view.pinned.push_back(*value);
							}
						}
					}
				}
				result.views.push_back(std::move(view));
			}
		}
	}
	result.listDefs = ReadListDefs(*table);

	// A cache naming lists it cannot describe is worse than none: the engine
	// would resolve half the chats and silently default the rest.
	if (result.lists.empty()) {
		result = ResolvedCache();
	}
	return result;
}

} // namespace

const QString &NormalPreset() {
	static const auto result = u"normal"_q;
	return result;
}

QString PresetSourceName(PresetSource source) {
	switch (source) {
	case PresetSource::Schedule: return u"schedule"_q;
	case PresetSource::Focus: return u"focus"_q;
	case PresetSource::Manual: return u"manual"_q;
	}
	return u"manual"_q;
}

PresetSource PresetSourceFromName(const QString &name) {
	return (name == u"schedule"_q)
		? PresetSource::Schedule
		: (name == u"focus"_q)
		? PresetSource::Focus
		: PresetSource::Manual;
}

QString PeekEndName(PeekEnd reason) {
	switch (reason) {
	case PeekEnd::None: return QString();
	case PeekEnd::Manual: return u"manual"_q;
	case PeekEnd::ScreenLock: return u"screen_lock"_q;
	case PeekEnd::AppLock: return u"app_lock"_q;
	}
	return QString();
}

PeekEnd PeekEndFromName(const QString &name) {
	return (name == u"manual"_q)
		? PeekEnd::Manual
		: (name == u"screen_lock"_q)
		? PeekEnd::ScreenLock
		: (name == u"app_lock"_q)
		? PeekEnd::AppLock
		: PeekEnd::None;
}

// Nothing here reports errors. The file is ours, it is rewritten whenever
// anything changes, and a state we cannot read is not worth interrupting the
// user over - starting from stock behaviour is a safe place to begin.
State ParseState(const QString &text, const QString &path) {
	auto result = State();
	result.activePreset = NormalPreset();
	if (text.trimmed().isEmpty()) {
		return result;
	}
	const auto utf8 = text.toUtf8();
	auto parsed = toml::parse(
		std::string_view(utf8.constData(), utf8.size()),
		path.toStdString());
	if (!parsed) {
		return result;
	}
	const auto &root = parsed.table();
	result.activePreset = ReadString(root, "active_preset", NormalPreset());
	result.activeSource = PresetSourceFromName(
		ReadString(root, "active_preset_source"));
	result.previousPreset = ReadString(root, "previous_preset");
	result.previousSource = PresetSourceFromName(
		ReadString(root, "previous_source"));
	result.focusActive = ReadBool(root, "focus_active", false);
	result.focusSeen = ReadBool(root, "focus_seen", false);
	result.schedulePaused = ReadBool(root, "schedule_paused", false);
	if (const auto until = root.get("schedule_paused_until")) {
		result.schedulePausedUntil = until->value_or(int64(0));
	}
	result.scheduleTarget = ReadString(root, "schedule_target");
	result.peekActive = ReadBool(root, "peek_active", false);
	result.peekEnded = PeekEndFromName(ReadString(root, "peek_ended_by"));
	result.lastSentFingerprint = ReadString(root, "last_sent_fingerprint");
	result.lastImportedFingerprint = ReadString(
		root,
		"last_imported_fingerprint");
	result.overrides = ReadOverrides(root);
	result.lastSeenTrades = ReadLastSeenTrades(root);
	if (const auto deadline = root.get("peek_deadline_unix")) {
		result.peekDeadlineUnix = deadline->value_or(int64(0));
	}
	if (const auto entries = root["account_peeks"].as_array()) {
		// Older writers put overrides after the final array-table header.
		// Recover that misplaced array when there is no root-level value.
		if (!root.contains("overrides") && !entries->empty()) {
			if (const auto last = entries->back().as_table()) {
				result.overrides = ReadOverrides(*last);
			}
		}
		for (const auto &entry : *entries) {
			const auto table = entry.as_table();
			if (!table) { continue; }
			const auto account = ReadString(*table, "account");
			if (!ParseAccountKey(account)) { continue; }
			const auto deadline = (*table)["deadline_unix"].value<int64>();
			if (!deadline || *deadline < 0) { continue; }
			result.accountPeeks[account] = {
				ReadBool(*table, "active", false),
				*deadline,
				PeekEndFromName(ReadString(*table, "ended_by")),
			};
		}
	}
	result.resolvedCache = ReadResolvedCache(root);
	if (result.activePreset.isEmpty()) {
		result.activePreset = NormalPreset();
	}
	return result;
}

State AccountPeekState(const State &state, const QString &account) {
	auto result = State();
	const auto i = state.accountPeeks.find(account);
	if (i != state.accountPeeks.end()) {
		result.peekActive = i->second.active;
		result.peekDeadlineUnix = i->second.deadlineUnix;
		result.peekEnded = i->second.ended;
	}
	return result;
}

void SaveAccountPeek(State &state, const QString &account, const State &peek) {
	if (!ParseAccountKey(account)) { return; }
	state.accountPeeks[account] = {
		peek.peekActive, peek.peekDeadlineUnix, peek.peekEnded,
	};
	state.peekActive = false;
	state.peekDeadlineUnix = 0;
	state.peekEnded = PeekEnd::None;
}

bool PeekLive(const State &state, int64 nowUnix) {
	return state.peekActive
		&& (!state.peekDeadlineUnix || state.peekDeadlineUnix > nowUnix);
}

bool StartPeek(State &state, int64 nowUnix, int seconds) {
	const auto deadline = (seconds > 0) ? (nowUnix + seconds) : int64(0);
	if (state.peekActive && state.peekDeadlineUnix == deadline) {
		// Only ever true for a peek with no deadline being started again, or
		// for two starts inside the same second. Everything else moves the
		// deadline, which is a change even when the length is the same one.
		return false;
	}
	state.peekActive = true;
	state.peekDeadlineUnix = deadline;

	// Whatever ended the last one is answered by there being a new one. Left
	// standing, it would be read as the reason THIS peek ended the moment it
	// does run out.
	state.peekEnded = PeekEnd::None;
	return true;
}

bool ExtendPeek(
		State &state,
		int64 nowUnix,
		int addSeconds,
		int capSeconds) {
	if (addSeconds <= 0
		|| !PeekLive(state, nowUnix)
		|| !state.peekDeadlineUnix) {
		return false;
	}
	auto deadline = state.peekDeadlineUnix + addSeconds;
	if (capSeconds > 0) {
		// What the cap still leaves, measured from the deadline the peek
		// already has. Asking it this way round is the whole fix: the old test
		// was whether the deadline had reached `now + cap', which a peek
		// started at the cap never does - `now' moves and the deadline does
		// not, so there was always a second or two of room and the refusal
		// never fired. A peek of a full hour then answered every press with
		// "extended to 60:00 left" and ran for ever.
		const auto room = nowUnix + capSeconds - state.peekDeadlineUnix;
		if (room <= kPeekAtCapSlackSeconds) {
			return false;
		} else if (deadline > nowUnix + capSeconds) {
			deadline = nowUnix + capSeconds;
		}
	}
	state.peekDeadlineUnix = deadline;
	return true;
}

void StopPeek(State &state, PeekEnd reason) {
	state.peekActive = false;
	state.peekDeadlineUnix = 0;
	state.peekEnded = reason;
}

int PeekLeftSeconds(const State &state, int64 nowUnix) {
	return (PeekLive(state, nowUnix) && state.peekDeadlineUnix)
		? int(state.peekDeadlineUnix - nowUnix)
		: 0;
}

bool PeekUntilStopped(const State &state) {
	return state.peekActive && !state.peekDeadlineUnix;
}

bool ScheduleUnpauseDue(const State &state, int64 nowUnix) {
	return state.schedulePaused
		&& state.schedulePausedUntil
		&& state.schedulePausedUntil <= nowUnix;
}

QString SettingsFingerprint(const QByteArray &bytes) {
	const auto digest = QCryptographicHash::hash(
		bytes,
		QCryptographicHash::Sha256);
	return u"%1:%2"_q
		.arg(bytes.size())
		.arg(QString::fromLatin1(digest.toHex()));
}

bool ShouldAutoSend(
		const Settings &settings,
		const QString &lastSentFingerprint,
		const QString &lastImportedFingerprint,
		const QByteArray &bytes,
		bool wroteFromImport) {
	if (!settings.sync.sendAfterSave || wroteFromImport) {
		return false;
	}
	const auto fingerprint = SettingsFingerprint(bytes);
	return fingerprint != lastSentFingerprint
		&& fingerprint != lastImportedFingerprint;
}

bool ShouldAutoSend(
		const Settings &settings,
		const State &state,
		const QByteArray &bytes,
		bool wroteFromImport) {
	return ShouldAutoSend(
		settings,
		state.lastSentFingerprint,
		state.lastImportedFingerprint,
		bytes,
		wroteFromImport);
}

std::optional<OverrideKind> ParseOverrideKind(const QString &value) {
	const auto trimmed = value.trimmed().toLower();
	if (trimmed == u"show"_q) {
		return OverrideKind::Show;
	} else if (trimmed == u"hide"_q) {
		return OverrideKind::Hide;
	} else if (trimmed == u"notify"_q) {
		return OverrideKind::Notify;
	}
	return std::nullopt;
}

QString OverrideKindName(OverrideKind value) {
	switch (value) {
	case OverrideKind::Show: return u"show"_q;
	case OverrideKind::Hide: return u"hide"_q;
	case OverrideKind::Notify: return u"notify"_q;
	}
	return QString();
}

const Override *OverrideFor(
		const State &state,
		PeerIdValue peer,
		const QString &preset,
		int64 nowUnix) {
	if (!peer || preset.isEmpty()) {
		return nullptr;
	}
	for (const auto &entry : state.overrides) {
		if (entry.peer == peer
			&& entry.untilUnix > nowUnix
			&& !entry.preset.compare(preset, Qt::CaseInsensitive)) {
			return &entry;
		}
	}
	return nullptr;
}

bool PruneOverrides(State &state, int64 nowUnix) {
	// Decided before anything moves. Building the kept list first and then
	// discarding it when nothing expired would leave every entry that stayed
	// moved-from - which is to say with an empty preset name, which is to say
	// invisible to OverrideFor(). The common call is the one that finds
	// nothing, so that would have emptied the whole feature on the first tick.
	auto expired = false;
	for (const auto &entry : state.overrides) {
		if (entry.untilUnix <= nowUnix) {
			expired = true;
			break;
		}
	}
	if (!expired) {
		return false;
	}
	auto kept = std::vector<Override>();
	kept.reserve(state.overrides.size());
	for (auto &entry : state.overrides) {
		if (entry.untilUnix > nowUnix) {
			kept.push_back(std::move(entry));
		}
	}
	state.overrides = std::move(kept);
	return true;
}

void RememberTrade(
		State &state,
		PeerIdValue peer,
		int64 readAtUnix,
		int64 wasOnlineUnix) {
	if (!peer || !readAtUnix) {
		return;
	}
	for (auto &trade : state.lastSeenTrades) {
		if (trade.peer == peer) {
			trade.readAtUnix = readAtUnix;
			trade.wasOnlineUnix = wasOnlineUnix;
			return;
		}
	}
	state.lastSeenTrades.push_back({ peer, readAtUnix, wasOnlineUnix });
}

std::optional<LastSeenTrade> RememberedTrade(
		const State &state,
		PeerIdValue peer,
		int64 nowUnix,
		int rememberSeconds) {
	if (!peer || rememberSeconds <= 0) {
		return std::nullopt;
	}
	for (const auto &trade : state.lastSeenTrades) {
		if (trade.peer != peer) {
			continue;
		}
		// A read from the future is a clock that moved backwards, not news:
		// showing it would put an "as of -3 min ago" on the screen.
		return (trade.readAtUnix <= nowUnix
			&& nowUnix - trade.readAtUnix < rememberSeconds)
			? std::optional<LastSeenTrade>(trade)
			: std::nullopt;
	}
	return std::nullopt;
}

int TradeCooldownLeft(
		const State &state,
		PeerIdValue peer,
		int64 nowUnix,
		int cooldownSeconds) {
	if (!peer || cooldownSeconds <= 0) {
		return 0;
	}
	for (const auto &trade : state.lastSeenTrades) {
		if (trade.peer != peer) {
			continue;
		} else if (trade.readAtUnix > nowUnix) {
			// A read from the future is a clock that moved backwards, and a
			// cooldown measured off it would sit there for as long as the jump
			// was. RememberedTrade treats the same stamp the same way.
			return 0;
		}
		const auto elapsed = nowUnix - trade.readAtUnix;
		return (elapsed >= cooldownSeconds)
			? 0
			: int(cooldownSeconds - elapsed);
	}
	return 0;
}

bool TradeAllowed(
		const State &state,
		PeerIdValue peer,
		int64 nowUnix,
		int cooldownSeconds) {
	return peer
		&& !TradeCooldownLeft(state, peer, nowUnix, cooldownSeconds);
}

LastSeenNote LastSeenNoteNow(
		const Settings &settings,
		const State &state,
		PeerIdValue peer,
		LastSeenReason reason,
		LastSeenShape shape,
		int64 nowUnix) {
	const auto &config = settings.lastSeen;
	auto result = LastSeenNote();

	// Before the line, and whatever the line turns out to be: it is the
	// sheet's number, and the sheet is what a tap opens from any of them.
	result.cooldownLeftSeconds = TradeCooldownLeft(
		state,
		peer,
		nowUnix,
		config.tradeCooldownSeconds);
	if (shape == LastSeenShape::Exact) {
		// The only shape that outranks a remembered read, and it outranks it
		// on age rather than on kind: the server has just handed over the
		// moment the trade went and bought, fresher than the copy we kept.
		return result;
	}
	const auto trade = RememberedTrade(
		state,
		peer,
		nowUnix,
		config.tradeRememberSeconds);
	if (trade && trade->wasOnlineUnix) {
		// Whether the status under it is Coarse or LongAgo makes no difference:
		// the memory's own age is the gate, and a read stays a real moment that
		// was really read however their status has moved since.
		//
		// A trade that ran its hold out without an exact status arriving has
		// nothing to say here - `wasOnlineUnix' is zero and there is no moment
		// to show - so it falls through, still holding the cooldown that was
		// set above.
		result.line = LastSeenLine::Remembered;
		result.wasOnlineUnix = trade->wasOnlineUnix;
		result.readAtUnix = trade->readAtUnix;
	} else if (config.trade
		&& shape == LastSeenShape::Coarse
		&& config.reasons
		&& reason == LastSeenReason::ByMe) {
		// The shape is tested here as well as the reason, even though
		// ReasonFor() never gives "a long time ago" a reason: the two arrive as
		// separate arguments - separate ints, across JNI - and "a long time ago
		// is never explained" is a rule worth being able to read in the one
		// place it is applied rather than inferring from another file.
		result.line = LastSeenLine::ByMeTail;
	}
	result.tappable = config.trade
		&& ((result.line == LastSeenLine::ByMeTail)
			|| (result.line == LastSeenLine::Remembered
				&& reason == LastSeenReason::ByMe));
	return result;
}

bool PruneLastSeenTrades(State &state, int64 nowUnix, int rememberSeconds) {
	// Decided before anything moves, for the same reason PruneOverrides does
	// it: the common call is the one that finds nothing to do.
	const auto stale = [&](const LastSeenTrade &trade) {
		return (rememberSeconds <= 0)
			|| (trade.readAtUnix <= nowUnix
				&& nowUnix - trade.readAtUnix >= rememberSeconds);
	};
	auto expired = false;
	for (const auto &trade : state.lastSeenTrades) {
		if (stale(trade)) {
			expired = true;
			break;
		}
	}
	if (!expired) {
		return false;
	}
	auto kept = std::vector<LastSeenTrade>();
	kept.reserve(state.lastSeenTrades.size());
	for (const auto &trade : state.lastSeenTrades) {
		if (!stale(trade)) {
			kept.push_back(trade);
		}
	}
	state.lastSeenTrades = std::move(kept);
	return true;
}

int64 NextOverrideDeadline(const State &state, const QString &preset) {
	auto result = int64(0);
	if (preset.isEmpty()) {
		return result;
	}
	for (const auto &entry : state.overrides) {
		if (entry.preset.compare(preset, Qt::CaseInsensitive)) {
			continue;
		} else if (!result || entry.untilUnix < result) {
			result = entry.untilUnix;
		}
	}
	return result;
}

QString SerializeState(const State &state) {
	auto result = QString();
	result += u"# Purple Telegram runtime state. This file is written by the "
		"app and\n# rewritten whenever anything in it changes - edit "
		"settings.toml instead.\n\n"_q;
	// The column the '=' sit in is one wider than it used to be, because
	// schedule_paused_until is one character longer than anything else here.
	// Nothing reads the alignment - the file is machine-owned and rewritten
	// whole - but it is read by people looking for what went wrong.
	result += u"active_preset         = %1\n"_q.arg(Quoted(state.activePreset));
	result += u"active_preset_source  = %1\n"_q
		.arg(Quoted(PresetSourceName(state.activeSource)));
	result += u"previous_preset       = %1\n"_q
		.arg(Quoted(state.previousPreset));
	result += u"previous_source       = %1\n"_q
		.arg(Quoted(PresetSourceName(state.previousSource)));
	result += u"focus_active          = %1\n"_q.arg(Boolean(state.focusActive));
	result += u"focus_seen            = %1\n"_q.arg(Boolean(state.focusSeen));
	result += u"schedule_paused       = %1\n"_q
		.arg(Boolean(state.schedulePaused));
	result += u"schedule_paused_until = %1\n"_q
		.arg(state.schedulePausedUntil);
	result += u"schedule_target       = %1\n"_q
		.arg(Quoted(state.scheduleTarget));
	result += u"peek_active           = %1\n"_q.arg(Boolean(state.peekActive));
	result += u"peek_deadline_unix    = %1\n"_q.arg(state.peekDeadlineUnix);
	result += u"peek_ended_by         = %1\n"_q
		.arg(Quoted(PeekEndName(state.peekEnded)));

	// Their own little block, aligned to each other rather than to the run
	// above: last_imported_fingerprint is longer than anything up there, and
	// widening ten lines to fit it would say these belong with them. They do
	// not. Everything above is about what this device is doing right now;
	// these two are about what it has already told the other device.
	result += u"last_sent_fingerprint     = %1\n"_q
		.arg(Quoted(state.lastSentFingerprint));
	result += u"last_imported_fingerprint = %1\n"_q
		.arg(Quoted(state.lastImportedFingerprint));
	// Root keys must be emitted before the first table header.
	result += SerializeOverrides(state.overrides);
	for (const auto &[account, peek] : state.accountPeeks) {
		result += u"\n[[account_peeks]]\naccount = %1\nactive = %2\n"
			"deadline_unix = %3\nended_by = %4\n"_q
			.arg(Quoted(account), Boolean(peek.active))
			.arg(peek.deadlineUnix)
			.arg(Quoted(PeekEndName(peek.ended)));
	}
	result += SerializeLastSeenTrades(state.lastSeenTrades);

	const auto &cache = state.resolvedCache;
	if (!cache.valid()) {
		return result;
	}
	result += u"\n# The last resolution that worked, so a broken settings.toml "
		"leaves the\n# app running on known-good settings instead of on "
		"defaults.\n[resolved_cache]\n"_q;
	result += u"preset = %1\n"_q.arg(Quoted(cache.preset));
	result += u"view_name = %1\n"_q.arg(Quoted(cache.viewName));
	result += u"hide_everywhere = %1\n"_q
		.arg(Boolean(cache.hideEverywhere));
	result += u"hide_archive = %1\n"_q.arg(Boolean(cache.hideArchive));
	result += u"hide_add_story = %1\n"_q.arg(Boolean(cache.hideAddStory));
	result += u"stories = %1\n"_q.arg(Quoted(StoryPolicyName(cache.stories)));
	if (!cache.pinned.empty()) {
		auto ids = QStringList();
		for (const auto id : cache.pinned) {
			ids.push_back(QString::number(id));
		}
		result += u"pinned = [%1]\n"_q.arg(ids.join(u", "_q));
	}
	result += SerializeLists(cache.lists);
	if (!cache.folders.empty()) {
		result += u"folders = [\n"_q;
		for (const auto &folder : cache.folders) {
			//: Each key is written only when the preset said something about
			//: it, because nothing and false mean different things all the way
			//: down - see PresetFolder.
			auto fields = u"name = %1"_q.arg(Quoted(folder.name));
			if (folder.enabled) {
				fields += u", enabled = %1"_q.arg(Boolean(*folder.enabled));
			}
			if (folder.show) {
				fields += u", show = %1"_q.arg(Boolean(*folder.show));
			}
			if (folder.notify) {
				fields += u", notify = %1"_q.arg(Boolean(*folder.notify));
			}
			if (folder.badge) {
				fields += u", badge = %1"_q.arg(Boolean(*folder.badge));
			}
			if (folder.showMode) {
				fields += u", show_mode = %1"_q
					.arg(Quoted(ShowModeName(*folder.showMode)));
			}
			if (folder.stories) {
				fields += u", stories = %1"_q
					.arg(Quoted(StoryModeName(*folder.stories)));
			}
			if (folder.include) {
				fields += u", include_in_main_view = %1"_q
					.arg(Quoted(FolderIncludeName(*folder.include)));
			}
			result += u"  { %1 },\n"_q.arg(fields);
		}
		result += u"]\n"_q;
	}

	// Their own tables rather than inline ones: a view carries a nested array,
	// and TOML inline tables have to fit on a single line.
	for (const auto &view : cache.views) {
		result += u"\n[[resolved_cache.views]]\n"_q;
		result += u"name = %1\n"_q.arg(Quoted(view.name));
		if (!view.pinned.empty()) {
			auto ids = QStringList();
			for (const auto id : view.pinned) {
				ids.push_back(QString::number(id));
			}
			result += u"pinned = [%1]\n"_q.arg(ids.join(u", "_q));
		}
		result += SerializeLists(view.lists);
	}
	result += SerializeListDefs(cache.listDefs);
	return result;
}

} // namespace Purple
