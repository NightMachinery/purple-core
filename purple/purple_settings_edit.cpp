/*
purple-core - the Work Mode core shared by Purple Telegram apps.
https://github.com/NightMachinary/purple-core

Licensed under the GNU General Public License, version 2 or (at your
option) any later version.
*/
#include "purple/purple_settings_edit.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QStringDecoder>

#include <algorithm>
#include <cmath>
#include <map>

#define TOML_EXCEPTIONS 0
#include <toml.hpp>

namespace Purple {
namespace {

using Range = SettingsByteRange;
using Kind = SettingsSourceKind;
using Status = SettingsEditStatus;

constexpr auto kBom = "\xef\xbb\xbf";

[[nodiscard]] QString Text(std::string_view bytes) {
	auto decoder = QStringDecoder(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom);
	return decoder(QByteArrayView(bytes.data(), qsizetype(bytes.size())));
}

[[nodiscard]] auto View(const QByteArray &bytes) {
	return std::string_view(bytes.constData(), size_t(bytes.size()));
}

[[nodiscard]] QByteArray Slice(const QByteArray &bytes, Range range) {
	return bytes.mid(range.begin, range.end - range.begin);
}

[[nodiscard]] QByteArray Revision(const QByteArray &bytes) {
	return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

[[nodiscard]] bool Utf8(const QByteArray &bytes) {
	// Stateless decoding also rejects a truncated final code point.
	auto decoder = QStringDecoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
	const auto decoded = QString(decoder(bytes));
	return !decoder.hasError();
}

class SourcePositions {
public:
	explicit SourcePositions(const QByteArray &bytes) : _bytes(bytes) {
		auto line = bytes.startsWith(kBom) ? qsizetype(3) : qsizetype(0);
		_start.push_back(line);
		while ((line = bytes.indexOf('\n', line)) >= 0) {
			_start.push_back(++line);
		}
	}

	[[nodiscard]] qsizetype offset(toml::source_position position) const {
		if (!position.line || position.line > _start.size() || !position.column) {
			return -1;
		}
		const auto line = size_t(position.line - 1);
		const auto from = _start[line];
		const auto to = line + 1 < _start.size() ? _start[line + 1] - 1 : _bytes.size();
		auto delta = qsizetype(position.column - 1);
		// For Unicode lines, keep one index shared by all the source regions
		// on that line. toml++ columns count code points, including CR.
		auto found = _unicode.find(line);
		if (found == _unicode.end()) {
			const auto hasUnicode = std::any_of(_bytes.begin() + from,
				_bytes.begin() + to, [](char c) { return static_cast<unsigned char>(c) >= 0x80; });
			if (!hasUnicode) {
				_unicode.emplace(line, std::vector<qsizetype>());
				return delta <= to - from ? from + delta : -1;
			}
			auto columns = std::vector<qsizetype>();
			for (auto at = from; at < to; ++at) {
				if ((static_cast<unsigned char>(_bytes[at]) & 0xc0) != 0x80) {
					columns.push_back(at);
				}
			}
			columns.push_back(to);
			found = _unicode.emplace(line, std::move(columns)).first;
		}
		const auto &columns = found->second;
		if (columns.empty()) return delta <= to - from ? from + delta : -1;
		return size_t(delta) < columns.size() ? columns[size_t(delta)] : -1;
	}

	[[nodiscard]] std::optional<Range> range(const toml::source_region &source) const {
		const auto from = offset(source.begin);
		const auto to = offset(source.end);
		return from >= 0 && to > from ? std::make_optional(Range{ from, to }) : std::nullopt;
	}

private:
	const QByteArray &_bytes;
	std::vector<qsizetype> _start;
	mutable std::map<size_t, std::vector<qsizetype>> _unicode;
};

[[nodiscard]] bool ArrayOfTables(const toml::array &array) {
	const auto first = array.get(0);
	return first && first->is_table() && !first->as_table()->is_inline();
}

struct LocatedNode {
	const toml::node *node = nullptr;
	Kind kind = Kind::Implicit;
	std::optional<Range> token;
	std::optional<Range> key;
};

struct Statement {
	SettingAddress address;
	SettingAddress container;
	std::vector<Range> keys;
	Range body;
	// Includes indentation, trailing inline comment and line ending.
	Range line;
	bool header = false;
};

struct KeyPath {
	std::vector<Range> tokens;
	std::vector<QString> decoded;
	qsizetype end = 0;
};

[[nodiscard]] bool Horizontal(char c) {
	return c == ' ' || c == '\t';
}

[[nodiscard]] bool BareKey(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
		|| (c >= '0' && c <= '9') || c == '-' || c == '_';
}

[[nodiscard]] bool StartsWith(const SettingAddress &path, const SettingAddress &prefix) {
	return path.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), path.begin());
}

class Document {
public:
	explicit Document(const QByteArray &bytes)
	: bytes(bytes)
	, _positions(bytes) {
		if (!Utf8(bytes)) {
			error = u"Settings source is not valid UTF-8."_q;
			return;
		}
		auto parsed = toml::parse(View(bytes));
		if (!parsed) {
			const auto &why = parsed.error();
			error = Text(why.description());
			line = int(why.source().begin.line);
			column = int(why.source().begin.column);
			return;
		}
		tree = std::move(parsed.table());
		index(tree, {}, nullptr);
		if (!scanLines()) {
			unsupported = true;
			error = u"TOML source ranges could not be verified."_q;
		}
	}

