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

using SettingScalar = std::variant<bool, int64, QString, double>;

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

enum class SettingsCollectionOp {
	Insert,
	Replace,
	Erase,
	Duplicate,
	Move,
	Rename,
};

using SettingsArrayValue = std::variant<bool, int64, QString, QByteArray>;

struct SettingsArrayEdit {
	SettingsCollectionOp operation;
	size_t index = 0;
	// Final ordinal for Move, insertion ordinal for Duplicate.
	size_t destination = 0;
	// Insert/Replace only. QByteArray is one raw TOML value.
	SettingsArrayValue value = false;
	// A new unique name for a duplicate view or schedule ruleset.
	std::optional<QString> duplicateName;
};

[[nodiscard]] SettingsEditResult EditSettingArray(
	const QByteArray &current,
	const QByteArray &expectedRevision,
	const SettingAddress &array,
	const SettingsArrayEdit &edit);

struct SettingsObjectEdit {
	SettingsCollectionOp operation;
	// Required for Rename/Duplicate. Insert uses the last key of the address.
	QString name;
	// Final ordinal for Move.
	size_t destination = 0;
	// One inline-table literal for Insert.
	QByteArray value = "{}";
};

[[nodiscard]] SettingsEditResult EditSettingObject(
	const QByteArray &current,
	const QByteArray &expectedRevision,
	const SettingAddress &object,
	const SettingsObjectEdit &edit);

// Update the editable membership order, seeding a new own-file override
// from the selected inherited file when supplied. The caller owns route and
// dependency admission. An empty order keeps an explicit empty override.
[[nodiscard]] SettingsEditResult EditSettingListMembers(
	const QByteArray &current,
	const QByteArray &expectedRevision,
	const QString &list,
	const std::vector<PeerIdValue> &members,
	const std::optional<QByteArray> &inherited = std::nullopt);

struct SettingsEdit {
	SettingAddress address;
	std::variant<std::optional<SettingScalar>, SettingsArrayEdit, SettingsObjectEdit> operation;
};

// Every address is relative to the candidate after the preceding operations.
[[nodiscard]] SettingsEditResult ApplySettingsEdits(
	const QByteArray &current,
	const QByteArray &expectedRevision,
	const std::vector<SettingsEdit> &edits);

} // namespace Purple
