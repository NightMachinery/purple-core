/*
purple-core - the Work Mode core shared by Purple Telegram apps.
https://github.com/NightMachinary/purple-core

Licensed under the GNU General Public License, version 2 or (at your
option) any later version.
*/
#pragma once

#include "purple/purple_settings.h"

#include <QtCore/QByteArray>

namespace Purple {

// Half-open UTF-8 byte ranges in the original file, including any BOM.
struct SettingsByteRange {
	qsizetype begin = 0;
	qsizetype end = 0;
	friend bool operator==(const SettingsByteRange &, const SettingsByteRange &) = default;
};

enum class SettingsSourceKind {
	Scalar,
	Array,
	InlineTable,
	TableHeader,
	ArrayTableHeader,
	Implicit,
};

struct SettingsSourceNode {
	SettingAddress address;
	SettingsSourceKind kind = SettingsSourceKind::Implicit;
	std::optional<SettingId> id;
	std::optional<SettingsByteRange> token;
	// Last key component, when the node has a local spelling.
	std::optional<SettingsByteRange> key;
	int line = 0;
	int column = 0;
};

struct SettingsSourceMap {
	QByteArray revision;
	std::vector<SettingsSourceNode> nodes;
	QString error;
	int line = 0;
	int column = 0;

	[[nodiscard]] bool ok() const { return error.isEmpty(); }
};

[[nodiscard]] SettingsSourceMap MapSettingsSource(const QByteArray &bytes);

using SettingScalar = std::variant<bool, int64, QString>;

enum class SettingsEditStatus {
	Unchanged,
	Changed,
	StaleRevision,
	InvalidSource,
	InvalidValue,
	Unsupported,
	VerificationFailed,
};

struct SettingsEditResult {
	QByteArray bytes;
	SettingsEditStatus status = SettingsEditStatus::Unchanged;
	SettingAddress address;
	QString error;

	[[nodiscard]] bool ok() const {
		return status == SettingsEditStatus::Unchanged
			|| status == SettingsEditStatus::Changed;
	}
};

// Pure candidate preparation. The caller must still compare and replace the
// actual file through its existing guarded writer. All failures return current.
[[nodiscard]] SettingsEditResult EditSettingScalar(
	const QByteArray &current,
	const QByteArray &expectedRevision,
	const SettingAddress &address,
	const std::optional<SettingScalar> &value);

} // namespace Purple
