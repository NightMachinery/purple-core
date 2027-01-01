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
#include <limits>
#include <map>
#include <set>
#include <span>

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
		// Decode with the same grammar as the file, including escaped key
		// characters and a literal U+FEFF at the beginning of a quoted name.
		const auto parsed = toml::parse(View("[" + Slice(bytes, { begin, result.end }) + "]"));
		if (!parsed) return std::nullopt;
		auto table = &parsed.table();
		while (table->size() == 1) {
			const auto &[key, value] = *table->begin();
			result.decoded.push_back(Text(key.str()));
			table = value.as_table();
			if (!table) return std::nullopt;
		}
		if (!table->empty() || result.decoded.size() != result.tokens.size()) return std::nullopt;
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

[[nodiscard]] std::optional<QByteArray> PatchedBytes(
		const QByteArray &bytes,
		Range source,
		std::vector<Patch> patches) {
	std::stable_sort(patches.begin(), patches.end(), [](const auto &a, const auto &b) {
		return a.range.begin < b.range.begin;
	});
	auto result = QByteArray();
	result.reserve(source.end - source.begin);
	auto at = source.begin;
	for (const auto &[range, text] : patches) {
		if (range.begin < at || range.end < range.begin || range.end > source.end) {
			return std::nullopt;
		}
		result.append(bytes.constData() + at, range.begin - at);
		result.append(text);
		at = range.end;
	}
	result.append(bytes.constData() + at, source.end - at);
	return result;
}

[[nodiscard]] SettingsEditResult Verify(
		const Document &document,
		const SettingAddress &address,
		const toml::table &expected,
		std::vector<Patch> patches) {
	auto result = PatchedBytes(document.bytes, { 0, document.bytes.size() }, std::move(patches));
	if (!result) {
		return Fail(document, address, Status::VerificationFailed,
			u"Splice ranges overlap or exceed the source."_q);
	}
	if (*result == document.bytes) return { document.bytes, Status::Unchanged, address, {} };
	const auto parsed = toml::parse(View(*result));
	if (!Utf8(*result) || !parsed || !SameNode(parsed.table(), expected)) {
		return Fail(document, address, Status::VerificationFailed,
			u"The candidate did not reparse to the intended TOML tree."_q);
	}
	return { std::move(*result), Status::Changed, address, {} };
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
	if (!node) return std::nullopt;
	if (node->kind == Kind::InlineTable) {
		if (!node->token) return std::nullopt;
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
	case SettingId::TimePulseBoldness: return bool(ParseTimePulseBoldness(value));
	case SettingId::AfterVoice:
		return value == u"resume_music"_q || value == u"unheard"_q || value == u"all_following"_q;
	case SettingId::ArchiveTimedDownload:
	case SettingId::ArchiveDirectTimed:
	case SettingId::ArchiveBotTimed:
	case SettingId::ArchiveGroupTimed:
	case SettingId::ArchiveChannelTimed:
		return value == u"off"_q || value == u"on_open"_q;
	default: return false;
	}
}