	[[nodiscard]] const LocatedNode *find(const SettingAddress &path) const {
		const auto i = nodes.find(path);
		return i == nodes.end() ? nullptr : &i->second;
	}

	[[nodiscard]] const Statement *assignment(const SettingAddress &path) const {
		const auto i = assignments.find(path);
		return i == assignments.end() ? nullptr : &i->second;
	}

	[[nodiscard]] qsizetype bom() const { return bytes.startsWith(kBom) ? 3 : 0; }

	[[nodiscard]] qsizetype hspace(qsizetype at) const {
		while (at < bytes.size() && Horizontal(bytes[at])) ++at;
		return at;
	}

	[[nodiscard]] qsizetype trivia(qsizetype at) const {
		while (at < bytes.size()) {
			const auto c = bytes[at];
			if (Horizontal(c) || c == '\r' || c == '\n') {
				++at;
			} else if (c == '#') {
				at = lineEnd(at);
			} else {
				break;
			}
		}
		return at;
	}

	[[nodiscard]] qsizetype lineEnd(qsizetype at) const {
		const auto nl = bytes.indexOf('\n', at);
		return nl < 0 ? bytes.size() : nl + 1;
	}

	[[nodiscard]] QByteArray eol(qsizetype at) const {
		const auto before = at ? bytes.lastIndexOf('\n', at - 1) : -1;
		const auto lf = before >= 0 ? before : bytes.indexOf('\n', at);
		return lf > 0 && bytes[lf - 1] == '\r' ? QByteArray("\r\n") : QByteArray("\n");
	}

	const QByteArray &bytes;
	toml::table tree;
	std::map<SettingAddress, LocatedNode> nodes;
	std::vector<Statement> statements;
	std::map<SettingAddress, Statement> assignments;
	QString error;
	int line = 0;
	int column = 0;
	bool unsupported = false;

private:
	void index(
			const toml::node &node,
			const SettingAddress &address,
			const toml::key *key) {
		const auto table = node.as_table();
		const auto array = node.as_array();
		auto location = LocatedNode{ &node, Kind::Implicit, {}, {} };
		if ((table && table->is_inline()) || (array && !ArrayOfTables(*array))
			|| (!table && !array)) {
			location.kind = table ? Kind::InlineTable : array ? Kind::Array : Kind::Scalar;
			location.token = _positions.range(node.source());
			if (location.token) _values.emplace(location.token->begin, address);
		} else if (table && !address.empty()) {
			const auto range = _positions.range(node.source());
			if (range && bytes[range->begin] == '[') {
				_headers[range->begin].push_back(address);
			}
		}
		if (key) location.key = _positions.range(key->source());
		nodes.emplace(address, location);
		if (table) {
			for (const auto &[name, child] : *table) {
				auto next = address;
				next.emplace_back(Text(name.str()));
				index(child, next, &name);
			}
		} else if (array) {
			for (size_t i = 0; i != array->size(); ++i) {
				auto next = address;
				next.emplace_back(i);
				index(*array->get(i), next, nullptr);
			}
		}
	}

