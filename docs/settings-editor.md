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
sequence has no expansion trace until a preset references it.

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
normal fallback and account layering. A supported array key can also be
reset when its representation is a single assignment.

Splices use verified token spans and leave untouched intervals byte-identical.
The editor validates the whole candidate with the vendored TOML parser and
compares the resulting tree to a copy with the intended edit applied. Malformed
TOML, invalid UTF-8, stale revisions and unproved shapes return the current
bytes along with an error. Re-map the candidate before the next operation.
Before writing, the client must recheck the captured file and routing
identities through its guarded writer.
