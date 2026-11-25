#pragma once

#include "purple/purple_archive_v2.h"

namespace Purple::ArchiveV2 {

enum class MediaKind { Photo, Video, Round, Voice, Other };
enum class MediaTrigger { Arrival, ExplicitOpen, WholeFileAvailable };
enum class MediaAction { Describe, Adopt, Request };
enum class MediaReason { Eligible, Policy, ScopeRetired, NoSource, FileLimit, Allowance, QueueFull };
inline constexpr auto kMediaQueue = 32;

struct MediaFacts {
	MediaKind kind = MediaKind::Other;
	MediaTrigger trigger = MediaTrigger::Arrival;
	bool timed = false;
	bool current = false;
	bool admitted = false;
	bool complete = false;
	bool reference = false;
	int64_t size = 0;
};

struct MediaDecision {
	MediaAction action = MediaAction::Describe;
	MediaReason reason = MediaReason::Policy;
	friend bool operator==(const MediaDecision &, const MediaDecision &) = default;
};

inline constexpr int64_t kMiB = 1024 * 1024;

[[nodiscard]] inline MediaDecision DecideMedia(const Policy &policy, ChatClass kind,
		const QString &chat, const MediaFacts &facts) {
	using Action = MediaAction;
	using Reason = MediaReason;
	if (!facts.current) return { Action::Describe, Reason::ScopeRetired };
	if (facts.timed) {
		if (policy.timedMiB == 0 || policy.timedFor(kind, chat).download == TimedDownload::Off
			|| facts.trigger == MediaTrigger::Arrival) return {};
		if (facts.kind == MediaKind::Other) return { Action::Describe, Reason::NoSource };
		if (facts.size > int64_t(policy.timedMiB) * kMiB) return { Action::Describe, Reason::Allowance };
	} else {
		const auto entry = policy.chats.find(chat);
		if (entry == policy.chats.end() || !entry->second.ordinaryOnArrival
			|| facts.trigger == MediaTrigger::ExplicitOpen) return {};
		if (facts.size > int64_t(policy.ordinaryFileMiB) * kMiB) return { Action::Describe, Reason::FileLimit };
	}
	if (facts.trigger == MediaTrigger::WholeFileAvailable && !facts.admitted) return {};
	if (facts.size <= 0) return { Action::Describe, Reason::NoSource };
	if (facts.complete) return { Action::Adopt, Reason::Eligible };
	if (facts.reference && facts.trigger != MediaTrigger::WholeFileAvailable) return { Action::Request, Reason::Eligible };
	return { Action::Describe, Reason::NoSource };
}

}
