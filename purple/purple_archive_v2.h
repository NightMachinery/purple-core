#pragma once

#include "purple/purple_peer_token.h"

#include <QtCore/QByteArray>
#include <array>
#include <map>
#include <span>

namespace Purple::ArchiveV2 {

enum class ChatClass { Direct, Bot, Group, Channel, Unknown };
enum class TimedDownload { Off, OnOpen };
enum class PolicySource { BuiltIn, Global, Class, Chat };

struct TimedValue {
	TimedDownload download = TimedDownload::OnOpen;
	PolicySource source = PolicySource::BuiltIn;
};

struct ChatPolicy {
	bool ordinaryOnArrival = false;
	std::optional<TimedDownload> timed;
	friend bool operator==(const ChatPolicy &, const ChatPolicy &) = default;
};

struct Policy {
	int days = 90;
	int totalMiB = 512;
	int timedMiB = 256;
	int ordinaryFileMiB = 16;
	bool valid = true;
	std::optional<TimedDownload> timed;
	std::array<std::optional<int>, 4> classDays;
	std::array<std::optional<TimedDownload>, 4> classTimed;
	std::map<QString, ChatPolicy> chats;

	[[nodiscard]] int daysFor(ChatClass kind) const {
		return kind == ChatClass::Unknown ? days : classDays[int(kind)].value_or(days);
	}

	[[nodiscard]] TimedValue timedFor(ChatClass kind, const QString &chat = {}) const {
		if (const auto i = chats.find(chat); i != chats.end() && i->second.timed) {
			return { *i->second.timed, PolicySource::Chat };
		}
		if (kind != ChatClass::Unknown && classTimed[int(kind)]) {
			return { *classTimed[int(kind)], PolicySource::Class };
		}
		return timed ? TimedValue{ *timed, PolicySource::Global } : TimedValue();
	}

	friend bool operator==(const Policy &, const Policy &) = default;
};

[[nodiscard]] inline QString TimedName(TimedDownload mode) {
	return mode == TimedDownload::Off ? QStringLiteral("off") : QStringLiteral("on_open");
}

enum class Observation { Baseline, Edit, Delete, Consume, Expire };
enum class MessageStatus { Live, Deleted, Consumed, Expired };
enum class Mutation { Ignore, FillMissing, Append, AppendWithPreimage, End };

struct MessageIdentity {
	PeerToken peer;
	uint64_t message = 0;
	friend bool operator==(const MessageIdentity &, const MessageIdentity &) = default;
};

struct Head {
	MessageStatus status = MessageStatus::Live;
	QByteArray bodyTag;
};

[[nodiscard]] inline Mutation Reduce(
		const std::optional<Head> &head,
		Observation event,
		const QByteArray &bodyTag,
		bool duplicate,
		bool addsMissing,
		bool hasPreimage) {
	if (duplicate || (head && head->status != MessageStatus::Live)) return Mutation::Ignore;
	if (event != Observation::Baseline && event != Observation::Edit) return Mutation::End;
	if (event == Observation::Baseline && head) {
		return addsMissing ? Mutation::FillMissing : Mutation::Ignore;
	}
	if (bodyTag.isEmpty() || (head && head->bodyTag == bodyTag)) return Mutation::Ignore;
	return ((!head || head->bodyTag.isEmpty()) && hasPreimage && event == Observation::Edit)
		? Mutation::AppendWithPreimage
		: Mutation::Append;
}

[[nodiscard]] inline std::optional<MessageIdentity> ResolveDelete(
		std::span<const MessageIdentity> authenticated,
		uint64_t message) {
	auto result = std::optional<MessageIdentity>();
	for (const auto &candidate : authenticated) {
		if (candidate.message != message || candidate.peer.kind == PeerTokenKind::Channel) continue;
		if (result) return std::nullopt;
		result = candidate;
	}
	return result;
}

}