	[[nodiscard]] std::optional<KeyPath> parseKey(qsizetype at) const {
		const auto begin = at;
		auto result = KeyPath();
		for (;;) {
			if (at >= bytes.size()) return std::nullopt;
			const auto start = at;
			const auto quote = bytes[at];
			if (quote == '"' || quote == '\'') {
				++at;
				while (at < bytes.size() && bytes[at] != quote) {
					if (bytes[at] == '\n' || bytes[at] == '\r') return std::nullopt;
					at += (quote == '"' && bytes[at] == '\\') ? 2 : 1;
				}
				if (at >= bytes.size()) return std::nullopt;
				++at;
			} else {
				while (at < bytes.size() && BareKey(bytes[at])) ++at;
			}
			if (at == start) return std::nullopt;
			result.tokens.push_back({ start, at });
			result.end = at;
			at = hspace(at);
			if (at >= bytes.size() || bytes[at] != '.') break;
			at = hspace(at + 1);
		}
		const auto decoded = SettingsTablePath(QString::fromUtf8(Slice(bytes, { begin, result.end })));
		if (!decoded || decoded->size() != result.tokens.size()) return std::nullopt;
		result.decoded = *decoded;
		return result;
	}

	[[nodiscard]] bool valueAt(
			qsizetype begin,
			const SettingAddress &container,
			bool inlineTable,
			qsizetype lineBegin,
			qsizetype &next) {
		const auto keys = parseKey(begin);
		if (!keys) return false;
		const auto eq = hspace(keys->end);
		if (eq >= bytes.size() || bytes[eq] != '=') return false;
		const auto valueBegin = hspace(eq + 1);
		const auto found = _values.find(valueBegin);
		auto address = container;
		for (const auto &key : keys->decoded) address.emplace_back(key);
		if (found == _values.end() || found->second != address) return false;
		auto &location = nodes.at(address);
		if (location.key != keys->tokens.back()) return false;
		const auto value = *location.token;
		next = inlineTable ? value.end : lineEnd(value.end);
		const auto entry = Statement{
			address, container, keys->tokens, { begin, value.end },
			{ lineBegin, next }, false,
		};
		if (!inlineTable) statements.push_back(entry);
		return assignments.emplace(address, entry).second;
	}

	[[nodiscard]] bool headerAt(
			qsizetype begin,
			qsizetype lineBegin,
			SettingAddress &container,
			qsizetype &next) {
		const auto array = begin + 1 < bytes.size() && bytes[begin + 1] == '[';
		const auto width = array ? 2 : 1;
		const auto keys = parseKey(hspace(begin + width));
		if (!keys) return false;
		const auto close = hspace(keys->end);
		if (bytes.mid(close, width) != (array ? "]]" : "]")) return false;
		const auto end = close + width;
		const auto candidates = _headers.find(begin);
		if (candidates == _headers.end()) return false;
		const auto found = std::find_if(candidates->second.begin(), candidates->second.end(),
			[&](const auto &address) {
				if (array != std::holds_alternative<size_t>(address.back())) return false;
				auto decoded = std::vector<QString>();
				for (const auto &part : address) {
					if (const auto key = std::get_if<QString>(&part)) decoded.push_back(*key);
				}
				return decoded == keys->decoded;
			});
		if (found == candidates->second.end()) return false;
		container = *found;
		auto &location = nodes.at(container);
		if (_positions.range(location.node->source()) != Range{ begin, end }) return false;
		location.kind = array ? Kind::ArrayTableHeader : Kind::TableHeader;
		location.token = Range{ begin, end };
		location.key = keys->tokens.back();
		next = lineEnd(end);
		statements.push_back({ container, {}, keys->tokens, { begin, end },
			{ lineBegin, next }, true });
		return true;
	}

	[[nodiscard]] bool scanLines() {
		auto at = bom();
		auto container = SettingAddress();
		while (at < bytes.size()) {
			const auto begin = hspace(at);
			if (begin == bytes.size()) break;
			const auto c = bytes[begin];
			auto next = qsizetype();
			if (c == '#' || c == '\r' || c == '\n') {
				next = lineEnd(begin);
			} else if (c == '[') {
				if (!headerAt(begin, at, container, next)) return false;
			} else if (!valueAt(begin, container, false, at, next)) {
				return false;
			}
			at = next;
		}
		for (const auto &[address, location] : nodes) {
			if (location.kind == Kind::InlineTable && !scanInline(address, location.token)) {
				return false;
			}
		}
		return true;
	}

