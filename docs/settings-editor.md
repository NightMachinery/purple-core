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