[[nodiscard]] bool ValidScalar(const SettingDescriptor &descriptor, const SettingScalar &value) {
	if (const auto integer = std::get_if<int64>(&value)) {
		const auto id = descriptor.id;
		if (id == SettingId::TimePulseBreaths) {
			return *integer >= 1 && *integer <= 5;
		}
		if (id == SettingId::TimePulseStrength) {
			return *integer == 0 || *integer == 1;
		}
		if (id == SettingId::HintBadgeOpacity) {
			return *integer >= 60 && *integer <= 100;
		}
		if (id == SettingId::HintTimeout) {
			return *integer >= 0 && *integer <= 3600;
		}
		return descriptor.codec == SettingCodec::Integer
			&& *integer <= (id == SettingId::Version ? kHighestSettingsVersion : INT_MAX)
			&& *integer >= (id == SettingId::Version ? 1
				: id == SettingId::ReadyTimeout ? kPeekReadyTimeoutMinimumSeconds : 0);
	}
	if (const auto real = std::get_if<double>(&value)) {
		return descriptor.id == SettingId::TimePulseStrength && *real >= 0. && *real <= 1.;
	}
	if (std::holds_alternative<bool>(value)) return descriptor.codec == SettingCodec::Boolean;
	const auto &text = std::get<QString>(value);
	if (!text.isValidUtf16()) return false;
	switch (descriptor.codec) {
	case SettingCodec::String:
		if (descriptor.id == SettingId::TimePulseColor) return ValidTimePulseColor(text);
		if (descriptor.id == SettingId::FloatingRoundSize) {
			return bool(ParseFloatingRoundSize(text, FloatingRoundSizePlatform::Desktop));
		}
		if (descriptor.id == SettingId::FloatingRoundSizeMobile) {
			return bool(ParseFloatingRoundSize(text, FloatingRoundSizePlatform::Mobile));
		}
		if (descriptor.id == SettingId::ReplyText) return text.size() <= 4096 && !text.trimmed().isEmpty();
		return descriptor.fallback != "@required" || !text.trimmed().isEmpty();
	case SettingCodec::Time: return bool(ParseTimeOfDay(text));
	case SettingCodec::Choice: return ValidChoice(descriptor.id, text);
	case SettingCodec::Duration: {
		const auto seconds = ParseDuration(text);
		if (!seconds) return false;
		switch (descriptor.id) {
		case SettingId::TimePulseInterval:
		case SettingId::TimePulseDuration:
		case SettingId::TimePulseIdleAfter:
		case SettingId::TimePulseResetAfter: return *seconds > 0;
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
	if (const auto real = std::get_if<double>(&value)) {
		return QByteArray::number(*real, 'g', std::numeric_limits<double>::max_digits10);
	}
	return Quote(std::get<QString>(value), style);
}

[[nodiscard]] SettingsEditResult ResetArrayTables(
	const Document &document, const SettingAddress &address);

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
			if (descriptor->codec == SettingCodec::Array && previous->node->is_array()
				&& ArrayOfTables(*previous->node->as_array())) {
				return ResetArrayTables(document, address);
			}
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

namespace {

[[nodiscard]] std::optional<SettingsEditResult> CheckEdit(
		const Document &document,
		const QByteArray &revision,
		const SettingAddress &address) {
	if (Revision(document.bytes) != revision) {
		return Fail(document, address, Status::StaleRevision, u"The settings bytes changed after review."_q);
	}
	if (!document.error.isEmpty()) {
		return Fail(document, address, document.unsupported ? Status::Unsupported : Status::InvalidSource,
			document.error);
	}
	return std::nullopt;
}

using Op = SettingsCollectionOp;

[[nodiscard]] QByteArray ValueSpelling(
		const SettingsArrayValue &value,
		const QByteArray &style) {
	return std::visit([&](const auto &item) {
		using T = std::decay_t<decltype(item)>;
		if constexpr (std::is_same_v<T, QByteArray>) {
			return item.trimmed();
		} else {
			return SpellScalar(SettingScalar(item), style);
		}
	}, value);
}

// Accept exactly one token. Leading/trailing comments or another assignment
// would allow the fragment to capture bytes beyond the edited slot.
struct Fragment {
	explicit Fragment(const QByteArray &token)
	: bytes("value = " + token), document(bytes) {
		// A valid token owns the entire fragment. The synthetic document must
		// have exactly its one assignment, even if extra text parses as TOML.
		if (document.error.isEmpty() && document.tree.size() == 1
			&& document.statements.size() == 1) {
			const auto info = document.find({ u"value"_q });
			if (info && info->token == Range{ 8, bytes.size() }) node = info->node;
		}
	}
	QByteArray bytes;
	Document document;
	const toml::node *node = nullptr;
};

[[nodiscard]] bool ArrayValueAllowed(SettingId id, const toml::node &node) {
	const auto string = node.as_string();
	const auto text = string ? Text(string->get()) : QString();
	switch (id) {
	case SettingId::Members:
	case SettingId::PresetPins:
	case SettingId::SuggestionPins:
	case SettingId::ViewPins: return node.is_integer();
	case SettingId::Kinds: return string && bool(ParseChatKind(text));
	case SettingId::TimePulseCycle: return string && bool(ParseTimePulseLevel(text));
	case SettingId::RuleDays: return string && bool(ParseWeekday(text));
	case SettingId::MediaPeers: {
		const auto peer = ParsePeerToken(text);
		return peer && peer->kind != PeerTokenKind::Self;
	}
	case SettingId::PreviewAlways: {
		if (!string) return false;
		const auto settings = ParseSettings(u"notifications.preview_always = [%1]"_q.arg(
			Text(Quote(text).toStdString())), {});
		return settings.ok() && settings.warnings.empty();
	}
	case SettingId::ListSetOrder:
	case SettingId::PresetListOrder:
	case SettingId::ViewListOrder:
	case SettingId::FolderSetOrder:
	case SettingId::PresetFolders:
		return (string && bool(SpreadReference(text))) || node.is_table();
	case SettingId::Views:
	case SettingId::FlatRules:
	case SettingId::Rulesets:
	case SettingId::NestedRules:
	case SettingId::Budgets:
	case SettingId::WorldClocks: return node.is_table();
	default: return false;
	}
}

struct ArraySlot {
	Range value;
	qsizetype comma = -1;
	Range comment;
	qsizetype lineBegin = 0;
	qsizetype next = 0;
	bool ownLine = false;
};

[[nodiscard]] qsizetype BeginningOfLine(const Document &document, qsizetype offset) {
	const auto previous = offset ? document.bytes.lastIndexOf('\n', offset - 1) : -1;
	return std::max(previous + 1, document.bom());
}

[[nodiscard]] std::optional<std::vector<ArraySlot>> ArraySlots(
		const Document &document,
		const SettingAddress &address,
		Range token,
		size_t size) {
	auto positions = std::vector<ArraySlot>();
	const auto close = token.end - 1;
	if (document.bytes[token.begin] != '[' || document.bytes[close] != ']') return std::nullopt;
	for (size_t i = 0; i != size; ++i) {
		auto item = address;
		item.emplace_back(i);
		const auto location = document.find(item);
		if (!location || !location->token) return std::nullopt;
		const auto body = *location->token;
		if (body.begin <= token.begin || body.end > close) return std::nullopt;
		const auto after = document.hspace(body.end);
		const auto hasComma = after < close && document.bytes[after] == ',';
		const auto suffix = hasComma ? after + 1 : body.end;
		const auto mark = document.hspace(suffix);
		auto comment = Range{ suffix, suffix };
		if (mark < close && document.bytes[mark] == '#') {
			auto end = document.lineEnd(mark);
			if (end > close) return std::nullopt;
			while (end > mark && (Horizontal(document.bytes[end - 1])
				|| document.bytes[end - 1] == '\n' || document.bytes[end - 1] == '\r')) --end;
			comment.end = end;
		}
		auto next = close;
		if (i + 1 < size) {
			item.back() = i + 1;
			const auto upcoming = document.find(item);
			if (!upcoming || !upcoming->token) return std::nullopt;
			next = upcoming->token->begin;
			if (!hasComma || after >= next) return std::nullopt;
		} else if (!hasComma && document.trivia(body.end) != close) {
			// A comma that starts a later line needs its own ownership proof.
			return std::nullopt;
		}
		const auto lineBegin = BeginningOfLine(document, body.begin);
		const auto ownLine = document.hspace(lineBegin) == body.begin
			&& document.lineEnd(body.end) <= next;
		positions.push_back({ body, hasComma ? after : -1, comment, lineBegin, next, ownLine });
	}
	return positions;
}

[[nodiscard]] bool CommentFits(const Document &document, const ArraySlot &slot) {
	const auto newline = document.bytes.indexOf('\n', slot.comment.begin);
	return newline >= 0 && newline < slot.next;
}

[[nodiscard]] std::vector<Patch> RemoveArraySlot(
		const Document &document,
		const std::vector<ArraySlot> &positions,
		size_t index) {
	const auto &slot = positions[index];
	const auto before = index ? positions[index - 1].comma : -1;
	if (slot.ownLine) {
		auto patches = std::vector<Patch>{{ { slot.lineBegin, document.lineEnd(slot.value.end) }, {} }};
		if (slot.comma < 0 && before >= 0) patches.push_back({ { before, before + 1 }, {} });
		return patches;
	}
	if (slot.comma >= 0) {
		const auto end = document.hspace(std::max(slot.comma + 1, slot.comment.end));
		return { { { slot.value.begin, end }, {} } };
	}
	if (before >= 0 && document.hspace(before + 1) == slot.value.begin) {
		return { { { before, std::max(slot.value.end, slot.comment.end) }, {} } };
	}
	auto patches = std::vector<Patch>{ { { slot.value.begin,
		std::max(slot.value.end, slot.comment.end) }, {} } };
	if (before >= 0) patches.push_back({ { before, before + 1 }, {} });
	return patches;
}

struct ArrayItemText {
	QByteArray value;
	QByteArray comment;
};

[[nodiscard]] std::optional<std::vector<Patch>> AppendArraySlots(
		const Document &document,
		const std::vector<ArraySlot> &positions,
		Range array,
		std::span<const ArrayItemText> items) {
	const auto close = array.end - 1;
	const auto closeLine = BeginningOfLine(document, close);
	const auto last = positions.empty() ? nullptr : &positions.back();
	const auto trailingComma = last && last->comma >= 0;
	auto text = QByteArray();
	if (closeLine > array.begin && document.hspace(closeLine) == close) {
		const auto indent = last && document.hspace(last->lineBegin) == last->value.begin
			? Slice(document.bytes, { last->lineBegin, last->value.begin })
			: Slice(document.bytes, { closeLine, close }) + "  ";
		const auto newline = document.eol(closeLine);
		for (size_t i = 0; i != items.size(); ++i) {
			text += indent + items[i].value;
			if (trailingComma || i + 1 != items.size()) text += ',';
			text += items[i].comment + newline;
		}
		auto patches = std::vector<Patch>();
		if (last && !trailingComma) {
			patches.push_back({ { last->value.end, last->value.end }, "," });
		}
		patches.push_back({ { closeLine, closeLine }, std::move(text) });
		return patches;
	}
	for (const auto &item : items) {
		if (!item.comment.isEmpty()) return std::nullopt;
		if (!text.isEmpty()) text += ", ";
		text += item.value;
	}
	const auto at = !last ? close : trailingComma ? last->comma + 1 : last->value.end;
	if (trailingComma) {
		text.prepend(' ');
		text.append(',');
	} else if (last) {
		text.prepend(", ");
	}
	return std::vector<Patch>{ { { at, at }, std::move(text) } };
}

[[nodiscard]] std::optional<std::vector<Patch>> InsertArraySlot(
		const Document &document,
		const std::vector<ArraySlot> &positions,
		Range array,
		size_t index,
		const QByteArray &value,
		const QByteArray &comment) {
	if (index == positions.size()) {
		const auto item = ArrayItemText{ value, comment };
		return AppendArraySlots(document, positions, array, { &item, 1 });
	}
	const auto &slot = positions[index];
	if (document.hspace(slot.lineBegin) == slot.value.begin) {
		const auto indent = Slice(document.bytes, { slot.lineBegin, slot.value.begin });
		return std::vector<Patch>{ { { slot.lineBegin, slot.lineBegin },
			indent + value + "," + comment + document.eol(slot.lineBegin) } };
	}
	if (!comment.isEmpty()) return std::nullopt;
	return std::vector<Patch>{ { { slot.value.begin, slot.value.begin }, value + ", " } };
}

[[nodiscard]] std::vector<size_t> MoveOrder(size_t size, size_t from, size_t to) {
	auto result = std::vector<size_t>();
	for (size_t i = 0; i != size; ++i) if (i != from) result.push_back(i);
	result.insert(result.begin() + to, from);
	return result;
}

void MoveArrayValue(toml::array &array, size_t from, size_t to) {
	auto copy = toml::array();
	copy.push_back(*array.get(from));
	array.erase(array.cbegin() + from);
	array.insert(array.cbegin() + to, *copy.get(0));
}

[[nodiscard]] bool UniqueRecordName(
		const toml::array &array,
		SettingId id,
		const QString &name) {
	if (name.trimmed().isEmpty() || !name.isValidUtf16()) return false;
	for (const auto &node : array) {
		const auto record = node.as_table();
		const auto key = record ? record->get_as<std::string>("name") : nullptr;
		if (key) {
			const auto text = Text(key->get());
			if (!(id == SettingId::Rulesets ? text.trimmed() : text)
					.compare(id == SettingId::Rulesets ? name.trimmed() : name, Qt::CaseInsensitive)) {
				return false;
			}
		}
	}
	return true;
}

[[nodiscard]] bool NeedsRecordName(SettingId id) {
	return id == SettingId::Views || id == SettingId::Rulesets;
}

[[nodiscard]] std::optional<QByteArray> CloneInlineRecord(
		const QByteArray &original,
		const QString &name) {
	const auto fragment = Fragment(original);
	if (!fragment.node || !fragment.node->is_table()) return std::nullopt;
	const auto &doc = fragment.document;
	const auto parent = SettingAddress{ u"value"_q };
	auto target = parent;
	target.emplace_back(u"name"_q);
	auto text = fragment.bytes;
	if (const auto location = doc.find(target)) {
		if (!location->token || !location->node->is_string()) return std::nullopt;
		const auto [begin, end] = *location->token;
		text.replace(begin, end - begin, Quote(name, Slice(text, *location->token)));
	} else {
		const auto patch = InsertAssignment(doc, parent, "name = " + Quote(name));
		if (!patch) return std::nullopt;
		text.insert(patch->range.begin, patch->text);
	}
	return text.mid(8);
}

[[nodiscard]] SettingsEditResult EditInlineArray(
		const Document &doc,
		const SettingAddress &address,
		const SettingDescriptor &descriptor,
		const SettingsArrayEdit &edit,
		const LocatedNode &location,
		const toml::array &original) {
	const auto positions = ArraySlots(doc, address, *location.token, original.size());
	if (!positions) {
		return Fail(doc, address, Status::Unsupported, u"Array delimiters or comment ownership could not be proved."_q);
	}
	auto expected = toml::table(doc.tree);
	auto &array = *Find(expected, address)->as_array();
	const auto index = edit.index;
	if (edit.operation == Op::Move) {
		const auto order = MoveOrder(array.size(), index, edit.destination);
		auto patches = std::vector<Patch>();
		for (size_t i = 0; i != order.size(); ++i) {
			if (order[i] == i) continue;
			const auto &from = (*positions)[order[i]];
			const auto &to = (*positions)[i];
			const auto comment = Slice(doc.bytes, from.comment);
			if (!comment.isEmpty() && !CommentFits(doc, to)) {
				return Fail(doc, address, Status::Unsupported,
					u"Moving this line comment would consume another token."_q);
			}
			patches.push_back({ to.value, Slice(doc.bytes, from.value) });
			patches.push_back({ to.comment, comment });
		}
		MoveArrayValue(array, index, edit.destination);
		return Verify(doc, address, expected, std::move(patches));
	}
	if (edit.operation == Op::Erase) {
		array.erase(array.cbegin() + index);
		return Verify(doc, address, expected, RemoveArraySlot(doc, *positions, index));
	}
	const auto replacing = edit.operation == Op::Replace;
	const auto duplicating = edit.operation == Op::Duplicate;
	auto spelling = duplicating ? Slice(doc.bytes, (*positions)[index].value)
		: ValueSpelling(edit.value, replacing ? Slice(doc.bytes, (*positions)[index].value) : QByteArray());
	if (duplicating && NeedsRecordName(descriptor.id)) {
		const auto renamed = CloneInlineRecord(spelling, *edit.duplicateName);
		if (!renamed) return Fail(doc, address, Status::Unsupported, u"The record name has no proven edit span."_q);
		spelling = *renamed;
	}
	const auto fragment = Fragment(spelling);
	if (!fragment.node || (!duplicating && !ArrayValueAllowed(descriptor.id, *fragment.node))) {
		return Fail(doc, address, Status::InvalidValue, u"Expected one TOML value accepted by this array."_q);
	}
	if (replacing) {
		if (SameNode(*array.get(index), *fragment.node)) {
			return { doc.bytes, Status::Unchanged, address, {} };
		}
		array.replace(array.cbegin() + index, *fragment.node);
		return Verify(doc, address, expected, { { (*positions)[index].value, spelling } });
	}
	const auto at = duplicating ? edit.destination : index;
	const auto comment = duplicating ? Slice(doc.bytes, (*positions)[index].comment) : QByteArray();
	const auto patches = InsertArraySlot(doc, *positions, *location.token, at, spelling, comment);
	if (!patches) {
		return Fail(doc, address, Status::Unsupported, u"No proven insertion slot for this item and its comment."_q);
	}
	array.insert(array.cbegin() + at, *fragment.node);
	return Verify(doc, address, expected, *patches);
}

} // namespace

namespace {

using Statements = std::vector<const Statement*>;

[[nodiscard]] Statements OwnedStatements(const Document &doc, const SettingAddress &address) {
	auto result = Statements();
	for (const auto &statement : doc.statements) {
		if (StartsWith(statement.address, address)) result.push_back(&statement);
	}
	return result;
}

[[nodiscard]] std::vector<Patch> RemoveStatements(
		const Document &doc, const Statements &owned, bool trimTail = true) {
	auto patches = std::vector<Patch>();
	for (const auto *entry : owned) {
		if (!patches.empty() && patches.back().range.end == entry->line.begin) {
			patches.back().range.end = entry->line.end;
		} else {
			patches.push_back({ entry->line, {} });
		}
	}
	if (trimTail && !patches.empty()) patches.back().range = RemoveLine(doc, patches.back().range);
	return patches;
}

SettingsEditResult ResetArrayTables(const Document &doc, const SettingAddress &address) {
	const auto owned = OwnedStatements(doc, address);
	if (owned.empty()) {
		return Fail(doc, address, Status::Unsupported, u"The array has no proven group of statements."_q);
	}
	auto expected = toml::table(doc.tree);
	EraseAssignment(expected, address, PhysicalParent(doc, address));
	return Verify(doc, address, expected, RemoveStatements(doc, owned));
}

[[nodiscard]] QByteArray FitStatement(
		const Document &doc, Range slot, QByteArray text) {
	if (text.isEmpty()) return text;
	if (slot.end == doc.bytes.size() && !doc.bytes.endsWith('\n')) {
		if (text.endsWith("\r\n")) text.chop(2);
		else if (text.endsWith('\n')) text.chop(1);
	} else if (!text.endsWith('\n')) {
		text.append(doc.eol(slot.begin));
	}
	return text;
}

[[nodiscard]] std::vector<Patch> PermuteStatements(
		const Document &doc,
		const std::vector<Statements> &groups,
		const std::vector<size_t> &order) {
	auto patches = std::vector<Patch>();
	for (size_t i = 0; i != groups.size(); ++i) {
		if (order[i] == i) continue;
		const auto &old = groups[i];
		const auto &incoming = groups[order[i]];
		for (size_t j = 0; j != old.size(); ++j) {
			const auto range = old[j]->line;
			auto text = QByteArray();
			const auto limit = (j + 1 == old.size()) ? incoming.size()
				: std::min(j + 1, incoming.size());
			for (auto k = j; k < limit; ++k) {
				if (!text.isEmpty() && !text.endsWith('\n')) text += doc.eol(range.begin);
				text += Slice(doc.bytes, incoming[k]->line);
			}
			patches.push_back({ range, FitStatement(doc, range, std::move(text)) });
		}
	}
	return patches;
}

// Interleaved comments and unrelated statements stay at their original
// positions. A group owns its header and every statement below its decoded
// address, even when another object's header appears between two descendants.
[[nodiscard]] QByteArray CopyStatements(
		const Document &doc,
		const Statements &items,
		const std::vector<Patch> &rename) {
	auto result = QByteArray();
	for (const auto *item : items) {
		auto line = Slice(doc.bytes, item->line);
		for (const auto &[range, text] : rename) {
			if (range.begin >= item->line.begin && range.end <= item->line.end) {
				line.replace(range.begin - item->line.begin, range.end - range.begin, text);
				break;
			}
		}
		if (!result.isEmpty() && !result.endsWith('\n')) result += doc.eol(item->line.begin);
		result += line;
	}
	if (result.endsWith("\r\n")) result.chop(2);
	else if (result.endsWith('\n')) result.chop(1);
	return result;
}

[[nodiscard]] std::vector<Patch> PermuteBlocks(
		const Document &doc,
		const std::vector<Statements> &groups,
		const std::vector<size_t> &order) {
	auto patches = std::vector<Patch>();
	for (size_t i = 0; i != groups.size(); ++i) {
		if (order[i] == i) continue;
		auto removed = RemoveStatements(doc, groups[i], false);
		removed.front().text = FitStatement(doc, removed.front().range,
			CopyStatements(doc, groups[order[i]], {}));
		patches.insert(patches.end(), removed.begin(), removed.end());
	}
	return patches;
}

[[nodiscard]] QByteArray HeaderKey(const SettingAddress &address) {
	auto keys = SettingAddress();
	for (const auto &part : address) {
		if (std::holds_alternative<QString>(part)) keys.push_back(part);
	}
	return DottedKey(keys, 0);
}

[[nodiscard]] QByteArray RecordText(
		const Fragment &fragment, QByteArray header, const QByteArray &eol) {
	for (const auto *entry : InlineEntries(fragment.document, { u"value"_q })) {
		header += eol + Slice(fragment.bytes, entry->body);
	}
	return header;
}

[[nodiscard]] SettingsEditResult EditArrayTables(
		const Document &doc,
		const SettingAddress &address,
		const SettingDescriptor &descriptor,
		const SettingsArrayEdit &edit,
		const toml::array &original) {
	auto groups = std::vector<Statements>();
	for (size_t i = 0; i != original.size(); ++i) {
		auto element = address;
		element.emplace_back(i);
		auto owned = OwnedStatements(doc, element);
		if (owned.empty() || !owned.front()->header || owned.front()->address != element) {
			return Fail(doc, address, Status::Unsupported, u"The table record has no proven header span."_q);
		}
		groups.push_back(std::move(owned));
	}
	auto expected = toml::table(doc.tree);
	auto &array = *Find(expected, address)->as_array();
	const auto index = edit.index;
	if (edit.operation == Op::Move) {
		MoveArrayValue(array, index, edit.destination);
		const auto order = MoveOrder(groups.size(), index, edit.destination);
		auto moved = Verify(doc, address, expected, PermuteStatements(doc, groups, order));
		return moved.ok() ? moved : Verify(doc, address, expected, PermuteBlocks(doc, groups, order));
	}
	if (edit.operation == Op::Erase) {
		array.erase(array.cbegin() + index);
		auto patches = RemoveStatements(doc, groups[index]);
		if (array.empty()) {
			const auto container = PhysicalParent(doc, address);
			const auto key = DottedKey(address, container.size());
			const auto patch = InsertAssignment(doc, container, key + " = []");
			if (!patch) return Fail(doc, address, Status::Unsupported, u"No proven slot for the empty array."_q);
			// Merge an insertion on the boundary of a removed group. The last
			// group can own the separator immediately before that boundary.
			const auto at = patch->range.begin;
			const auto overlap = std::find_if(patches.begin(), patches.end(), [&](const auto &removed) {
				return removed.range.begin <= at && at < removed.range.end;
			});
			if (overlap == patches.end()) {
				patches.insert(patches.begin(), *patch);
			} else {
				overlap->text = FitStatement(doc, overlap->range,
					Slice(doc.bytes, { overlap->range.begin, at }) + patch->text);
			}
		}
		return Verify(doc, address, expected, std::move(patches));
	}
	const auto copying = edit.operation == Op::Duplicate;
	const auto replacing = edit.operation == Op::Replace;
	const auto ordinal = copying ? edit.destination : index;
	const auto at = ordinal < groups.size()
		? groups[ordinal].front()->line.begin : groups.back().back()->line.end;
	auto text = QByteArray();
	auto record = toml::table();
	if (copying) {
		record = toml::table(*original.get(index)->as_table());
		auto rename = std::vector<Patch>();
		if (NeedsRecordName(descriptor.id)) {
			auto name = address;
			name.emplace_back(index);
			name.emplace_back(u"name"_q);
			const auto info = doc.find(name);
			if (!info || !info->token || !info->node->is_string()) {
				return Fail(doc, address, Status::Unsupported, u"The cloned record needs a proven name field."_q);
			}
			rename.push_back({ *info->token, Quote(*edit.duplicateName, Slice(doc.bytes, *info->token)) });
			record.insert_or_assign("name", edit.duplicateName->toStdString());
		}
		text = CopyStatements(doc, groups[index], rename);
	} else {
		const auto fragment = Fragment(ValueSpelling(edit.value, {}));
		const auto table = fragment.node ? fragment.node->as_table() : nullptr;
		if (!table) {
			return Fail(doc, address, Status::InvalidValue, u"Expected one inline table for the new record."_q);
		}
		record = toml::table(*table);
		record.is_inline(false);
		if (replacing) {
			auto header = Slice(doc.bytes, groups[index].front()->line);
			if (header.endsWith("\r\n")) header.chop(2);
			else if (header.endsWith('\n')) header.chop(1);
			text = RecordText(fragment, std::move(header), doc.eol(at));
		} else {
			text = RecordText(fragment, "[[" + HeaderKey(address) + "]]", doc.eol(at));
		}
	}
	if (replacing) {
		if (SameNode(*array.get(index), record)) return { doc.bytes, Status::Unchanged, address, {} };
		array.replace(array.cbegin() + index, record);
		auto patches = RemoveStatements(doc, groups[index]);
		// Replacement preserves the original leading boundary, including in a
		// final block whose removal otherwise consumes the preceding newline.
		if (patches.front().range.begin < at) {
			text.prepend(Slice(doc.bytes, { patches.front().range.begin, at }));
		}
		patches.front().text = FitStatement(doc, patches.front().range, std::move(text));
		return Verify(doc, address, expected, std::move(patches));
	}
	array.insert(array.cbegin() + ordinal, record);
	return Verify(doc, address, expected, { InsertLines(doc, at, text) });
}

[[nodiscard]] bool IsNamedObject(SettingId id) {
	return id == SettingId::ListObject || id == SettingId::PresetObject
		|| id == SettingId::ListSetObject || id == SettingId::FolderSetObject
		|| id == SettingId::MediaSetObject;
}

[[nodiscard]] bool ValidObjectName(SettingId id, const QString &name) {
	if (!name.isValidUtf16()) return false;
	if (id == SettingId::ListObject) return !name.startsWith('*');
	if (id == SettingId::PresetObject) return !IsReservedPresetName(name);
	if (id == SettingId::ListSetObject || id == SettingId::FolderSetObject) {
		return SpreadReference(AllFoldersName()) != name;
	}
	return !name.trimmed().isEmpty() && name.size() <= 128
		&& std::none_of(name.begin(), name.end(), [](QChar c) {
			return c.unicode() < 0x20 || c.unicode() == 0x7f;
		});
}

[[nodiscard]] QByteArray Rekey(const Document &doc, Range key, const QString &value) {
	const auto old = Slice(doc.bytes, key);
	return old.startsWith('\'') || old.startsWith('"') ? Quote(value, old) : SpellKey(value);
}

[[nodiscard]] std::optional<std::vector<Patch>> RenameStatements(
		const Document &doc,
		const SettingAddress &object,
		const Statements &owned,
		const QString &newName) {
	auto result = std::vector<Patch>();
	for (const auto *entry : owned) {
		if (StartsWith(entry->container, object)) continue;
		if (object.size() <= entry->container.size()) return std::nullopt;
		const auto component = object.size() - 1 - entry->container.size();
		if (component >= entry->keys.size()) return std::nullopt;
		const auto key = entry->keys[component];
		result.push_back({ key, Rekey(doc, key, newName) });
	}
	return result;
}

[[nodiscard]] std::vector<SettingAddress> OrderedChildren(
		const Document &doc, const SettingAddress &parent) {
	auto ranked = std::vector<std::pair<qsizetype, SettingAddress>>();
	for (const auto &[address, node] : doc.nodes) {
		if (address.size() != parent.size() + 1 || !StartsWith(address, parent)) continue;
		// A wrong-shaped sibling is still a physical slot. Keep it anchored by
		// refusing a move through that slot if it cannot prove an object span.
		auto first = doc.bytes.size();
		for (const auto &[path, entry] : doc.assignments) {
			if (StartsWith(path, address)) first = std::min(first, entry.body.begin);
		}
		for (const auto &statement : doc.statements) {
			if (StartsWith(statement.address, address)) first = std::min(first, statement.body.begin);
		}
		ranked.emplace_back(first, address);
	}
	std::sort(ranked.begin(), ranked.end());
	auto result = std::vector<SettingAddress>();
	for (auto &entry : ranked) result.push_back(std::move(entry.second));
	return result;
}

[[nodiscard]] SettingsEditResult VerifyNamedOrder(
		const Document &doc,
		const SettingAddress &address,
		const SettingAddress &parent,
		const toml::table &expected,
		std::vector<Patch> patches,
		const std::vector<SettingAddress> &order) {
	auto result = Verify(doc, address, expected, std::move(patches));
	if (result.ok()) {
		const auto candidate = Document(result.bytes);
		if (!candidate.error.isEmpty() || OrderedChildren(candidate, parent) != order) {
			return Fail(doc, address, Status::VerificationFailed, u"The named objects did not move into the requested source order."_q);
		}
	}
	return result;
}

} // namespace

SettingsEditResult EditSettingArray(
		const QByteArray &current,
		const QByteArray &expectedRevision,
		const SettingAddress &address,
		const SettingsArrayEdit &edit) {
	const auto doc = Document(current);
	if (const auto failure = CheckEdit(doc, expectedRevision, address)) return *failure;
	const auto descriptor = FindSettingDescriptor(address);
	if (!descriptor || descriptor->codec != SettingCodec::Array || edit.operation == Op::Rename) {
		return Fail(doc, address, Status::Unsupported, u"The path or operation is not an editable array."_q);
	}
	const auto location = doc.find(address);
	const auto array = location ? location->node->as_array() : nullptr;
	if (!array && (location || edit.operation != Op::Insert)) {
		return Fail(doc, address, Status::Unsupported, u"The source has no array at this address."_q);
	}
	const auto size = array ? array->size() : 0;
	if (descriptor->id == SettingId::TimePulseCycle && size == 1 && edit.operation == Op::Erase) {
		return Fail(doc, address, Status::InvalidValue, u"The cycle needs at least one level."_q);
	}
	if ((edit.operation == Op::Insert ? edit.index > size : edit.index >= size)
		|| (edit.operation == Op::Move && edit.destination >= size)
		|| (edit.operation == Op::Duplicate && edit.destination > size)) {
		return Fail(doc, address, Status::InvalidValue, u"The array ordinal is outside the captured array."_q);
	}
	if (edit.operation == Op::Move && edit.index == edit.destination) {
		return { current, Status::Unchanged, address, {} };
	}
	if (edit.operation == Op::Duplicate && NeedsRecordName(descriptor->id)
		&& (!edit.duplicateName || !UniqueRecordName(*array, descriptor->id, *edit.duplicateName))) {
		return Fail(doc, address, Status::InvalidValue, u"Supply a new unique name for this copy."_q);
	}
	if (edit.operation == Op::Insert || edit.operation == Op::Replace) {
		if (const auto value = std::get_if<QString>(&edit.value); value && !value->isValidUtf16()) {
			return Fail(doc, address, Status::InvalidValue, u"The string contains invalid UTF-16."_q);
		}
	}
	if (array) {
		if (ArrayOfTables(*array)) return EditArrayTables(doc, address, *descriptor, edit, *array);
		if (!location->token) {
			return Fail(doc, address, Status::Unsupported, u"The array has no proven token span."_q);
		}
		return EditInlineArray(doc, address, *descriptor, edit, *location, *array);
	}
	const auto spelling = ValueSpelling(edit.value, {});
	const auto fragment = Fragment(spelling);
	if (!fragment.node || !ArrayValueAllowed(descriptor->id, *fragment.node)) {
		return Fail(doc, address, Status::InvalidValue, u"Expected one TOML value accepted by this array."_q);
	}
	auto expected = toml::table(doc.tree);
	auto newArray = toml::array();
	newArray.push_back(*fragment.node);
	const auto container = PhysicalParent(doc, address);
	const auto key = DottedKey(address, container.size());
	const auto patch = InsertAssignment(doc, container, key + " = [" + spelling + "]");
	if (!patch || !SetAssignment(expected, address, container, newArray)) {
		return Fail(doc, address, Status::Unsupported, u"No proven assignment slot for the array."_q);
	}
	return Verify(doc, address, expected, { *patch });
}

SettingsEditResult EditSettingObject(
		const QByteArray &current,
		const QByteArray &expectedRevision,
		const SettingAddress &address,
		const SettingsObjectEdit &edit) {
	const auto doc = Document(current);
	if (const auto failure = CheckEdit(doc, expectedRevision, address)) return *failure;
	const auto descriptor = FindSettingDescriptor(address);
	if (!descriptor || !IsNamedObject(descriptor->id) || edit.operation == Op::Replace) {
		return Fail(doc, address, Status::Unsupported, u"The path or operation is not a named object edit."_q);
	}
	const auto info = doc.find(address);
	const auto inserting = edit.operation == Op::Insert;
	const auto renaming = edit.operation == Op::Rename;
	const auto copying = edit.operation == Op::Duplicate;
	if ((!inserting && (!info || !info->node->is_table())) || (inserting && info)) {
		return Fail(doc, address, Status::InvalidValue, u"The captured object is missing, conflicts, or already exists."_q);
	}
	auto target = address;
	if (renaming || copying) target.back() = edit.name;
	if (renaming && target == address) return { current, Status::Unchanged, address, {} };
	if ((renaming || copying || inserting)
		&& (!ValidObjectName(descriptor->id, std::get<QString>(target.back()))
			|| doc.find(target))) {
		return Fail(doc, address, Status::InvalidValue, u"The new name is reserved, invalid or already defined."_q);
	}
	auto parent = address;
	parent.pop_back();
	const auto container = PhysicalParent(doc, address);
	const auto inlineParent = doc.find(container)->kind == Kind::InlineTable;
	auto expected = toml::table(doc.tree);
	if (inserting) {
		const auto fragment = Fragment(edit.value.trimmed());
		const auto table = fragment.node ? fragment.node->as_table() : nullptr;
		if (!table) return Fail(doc, address, Status::InvalidValue, u"Expected one inline table for the object."_q);
		auto object = toml::table(*table);
		auto patch = std::optional<Patch>();
		if (inlineParent) {
			patch = InsertAssignment(doc, container, DottedKey(address, container.size())
				+ " = " + edit.value.trimmed());
		} else {
			object.is_inline(false);
			patch = InsertLines(doc, doc.bytes.size(),
				RecordText(fragment, "[" + HeaderKey(address) + "]", doc.eol(doc.bytes.size())));
		}
		if (!patch || !SetAssignment(expected, address, container, object)) {
			return Fail(doc, address, Status::Unsupported, u"No proven slot for a new object."_q);
		}
		return Verify(doc, address, expected, { *patch });
	}
	const auto entry = doc.assignment(address);
	const auto owned = OwnedStatements(doc, address);
	if (renaming) {
		auto spans = owned;
		if (entry && inlineParent) spans.push_back(entry);
		if (spans.empty() && inlineParent) {
			for (const auto &[path, assignment] : doc.assignments) {
				if (assignment.container == container && StartsWith(path, address)) {
					spans.push_back(&assignment);
				}
			}
		}
		const auto patches = RenameStatements(doc, address, spans, edit.name);
		if (!patches || patches->empty() || !SetAssignment(expected, target, container, *info->node)) {
			return Fail(doc, address, Status::Unsupported, u"The object name has no proven source spelling."_q);
		}
		EraseAssignment(expected, address, container);
		return Verify(doc, address, expected, *patches);
	}
	if (edit.operation == Op::Erase) {
		EraseAssignment(expected, address, container);
		if (entry) {
			return Verify(doc, address, expected, { { RemoveAssignment(doc, *entry), {} } });
		}
		if (!owned.empty()) {
			return Verify(doc, address, expected, RemoveStatements(doc, owned));
		}
		return Fail(doc, address, Status::Unsupported, u"The object's complete source spans could not be proved."_q);
	}
	if (copying) {
		if (!SetAssignment(expected, target, container, *info->node)) {
			return Fail(doc, address, Status::Unsupported, u"No proven destination for the duplicate."_q);
		}
		auto spans = owned;
		if (entry && inlineParent) spans.push_back(entry);
		const auto rename = RenameStatements(doc, address, spans, edit.name);
		if (!rename || rename->empty()) {
			return Fail(doc, address, Status::Unsupported, u"The object name to copy has no proven source spelling."_q);
		}
		if (inlineParent) {
			if (!entry || rename->size() != 1) {
				return Fail(doc, address, Status::Unsupported,
					u"The inline object needs one proven assignment and name span to duplicate it."_q);
			}
			auto text = Slice(doc.bytes, entry->body);
			const auto &[range, spelling] = rename->front();
			if (range.begin < entry->body.begin || range.end > entry->body.end) {
				return Fail(doc, address, Status::Unsupported, u"The name is outside the inline assignment."_q);
			}
			text.replace(range.begin - entry->body.begin, range.end - range.begin, spelling);
			const auto patch = InsertAssignment(doc, container, text);
			if (!patch) {
				return Fail(doc, address, Status::Unsupported, u"No proven slot for the inline duplicate."_q);
			}
			return Verify(doc, address, expected, { *patch });
		}
		// Insert beside the original's last span. Dotted assignments share the
		// same active header as that span, and copied explicit headers carry
		// their own namespace.
		return Verify(doc, address, expected, { InsertLines(doc, owned.back()->line.end,
			CopyStatements(doc, owned, *rename)) });
	}
	const auto children = OrderedChildren(doc, parent);
	if (edit.destination >= children.size()) {
		return Fail(doc, address, Status::InvalidValue, u"The destination is outside the named collection."_q);
	}
	const auto from = size_t(std::find(children.begin(), children.end(), address) - children.begin());
	if (from == edit.destination) return { current, Status::Unchanged, address, {} };
	const auto order = MoveOrder(children.size(), from, edit.destination);
	auto reordered = std::vector<SettingAddress>();
	for (const auto ordinal : order) reordered.push_back(children[ordinal]);
	auto patches = std::vector<Patch>();
	if (inlineParent) {
		for (size_t i = 0; i != order.size(); ++i) {
			if (order[i] == i) continue;
			// The existing readers break equal-line ties by key. A byte-only
			// reorder within that tie would promise an order they cannot use.
			if (doc.find(children[i])->node->source().begin.line
				== doc.find(children[order[i]])->node->source().begin.line) {
				return Fail(doc, address, Status::Unsupported,
					u"Named objects on the same line have no effective reorder operation."_q);
			}
			const auto to = doc.assignment(children[i]);
			const auto source = doc.assignment(children[order[i]]);
			if (!to || !source || to->container != source->container) {
				return Fail(doc, address, Status::Unsupported, u"The inline objects do not have interchangeable source positions."_q);
			}
			patches.push_back({ to->body, Slice(doc.bytes, source->body) });
		}
	} else {
		auto groups = std::vector<Statements>();
		for (const auto &child : children) {
			auto group = OwnedStatements(doc, child);
			if (group.empty()) {
				return Fail(doc, address, Status::Unsupported, u"A named object has no proven statement group."_q);
			}
			groups.push_back(std::move(group));
		}
		auto moved = VerifyNamedOrder(doc, address, parent, expected,
			PermuteStatements(doc, groups, order), reordered);
		if (moved.ok()) return moved;
		patches = PermuteBlocks(doc, groups, order);
	}
	return VerifyNamedOrder(doc, address, parent, expected, std::move(patches), reordered);
}

namespace {

[[nodiscard]] std::optional<std::vector<Patch>> PatchMemberOrder(
		const Document &source,
		Range token,
		const std::vector<ArraySlot> &positions,
		const std::vector<ArrayItemText> &items) {
	const auto kept = std::min(items.size(), positions.size());
	auto patches = std::vector<Patch>();
	if (items.size() > kept) {
		const auto append = AppendArraySlots(source, positions, token,
			std::span<const ArrayItemText>(items).subspan(kept));
		if (!append) return std::nullopt;
		// At the last token, insert its missing comma before its comment.
		patches = *append;
	}
	for (size_t i = 0; i != kept; ++i) {
		const auto &position = positions[i];
		const auto &item = items[i];
		if (!item.comment.isEmpty() && !CommentFits(source, position)) return std::nullopt;
		patches.push_back({ position.value, item.value });
		patches.push_back({ position.comment, item.comment });
	}
	// Delete the excess slots from their original positions in one pass. Keep
	// standalone comments and the array's trailing-comma convention.
	if (positions.size() > kept && kept && positions.back().comma < 0) {
		const auto comma = positions[kept - 1].comma;
		patches.push_back({ { comma, comma + 1 }, {} });
	}
	for (auto i = kept; i < positions.size(); ++i) {
		const auto &position = positions[i];
		const auto range = position.ownLine
			? Range{ position.lineBegin, source.lineEnd(position.value.end) }
			: Range{ position.value.begin, std::max(position.value.end,
				std::max(position.comma + 1, position.comment.end)) };
		patches.push_back({ range, {} });
	}
	return patches;
}

} // namespace

SettingsEditResult EditSettingListMembers(
		const QByteArray &current,
		const QByteArray &expectedRevision,
		const QString &list,
		const std::vector<PeerIdValue> &members,
		const std::optional<QByteArray> &inherited) {
	const auto address = SettingAddress{ u"lists"_q, list, u"members"_q };
	const auto doc = Document(current);
	if (const auto failure = CheckEdit(doc, expectedRevision, address)) return *failure;
	const auto unique = std::set<PeerIdValue>(members.begin(), members.end());
	if (!list.isValidUtf16() || list.startsWith('*') || unique.size() != members.size()) {
		return Fail(doc, address, Status::InvalidValue, u"The list name or member order is invalid."_q);
	}

	const auto local = doc.find(address);
	auto location = local;
	auto inheritedDoc = std::optional<Document>();
	if (!location && inherited) {
		inheritedDoc.emplace(*inherited);
		if (!inheritedDoc->error.isEmpty()) {
			return Fail(doc, address, Status::InvalidSource, inheritedDoc->error);
		}
		location = inheritedDoc->find(address);
	}
	const auto &source = inheritedDoc ? *inheritedDoc : doc;
	const auto original = location ? location->node->as_array() : nullptr;
	if (location && (!original || !location->token)) {
		return Fail(doc, address, Status::Unsupported,
			u"Members require a proven array. Repair the original value first."_q);
	}

	auto first = std::map<PeerIdValue, size_t>();
	auto effective = std::vector<PeerIdValue>();
	if (original) {
		for (size_t i = 0; i != original->size(); ++i) {
			const auto peer = original->get(i)->value<PeerIdValue>();
			if (!peer) {
				return Fail(doc, address, Status::Unsupported,
					u"Repair or remove the invalid member entry before a bulk edit."_q);
			}
			if (first.emplace(*peer, i).second) effective.push_back(*peer);
		}
	}
	if (local && effective == members) return { current, Status::Unchanged, address, {} };

	auto wanted = toml::array();
	auto patches = std::vector<Patch>();
	auto literal = QByteArray();
	if (original && effective == members) {
		wanted = *original;
		literal = Slice(source.bytes, *location->token);
	} else if (original) {
		const auto positions = ArraySlots(source, address, *location->token, original->size());
		if (!positions) {
			return Fail(doc, address, Status::Unsupported, u"The members array has unproved delimiters."_q);
		}
		auto items = std::vector<ArrayItemText>();
		items.reserve(members.size());
		for (const auto peer : members) {
			const auto it = first.find(peer);
			if (it == first.end()) {
				wanted.push_back(peer);
				items.push_back({ QByteArray::number(peer), {} });
			} else {
				const auto &slot = (*positions)[it->second];
				wanted.push_back(*original->get(it->second));
				items.push_back({ Slice(source.bytes, slot.value), Slice(source.bytes, slot.comment) });
			}
		}
		auto arrayPatches = PatchMemberOrder(source, *location->token, *positions, items);
		if (!arrayPatches) {
			return Fail(doc, address, Status::Unsupported, u"A member comment cannot move into its new slot."_q);
		}
		if (local) {
			patches = std::move(*arrayPatches);
		} else {
			const auto fork = PatchedBytes(source.bytes, *location->token, std::move(*arrayPatches));
			if (!fork) {
				return Fail(doc, address, Status::VerificationFailed, u"The membership fork spans overlap."_q);
			}
			literal = *fork;
		}
	} else {
		literal = "[";
		for (const auto peer : members) {
			if (!wanted.empty()) literal += ", ";
			wanted.push_back(peer);
			literal += QByteArray::number(peer);
		}
		literal += ']';
	}

	auto expected = toml::table(doc.tree);
	if (local) {
		*Find(expected, address)->as_array() = std::move(wanted);
	} else {
		const auto container = PhysicalParent(doc, address);
		const auto key = DottedKey(address, container.size());
		const auto patch = InsertAssignment(doc, container, key + " = " + literal);
		if (!patch || !SetAssignment(expected, address, container, wanted)) {
			return Fail(doc, address, Status::Unsupported, u"No proven location for a membership fork."_q);
		}
		patches.push_back(*patch);
	}
	return Verify(doc, address, expected, std::move(patches));
}

SettingsEditResult ApplySettingsEdits(
		const QByteArray &current,
		const QByteArray &expectedRevision,
		const std::vector<SettingsEdit> &edits) {
	if (Revision(current) != expectedRevision) {
		return { current, Status::StaleRevision, {}, u"The settings bytes changed after review."_q };
	}
	if (edits.empty()) {
		const auto doc = Document(current);
		if (const auto failure = CheckEdit(doc, expectedRevision, {})) return *failure;
	}
	auto candidate = current;
	for (const auto &intent : edits) {
		const auto &address = intent.address;
		const auto revision = Revision(candidate);
		auto result = std::visit([&](const auto &edit) {
			using T = std::decay_t<decltype(edit)>;
			if constexpr (std::is_same_v<T, SettingsArrayEdit>) {
				return EditSettingArray(candidate, revision, address, edit);
			} else if constexpr (std::is_same_v<T, SettingsObjectEdit>) {
				return EditSettingObject(candidate, revision, address, edit);
			} else {
				return EditSettingScalar(candidate, revision, address, edit);
			}
		}, intent.operation);
		if (!result.ok()) {
			result.bytes = current;
			return result;
		}
		candidate = std::move(result.bytes);
	}
	const auto status = (candidate == current) ? Status::Unchanged : Status::Changed;
	return { std::move(candidate), status, {}, {} };
}

} // namespace Purple