	[[nodiscard]] bool scanInline(
			const SettingAddress &container,
			std::optional<Range> token) {
		if (!token || bytes[token->begin] != '{' || bytes[token->end - 1] != '}') {
			return false;
		}
		auto at = hspace(token->begin + 1);
		while (at < token->end - 1) {
			auto next = qsizetype();
			if (!valueAt(at, container, true, at, next)) return false;
			at = hspace(next);
			if (at == token->end - 1) break;
			if (at >= token->end - 1 || bytes[at] != ',') return false;
			at = hspace(at + 1);
		}
		return at == token->end - 1;
	}

	SourcePositions _positions;
	std::map<qsizetype, SettingAddress> _values;
	std::map<qsizetype, std::vector<SettingAddress>> _headers;
};

struct Patch {
	Range range;
	QByteArray text;
};

[[nodiscard]] bool SameNode(const toml::node &a, const toml::node &b) {
	if (a.type() != b.type()) return false;
	if (const auto table = a.as_table()) {
		const auto other = b.as_table();
		if (table->size() != other->size() || table->is_inline() != other->is_inline()) return false;
		for (const auto &[key, child] : *table) {
			const auto found = other->get(key.str());
			if (!found || !SameNode(child, *found)) return false;
		}
		return true;
	}
	if (const auto array = a.as_array()) {
		const auto other = b.as_array();
		if (array->size() != other->size()) return false;
		for (size_t i = 0; i != array->size(); ++i) {
			if (!SameNode(*array->get(i), *other->get(i))) return false;
		}
		return true;
	}
	if (const auto value = a.as_floating_point()) {
		const auto x = value->get();
		const auto y = b.as_floating_point()->get();
		return (x == y || (std::isnan(x) && std::isnan(y)))
			&& std::signbit(x) == std::signbit(y);
	}
	return a.visit([&](const auto &value) {
		using T = std::decay_t<decltype(value)>;
		const auto other = b.as<T>();
		return other && *other == value;
	});
}

[[nodiscard]] SettingsEditResult Fail(
		const Document &document,
		const SettingAddress &address,
		Status status,
		QString reason) {
	return { document.bytes, status, address, std::move(reason) };
}

[[nodiscard]] SettingsEditResult Verify(
		const Document &document,
		const SettingAddress &address,
		const toml::table &expected,
		std::vector<Patch> patches) {
	std::stable_sort(patches.begin(), patches.end(), [](const auto &a, const auto &b) {
		return a.range.begin < b.range.begin;
	});
	auto result = QByteArray();
	auto at = qsizetype(0);
	for (const auto &[range, text] : patches) {
		if (range.begin < at || range.end < range.begin || range.end > document.bytes.size()) {
			return Fail(document, address, Status::VerificationFailed, u"Splice ranges overlap or exceed the source."_q);
		}
		result.append(document.bytes.constData() + at, range.begin - at);
		result.append(text);
		at = range.end;
	}
	result.append(document.bytes.constData() + at, document.bytes.size() - at);
	if (result == document.bytes) return { document.bytes, Status::Unchanged, address, {} };
	const auto parsed = toml::parse(View(result));
	if (!Utf8(result) || !parsed || !SameNode(parsed.table(), expected)) {
		return Fail(document, address, Status::VerificationFailed,
			u"The candidate did not reparse to the intended TOML tree."_q);
	}
	return { std::move(result), Status::Changed, address, {} };
}

[[nodiscard]] toml::node *Find(toml::table &tree, const SettingAddress &address) {
	auto node = static_cast<toml::node*>(&tree);
	for (const auto &part : address) {
		if (const auto key = std::get_if<QString>(&part)) {
			const auto table = node->as_table();
			node = table ? table->get(View(key->toUtf8())) : nullptr;
		} else {
			const auto array = node->as_array();
			node = array ? array->get(std::get<size_t>(part)) : nullptr;
		}
		if (!node) break;
	}
	return node;
}

[[nodiscard]] QByteArray Quote(const QString &value, QByteArray style = {}) {
	const auto raw = value.toUtf8();
	if (style.startsWith('\'')) {
		const auto multiline = style.startsWith("'''");
		const auto legal = std::all_of(raw.begin(), raw.end(), [&](char c) {
			return (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f)
				|| c == '\t' || (multiline && c == '\n');
		});
		if (legal && (multiline ? (!raw.startsWith('\n') && !raw.contains("'''"))
			: !raw.contains('\''))) {
			const auto quote = multiline ? QByteArray("'''") : QByteArray("'");
			return quote + raw + quote;
		}
	}
	const auto quote = style.startsWith("\"\"\"") ? QByteArray("\"\"\"") : QByteArray("\"");
	auto result = quote;
	for (const auto c : raw) {
		switch (c) {
		case '\\': result += "\\\\"; break;
		case '"': result += "\\\""; break;
		case '\t': result += "\\t"; break;
		case '\r': result += "\\r"; break;
		case '\n': result += "\\n"; break;
		default:
			const auto code = static_cast<unsigned char>(c);
			if (code < 0x20 || code == 0x7f) {
				result += "\\u00" + QByteArray::number(code, 16).rightJustified(2, '0');
			} else {
				result += c;
			}
		}
	}
	return result + quote;
}

[[nodiscard]] QByteArray SpellKey(const QString &key) {
	const auto bytes = key.toUtf8();
	return !bytes.isEmpty() && std::all_of(bytes.begin(), bytes.end(), BareKey)
		? bytes : Quote(key);
}

[[nodiscard]] QByteArray DottedKey(
		const SettingAddress &address,
		size_t first) {
	auto result = QByteArray();
	for (auto i = first; i < address.size(); ++i) {
		const auto key = std::get_if<QString>(&address[i]);
		if (!key) return {};
		if (i != first) result += '.';
		result += SpellKey(*key);
	}
	return result;
}

[[nodiscard]] std::vector<const Statement*> InlineEntries(
		const Document &document,
		const SettingAddress &container) {
	auto result = std::vector<const Statement*>();
	for (const auto &[path, entry] : document.assignments) {
		if (entry.container == container) result.push_back(&entry);
	}
	std::sort(result.begin(), result.end(), [](const auto a, const auto b) {
		return a->body.begin < b->body.begin;
	});
	return result;
}

[[nodiscard]] Range RemoveLine(const Document &document, Range range) {
	if (range.end == document.bytes.size() && !document.bytes.endsWith('\n')
		&& range.begin > document.bom() && document.bytes[range.begin - 1] == '\n') {
		--range.begin;
		if (range.begin > document.bom() && document.bytes[range.begin - 1] == '\r') {
			--range.begin;
		}
	}
	return range;
}

[[nodiscard]] Range RemoveAssignment(const Document &document, const Statement &entry) {
	const auto parent = document.find(entry.container);
	if (parent->kind != Kind::InlineTable) return RemoveLine(document, entry.line);
	const auto peers = InlineEntries(document, entry.container);
	const auto at = std::find(peers.begin(), peers.end(), &entry);
	if (std::next(at) != peers.end()) return { entry.body.begin, (*std::next(at))->body.begin };
	if (at != peers.begin()) return { (*std::prev(at))->body.end, entry.body.end };
	return entry.body;
}

void EraseAssignment(toml::table &tree, SettingAddress path, const SettingAddress &container) {
	while (path.size() > container.size()) {
		const auto key = std::get<QString>(path.back()).toUtf8();
		path.pop_back();
		const auto table = Find(tree, path)->as_table();
		table->erase(View(key));
		if (!table->empty()) break;
	}
}

[[nodiscard]] Patch InsertLines(const Document &document, qsizetype at, QByteArray text) {
	const auto newline = document.eol(at);
	const auto preceding = at > document.bom() && document.bytes[at - 1] != '\n';
	const auto following = at < document.bytes.size() || document.bytes.endsWith('\n');
	if (preceding) text.prepend(newline);
	if (following) text.append(newline);
	return { { at, at }, std::move(text) };
}

[[nodiscard]] std::optional<Patch> InsertAssignment(
		const Document &document,
		const SettingAddress &container,
		QByteArray assignment) {
	const auto node = document.find(container);
	if (node->kind == Kind::InlineTable) {
		const auto entries = InlineEntries(document, container);
		if (entries.empty()) {
			const auto at = node->token->end - 1;
			return Patch{ { at, at }, std::move(assignment) };
		}
		const auto at = entries.back()->body.end;
		return Patch{ { at, at }, ", " + assignment };
	}
	auto at = container.empty() ? document.bom() : qsizetype(-1);
	for (const auto &statement : document.statements) {
		if ((statement.header && statement.address == container)
			|| (!statement.header && statement.container == container)) {
			at = statement.line.end;
		}
	}
	return at < 0 ? std::nullopt : std::make_optional(InsertLines(document, at, assignment));
}

[[nodiscard]] SettingAddress PhysicalParent(
		const Document &document,
		SettingAddress address) {
	while (!address.empty()) {
		address.pop_back();
		const auto node = document.find(address);
		if (node && (node->kind == Kind::InlineTable || node->kind == Kind::TableHeader
			|| node->kind == Kind::ArrayTableHeader)) {
			return address;
		}
	}
	return {};
}

[[nodiscard]] bool SetAssignment(
		toml::table &tree,
		const SettingAddress &address,
		const SettingAddress &container,
		const toml::node &value) {
	auto table = Find(tree, container)->as_table();
	const auto inLine = table->is_inline();
	for (auto i = container.size(); i < address.size(); ++i) {
		const auto key = std::get_if<QString>(&address[i]);
		if (!key) return false;
		const auto name = key->toUtf8();
		if (i == address.size() - 1) {
			table->insert_or_assign(View(name), value);
			return true;
		}
		auto child = table->get(View(name));
		if (!child) {
			auto nested = toml::table();
			nested.is_inline(inLine);
			table->insert(View(name), std::move(nested));
			child = table->get(View(name));
		}
		table = child->as_table();
		if (!table) return false;
	}
	return false;
}

[[nodiscard]] bool ValidChoice(SettingId id, const QString &value) {
	switch (id) {
	case SettingId::PresetStories: return bool(ParseStoryPolicy(value));
	case SettingId::EntryStories: return bool(ParseStoryMode(value));
	case SettingId::ShowMode: return bool(ParseShowMode(value));
	case SettingId::FolderInclude: return bool(ParseFolderInclude(value));
	case SettingId::RulesetMode: return bool(ParseRulesetMode(value));
	case SettingId::AfterCloseStyle: return bool(ParseRecentStyle(value));
	case SettingId::AppliesTo: return bool(ParseRecentScope(value));
	case SettingId::HideScope: return bool(ParseHideScope(value));
	case SettingId::BudgetMode: return bool(ParseBudgetMode(value));
	case SettingId::Voice:
	case SettingId::Round:
	case SettingId::SetVoice:
	case SettingId::SetRound: return bool(ParseMediaReplyMode(value));
	case SettingId::AfterVoice:
		return value == u"resume_music"_q || value == u"unheard"_q || value == u"all_following"_q;
	default: return false;
	}
}

[[nodiscard]] bool ValidScalar(const SettingDescriptor &descriptor, const SettingScalar &value) {
	if (const auto integer = std::get_if<int64>(&value)) {
		const auto id = descriptor.id;
		return descriptor.codec == SettingCodec::Integer
			&& *integer <= (id == SettingId::Version ? kHighestSettingsVersion : INT_MAX)
			&& *integer >= (id == SettingId::Version ? 1
				: id == SettingId::ReadyTimeout ? kPeekReadyTimeoutMinimumSeconds : 0);
	}
	if (std::holds_alternative<bool>(value)) return descriptor.codec == SettingCodec::Boolean;
	const auto &text = std::get<QString>(value);
	if (!text.isValidUtf16()) return false;
	switch (descriptor.codec) {
	case SettingCodec::String:
		if (descriptor.id == SettingId::ReplyText) return text.size() <= 4096 && !text.trimmed().isEmpty();
		return descriptor.fallback != "@required" || !text.trimmed().isEmpty();
	case SettingCodec::Time: return bool(ParseTimeOfDay(text));
	case SettingCodec::Choice: return ValidChoice(descriptor.id, text);
	case SettingCodec::Duration: {
		const auto seconds = ParseDuration(text);
		if (!seconds) return false;
		switch (descriptor.id) {
		case SettingId::SeekStep: return *seconds == 5 || *seconds == 10 || *seconds == 15 || *seconds == 30;
		case SettingId::RoundJournal: return *seconds == 0 || *seconds == 1 || *seconds == 2 || *seconds == 5;
		case SettingId::BinKeep: return *seconds == 0 || *seconds >= 3600;
		case SettingId::LongNudge: return *seconds == 0 || *seconds >= 60;
		default: return true;
		}
	}
	default: return false;
	}
}

[[nodiscard]] QByteArray SpellScalar(const SettingScalar &value, const QByteArray &style) {
	if (const auto flag = std::get_if<bool>(&value)) return *flag ? "true" : "false";
	if (const auto integer = std::get_if<int64>(&value)) {
		return QByteArray::number(qlonglong(*integer));
	}
	return Quote(std::get<QString>(value), style);
}

} // namespace

