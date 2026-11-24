# Settings editor core

The shared reader exposes a registry in `purple_settings.h`. Enumerate
`SettingId` up to `Count` and call `DescribeSetting` for each entry.
Each descriptor gives the decoded path patterns, TOML codec, fallback, help
and input constraints. A wildcard matches one decoded key, including keys
containing dots. An array ordinal counts raw entries, including entries that
the settings reader skips. Retired paths are diagnostic rows. Music is a
reserved namespace. Use `SettingsScope(SettingAddress)` for registered
paths. It delegates to the existing account layering registry.

`ParseSettingsWithTrace` records which descriptors the real settings reader
looked up, whether an assignment was present and its source location. Set
`SettingsLayerOptions::traceReads` for the same information on the current
files, selected last-good files, and merged tree. Keep `inactive` and
`applied` from that result when explaining precedence. Trace entries can
repeat when a reusable sequence is expanded by several consumers. A dormant
sequence has no expansion trace until a preset references it. For resolved
list/folder entries and additional views, the trace also records the resolved
field and its consumer where available. A descriptor or index mismatch sets
`ParseResult::traceIncomplete` and omits the affected rows. The parsed model
and warnings remain available, and trace-free parses skip the trace index
and compatibility checks. Display an incomplete trace as partial provenance.
The standalone suite enables `PURPLE_SETTINGS_STRICT_TRACE` to fail on
descriptor mistakes. Set `PURPLE_SETTINGS_TRACE_FAULT_TESTS=1` to verify
the production recovery and strict failure against scratch mutations.

`EffectiveSettingValue` projects values from the existing parsed model.
Durations use seconds, rule times use minutes since midnight, and choices
return their canonical names. An invalid value means the requested row was
skipped, requires more context, or lacks a scalar projection. Use the client
wait gate for a device-dependent Peek delay, and the engine for chat-dependent
media and visibility decisions.

## Source map and scalar candidates

`MapSettingsSource(bytes)` parses the physical document. Each node has a
decoded address, source location, and an optional half-open UTF-8 byte range
for its value or header. A leading UTF-8 BOM counts towards byte offsets.
Implicit tables and arrays of table blocks have no single value range.
Unknown nodes use the same address and ranges, with no descriptor ID.
There is no include expansion in the settings reader.

Call `EditSettingScalar(current, revision, address, value)` with the source
map's revision. Pass a bool, signed 64-bit integer, or exact QString as
`SettingScalar`. Pass `std::nullopt` to remove an optional assignment.
Reset removes the assignment's inline comment when it occupies a line.
An explicit default stays explicit until reset. The next read applies the
normal fallback and account layering. An optional array can
also be reset. For an array of tables, reset removes the selected collection's
record headers and assignments, including unknown fields owned by those records.
Include those deletions in the review.

Splices use verified token spans and leave untouched intervals byte-identical.
The editor validates the whole candidate with the vendored TOML parser and
compares the resulting tree to a copy with the intended edit applied. Malformed
TOML, invalid UTF-8, stale revisions and unproved shapes return the current
bytes along with an error. Re-map the candidate before the next operation.
Before writing, the client must recheck the captured file and routing
identities through its guarded writer.

## Collections and grouped edits

Use `EditSettingArray` for insertion, replacement, removal, duplication and
moves at raw ordinals. The destination of a move is the final ordinal. The
destination of a duplicate is its insertion ordinal. Pin, peer and member
editors can use typed values. Mixed arrays and new record bodies accept one
raw TOML value. The literal must consume exactly one synthetic assignment
before the splice can use it. Comments and line breaks inside that value are
allowed. A trailing comment, extra assignment, or unmatched bracket is
rejected. The finished candidate still has to match the expected full TOML
tree. Use scalar edits to change a single inline or array-of-tables field.
Moving a record also moves its nested groups and unknown fields. Duplicating a view or ruleset takes a new unique name. Untouched spread
strings stay literal.

`EditSettingObject` creates, renames, duplicates, deletes and orders named
lists, presets, list/folder sets and media-reply sets. A named group can own
several interleaved headers. The splice matches decoded paths, including
quoted names. Standalone comments stay anchored. Whole-record replacement
and deletion are destructive to that record's fields, so review the full diff.

`EditSettingListMembers` prepares a typed bulk membership change. With an
inherited source and no local value, it copies only that raw members array
into the destination and carries comments with retained members where
ownership is provable. The planner prepares all affected array slots and
verifies the final candidate once. An empty selection leaves an explicit empty
override. Reset removes that override with the usual scalar reset. The client must
capture and check the inherited dependency and choose the destination through
its existing Own/Stock/Follow route.

`ApplySettingsEdits` prepares an all-or-nothing same-file sequence. For example,
stage a rename followed by the explicitly selected reference changes. Each
operation sees the paths and raw indexes established by the preceding
operations. Undo can restore the preceding candidate bytes exactly.

Some layouts cannot be edited with proven ownership. These include array
delimiters on a separate line for ordered operations, moves that would place
a line comment into a compact slot without a line break, dotted groups inside
inline tables without independently movable object spans, and named objects
sharing a source line when the reader would still use its key order. These
refusals return the original bytes. Existing specialized writers and their
callers retain their contracts.