SettingsSourceMap MapSettingsSource(const QByteArray &bytes) {
	const auto document = Document(bytes);
	auto result = SettingsSourceMap{ Revision(bytes), {},
		document.error, document.line, document.column };
	if (!result.ok()) return result;
	for (const auto &[address, info] : document.nodes) {
		if (address.empty()) continue;
		const auto descriptor = FindSettingDescriptor(address);
		result.nodes.push_back({
			address, info.kind,
			descriptor ? std::make_optional(descriptor->id) : std::nullopt,
			info.token, info.key,
			int(info.node->source().begin.line),
			int(info.node->source().begin.column),
		});
	}
	std::stable_sort(result.nodes.begin(), result.nodes.end(), [](const auto &a, const auto &b) {
		return std::pair(a.line, a.column) < std::pair(b.line, b.column);
	});
	return result;
}

SettingsEditResult EditSettingScalar(
		const QByteArray &current,
		const QByteArray &expectedRevision,
		const SettingAddress &address,
		const std::optional<SettingScalar> &value) {
	if (Revision(current) != expectedRevision) {
		return { current, Status::StaleRevision, address, u"The settings bytes changed after review."_q };
	}
	const auto document = Document(current);
	if (!document.error.isEmpty()) {
		return Fail(document, address, document.unsupported ? Status::Unsupported : Status::InvalidSource,
			document.error);
	}
	const auto descriptor = FindSettingDescriptor(address);
	if (!descriptor || descriptor->codec == SettingCodec::Table
		|| descriptor->codec == SettingCodec::Retired || descriptor->codec == SettingCodec::Future
		|| (value && descriptor->codec == SettingCodec::Array)) {
		return Fail(document, address, Status::Unsupported, u"The path has no scalar edit operation."_q);
	}
	const auto previous = document.find(address);
	const auto assignment = document.assignment(address);
	if (previous && (previous->node->is_table()
		|| (previous->node->is_array() && descriptor->codec != SettingCodec::Array))) {
		return Fail(document, address, Status::Unsupported,
			u"The stored value has descendants. Review a structural edit to replace it."_q);
	}
	auto expected = toml::table(document.tree);
	if (!value) {
		if (descriptor->fallback == "@required") {
			return Fail(document, address, Status::InvalidValue, u"This field is required."_q);
		}
		if (!previous) return { current, Status::Unchanged, address, {} };
		if (!assignment) {
			return Fail(document, address, Status::Unsupported, u"The assignment is not a single source span."_q);
		}
		EraseAssignment(expected, address, assignment->container);
		return Verify(document, address, expected, { { RemoveAssignment(document, *assignment), {} } });
	}
	if (!ValidScalar(*descriptor, *value)) {
		return Fail(document, address, Status::InvalidValue, u"The value is outside this setting's input domain."_q);
	}
	if (previous && !assignment) {
		return Fail(document, address, Status::Unsupported, u"The assignment is not a single source span."_q);
	}
	const auto spelling = SpellScalar(*value,
		previous && previous->token ? Slice(current, *previous->token) : QByteArray());
	const auto parsed = toml::parse(View("value = " + spelling));
	if (!parsed) {
		return Fail(document, address, Status::InvalidValue, u"The value cannot be encoded as TOML."_q);
	}
	const auto &node = *parsed.table().get("value");
	// Verify the string against the typed intent even if a quoted spelling
	// happens to parse (for example a multiline literal's first newline).
	if (const auto text = std::get_if<QString>(&*value);
		text && (!node.is_string() || Text(node.as_string()->get()) != *text)) {
		return Fail(document, address, Status::InvalidValue, u"The value cannot be encoded losslessly."_q);
	}
	if (previous && SameNode(*previous->node, node)) return { current, Status::Unchanged, address, {} };
	const auto container = assignment ? assignment->container : PhysicalParent(document, address);
	if (!SetAssignment(expected, address, container, node)) {
		return Fail(document, address, Status::Unsupported, u"The setting has a conflicting or missing parent."_q);
	}
	const auto patch = assignment ? std::make_optional(Patch{ *previous->token, spelling })
		: InsertAssignment(document, container, DottedKey(address, container.size()) + " = " + spelling);
	if (!patch) {
		return Fail(document, address, Status::Unsupported, u"No proven assignment position for this path."_q);
	}
	return Verify(document, address, expected, { *patch });
}

} // namespace Purple
