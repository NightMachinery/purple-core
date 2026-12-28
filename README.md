# purple-core

The Work Mode core shared by the Purple Telegram apps: the `settings.toml`
parser, the splice writer that edits that file in place, the `state.toml`
serializer, the resolution engine that turns a preset into a decision about one
chat, and the screen-time log with everything derived from it.

It is a repository of its own because two apps need exactly this code and
nothing around it. Every policy in the Work Mode spec is a rule about data, and
rules about data are far easier to prove outside a running app than inside one.

The Desktop privacy cover reads an ordered list from
`privacy_screen.world_clocks` in app-wide settings. Each entry has an IANA
`zone` and may specify a public `label`. `privacy_screen.weather_town` names the
town for the cover's forecast on every device. The same key in a device's
`local.toml` never syncs and wins there. When both are empty or missing, the
app uses its device-local weather preferences.

Desktop keyboard hints use the app-wide `[hints]` table. `symbols_p` defaults to true and `badge_opacity_percent` accepts 60 through 100 (default 80). `timeout_seconds` closes idle window hints after that many seconds (default 180, 0 never).

Desktop call snapshot preferences are app-wide under `[call_snapshot]`.
The Desktop app uses the table to choose which video streams to include,
how to compose the image, and where to save it.

## Account identity and local choices

The account-key and device-local TOML codecs are covered by the standalone
core harness, including lossless Work Mode choice edits.
See [the codec contract](docs/account-local-choice.md) for startup ownership
boundaries, defaults, writer behavior and the remaining integration work.

List-member edits, inherited-comment copying and lossless device-local Work
Mode choice edits are documented in [list member writes](docs/list-member-writes.md).

## Sync chat contracts

The shared [sync chat core](docs/sync-chat-core.md) provides typed peer tokens,
message ownership, conservative eligibility refusals and chat-scoped state v2
with a pending-safe move transition. Marks, mark resolution and carries are
gone; older clients that still use them must be updated alongside.

The [Magic Purple Sync chat](docs/sync-chat-magic.md) replaces search-based
discovery: each device finds a private supergroup with that exact title in its
local chat list, and creates one only once the main list and archive are
fully loaded without it. A per-device binding keeps the chosen chat,
Telegram's flood waits and show-once problems that pause automatic sync.

## Received-content archive

The storage-independent archive model, event reducers, version codec and
transaction/purge/media plans are documented in
[the archive core contract](docs/archive-core.md). Client storage and UI remain
separate integrations. The [storage contract](docs/archive-storage.md) adds shared
SQLite statements, encrypted row/media framing, account-key policy and
crash-safe logout removal plans. The library performs no SQL, encryption or
file I/O. Bound media-lifecycle facts distinguish expiry/consumption from cache
eviction; scoped deleted views, counts and confirmation tokens share the same
store. Optional provisional streaming staging authenticates out-of-order coverage
and verifies/reseals bounded chunks before exact-version completion. Archive
schema and lifecycle are independent of settings sync.

The shared [media auto-reply policy](docs/media-auto-reply.md) provides account-only
voice/round rules, typed chat sets, lossless editing and durable pre-send reservations.

## What is here

- `purple/purple_local_choice.{h,cpp}` - validates stable production/test
  account keys, parses device-local choices and root-file owner records, and
  serializes their whole-template TOML representations. It does no file I/O,
  migration, account discovery or sync binding.
- `purple/purple_settings.{h,cpp}` - parses `settings.toml` into presets, lists,
  folders and rules, collecting warnings as it goes.
- `purple/purple_playback.{h,cpp}` - the private-chat voice queue rule.
  `AnchorForManualPlay` decides, from `Settings::playback`, the chat kind and
  the direction of the started message, whether a manually started queue is
  confined; `QueueKeeps` says whether a confined queue may play a candidate.
  It is pure: clients track manual plays and walk their own playlists.
- `purple/purple_ogg_repair.{h,cpp}` - finalises an interrupted Ogg/Opus voice
  recording (CRC walk, cut after the last good page, end-of-stream flag,
  duration). `purple/purple_recording_file.{h,cpp}` holds the UTF-8 path file
  operations the recording repairs share.
- `purple/purple_recording.{h,cpp}` - the recording rules: `NextNudgeAt` and
  `NudgeDue` (the long-recording nudge), `BinItemExpired` (Recording bin
  expiry) and `SeekTarget` (where a seek step lands).
- `purple/purple_round_journal.{h,cpp}` - the round video journal (`.pjr`):
  the config header (track formats and codec configuration) and the sample
  batches, encoders and a reader that stops at the first bad record.
- `purple/purple_mp4_repair.{h,cpp}` - recovers a round video that has no
  `moov`: the journal's exact samples, then a scan of the media data for the
  rest, timed on the audio clock. The client rebuilds the file from the list.
- `purple/purple_splice.{h,cpp}` - the only writes the apps ever make to
  `settings.toml`. It does not re-serialise the document: it locates the array
  it must touch through toml++'s source regions and edits the raw lines, so
  every byte the user wrote stays where they put it, comments included. A key
  it has to add joins the column the block it lands in already settled on -
  read off the file, never recomputed - so the new line reads as part of that
  block and the lines above it are not re-padded to suit it. A key too long for
  that column, or a block whose own lines agree on no column, gets the one
  space instead.
- `purple/purple_state.{h,cpp}` - reads and writes `state.toml`, the
  machine-owned half of the configuration. Rewritten whenever it changes, which
  is why it is a separate file: it must never touch the mtime of the
  `settings.toml` you are editing by hand.
- `purple/purple_sync_auto.{h,cpp}` and `purple_sync_auto_state.cpp` share the
  opt-in automatic settings policy: coalesced checks, safe successor apply,
  exact saved-byte publish/edit, uncertain-outcome reconciliation and bounded
  own-record retirement. Clients execute and persist its ticketed plans.
  See [automatic settings sync](docs/sync-auto.md).
- `purple/purple_config_sync.{h,cpp}` - constructs content fingerprints with
  generation keys and bounded ancestry for account-backed config versions,
  then classifies remote heads as stale, same, ahead, concurrent, or unrelated.
  It reports a split when distinct maximal remote contents all differ from the
  local file. The caller handles any resulting state change and commits each
  head's sequence watermark only after its outcome is durably handled. When a
  lineage is truncated, both direct parents stay, newest first, followed by
  the newest remaining ancestors.
  `PlanConfigSync` turns the local fingerprint, config state and remote heads
  into one verdict (Invalid, Pending, Conflict, Choose, UpdateReady, Adopt,
  Empty, LocalChanges or UpToDate) with the heads to offer and the heads that
  already match the file. A device that has not joined plans with an empty
  install and empty config data, so joining and daily use share one decision.
  Given this install's own newest record, the planner also notices when that
  record no longer describes the device (after it adopted a version that does
  not descend from it) and reports LocalChanges, so two devices that picked
  each other's settings cannot both settle silently on different files.
  `AdoptConfigHeads` records heads whose content equals the local file: the
  newest same-content version becomes the base, the lineages merge, the others
  become equivalent keys, and the seen sequences rise. `PlanConfigChoice` maps
  the user's choice for a verdict (apply the update, pick a remote version or
  keep this device's text) to the file write, the heads to adopt, the heads to
  record as seen so that settings a choice replaced never come back as an
  offer, and the parents of any version to publish; after picking a remote
  version it publishes exactly what a fresh check would then propose. See
  [`docs/config-sync.md`](docs/config-sync.md) for the precedence, the head
  ordering, the parent rules and every refusal.
- `purple/purple_config_diff.{h,cpp}` - compares two `settings.toml` texts
  for the sync review. `DiffConfigText` returns unified-diff hunks with 1-based
  line numbers and three lines of context by default, merging hunks whose
  context overlaps. Lines split on LF; a trailing CR and a missing final
  newline are not changes by themselves, and invalid UTF-8 is decoded
  leniently for display only. It runs Myers' linear-space algorithm, so memory
  stays linear; when the edit distance exceeds `kConfigDiffEditLimit` (1,000
  lines) or the search exceeds a fixed work budget, it reports one hunk that
  replaces everything and sets `truncated`. `SummarizeConfigChange` parses
  both texts with toml++ and names what changed by table, so comment,
  whitespace and key-order edits produce nothing: each list, preset, list set
  and folder set, each named schedule ruleset, each other top-level table as
  a whole, and the top-level keys together. Labels follow the sync review's
  wording (List "work", Schedule "phone", Device names); a side that does not
  parse yields `parsed` false so the client can fall back to the line diff.
  Entries also carry registry-derived scope and per-key changes. Mixed entries
  retain their existing label and expose each key's scope and removal separately. List
  definitions retain their app-wide existence facts in whole files, while v2
  member-only forks remain per-account. Explicit address kinds distinguish
  literal empty keys from whole-unit and list-definition facts.
  `AnalyzeConfigChange` adds role-aware use, pin/unpin and loss findings for
  safe account-file replacements, preserving exact proposed bytes. See
  [replacement impact](docs/config-change-impact.md) and
  [config sync](docs/config-sync.md).
- `purple/purple_sync_json.{h,cpp}` - validates and canonicalizes JSON for
  account-backed sync. It preserves every member, including unknown members,
  sorts object names by raw UTF-16 code units, emits compact UTF-8 with RFC 8785
  string escaping, and rejects duplicate decoded names and invalid Unicode.
  Numbers must have an exact mathematical value in the safe integer range
  `[-9007199254740991, 9007199254740991]`. Valid integer spellings such as
  `1.0`, `1e0`, and `-0` are accepted and emitted as `1`, `1`, and `0`. Fractions
  and larger values are rejected before floating-point rounding. Inputs are
  limited to 4 MiB and 128 levels of nesting. The result includes an error
  kind and byte offset on failure; callers must check it before hashing or
  interpreting the JSON.
- `purple/purple_sync_envelope.{h,cpp}` - parses and writes uncompressed sync
  records on top of that strict JSON format. It validates the version, stream,
  canonical 128-bit IDs, sequence, timestamp, writer metadata, and payload
  hash; it preserves unknown JSON members at every level. Its ID formatters
  encode exactly 16 caller-supplied entropy bytes as lowercase unpadded
  RFC 4648 base32 with `in-` or `sp-` prefixes; the core does not generate
  randomness. `FormatTimeOrderedSyncSpaceId` places a caller-supplied trusted
  server-time estimate in milliseconds before a caller-supplied secure random
  tail, while `FormatSyncSpaceId` keeps formatting any 16 bytes. Valid space
  IDs can be compared by decoded bytes with `CompareSyncSpaceIds`. Writing
  recomputes the payload hash and emits canonical JSON.
  Invalid records report a reason. Unknown stream names and unsupported
  encodings return separate non-valid outcomes with a typed, validated major-1
  header (space, stream, writer, sequence, timestamp); their payload is not
  exposed as a valid envelope. Such records must contain a payload and a
  lowercase SHA-256-shaped hash, but the parser does not interpret the payload
  or check its hash. Stream names are bounded safe ASCII identifiers, including
  future names such as `library.0`. A higher major remains opaque. Config
  records are capped at 256 KiB; library and unknown-stream records are capped
  at 4 MiB, including the full document bytes. The caller must
  separately verify the Telegram peer, document name, and forwarding metadata.
  A newer major that uses JSON numbers outside version 1's safe-integer subset
  is unreadable by this parser rather than receiving the higher-major outcome.
- `purple/purple_sync_directory.{h,cpp}` - resolves a caller-supplied inventory
  of original Saved Messages candidate documents without Telegram I/O. It
  groups records by space, stream and install, selects the highest sequence in
  each group, retains equal-sequence duplicates, and marks conflicting hashes
  as ambiguous. A supported head requires a validated stream payload and
  full-record SHA-256; a parser-valid library record remains opaque until a
  library adapter exists. The caller sets `payloadValidated` only after its
  stream adapter accepts the payload.
  Unsupported stream and encoding headers keep a space alive but yield no
  supported head. The oldest visible space is selected by decoded space ID.
  `publishableSpace` means only that space election is safe: it requires a
  complete inventory with no invalid, newer-major or colliding-message
  candidates, and no ambiguous group in the selected space. It does not
  authorize publishing into an opaque or unvalidated stream head. The caller
  must check that group's `supportedHead` (or that the group is absent) and
  satisfy the publish planner's other gates. `canCreateSpace` requires the
  same inventory checks and no visible space. The caller must exclude
  forwarded copies, or set `original` false, and provide the full-record hash
  of supported records after exact validation.
- `purple/purple_sync_inventory.{h,cpp}` - the client-independent half of a
  Saved Messages inventory: which history messages are sync candidates, when a
  newest-first history scan is complete or stalled, how downloaded bytes are
  classified, when a candidate read is complete, needs review or is
  incomplete, how the read becomes directory candidates and an inventory
  status, and what this install's own config records say about its local
  state (absent, present, found pending, or a clone). Clients keep only the
  Telegram requests and downloads. See
  [`docs/sync-inventory.md`](docs/sync-inventory.md).
- `purple/purple_sync_config_flow.{h,cpp}` - the settings sync flow between an
  inventory and a change: the review of an inventory against local state and
  `settings.toml`, head extraction, the review stamp that makes Apply refuse a
  stale choice, the apply planner and its completion (adoption and the next
  publish proposal), the check before committing new config data, and the
  publish request gate and post planners that decide whether to finish, confirm
  a found post, stage or post. While a client runs from its last-good copy of
  `settings.toml`, sync changes nothing except finishing a post staged before.
  Clients keep file I/O, History, their state store and Telegram posting. See
  [`docs/sync-config-flow.md`](docs/sync-config-flow.md).
  `ReviewSyncConfigRelink` provides pure root-store ownership proof against an
  explicitly identified account inventory, without changing a binding or state.
  Account recovery verdicts, confirmed state/pending-only archive plans and
  exact archive completion reuse that proof; see [account sync recovery](docs/account-sync-recovery.md).
- `purple/purple_sync_config_describe.{h,cpp}` - which message, action and
  devices a review or failed apply deserves, the choices a dialog offers,
  device name parts, whether `settings.toml` can be published, and whether a
  restore ends Undo. Its account-context choice overload adds replacement and
  superseded-version impact warnings. Clients supply the wording.
- `purple/purple_config_payload.{h,cpp}` - inspects a validated config envelope
  before its settings file can be used. It checks the key against the exact
  UTF-8 bytes represented by the JSON `text` string, validates direct parents
  and bounded lineage, parses TOML again, and compares the declared schema to
  the parsed version. It reports a newer schema separately from an invalid
  record and returns locally computed warnings alongside the writer's count.
  Arbitrary non-UTF-8 settings bytes cannot be represented by a JSON string.
  Without the parent records, inspection cannot prove that lineage is the
  complete union of their histories; it verifies membership and structure.
  `BuildConfigRecord` creates the canonical config envelope from exact UTF-8
  settings bytes, full parent versions, writer metadata, a sequence and a
  timestamp. It rejects malformed UTF-8 and TOML, validates the complete
  record by inspecting its own output, and leaves newer settings schemas
  read-only for older clients. Size, identity, metadata and number failures
  carry the underlying envelope error. It does not reserve or persist a
  sequence. To acknowledge an applied remote record, pass its inspected
  `ConfigVersion` in `ConfigRecordBuildInput::version` with `parents` empty.
  The builder keeps the exact key, direct parents and lineage while changing
  the writer metadata and sequence. Supplying both modes, mismatched file
  bytes, or malformed ancestry fails without emitting a record.
- `purple/purple_sync_status.{h,cpp}` - derives the shared status, attention
  tier and primary action from engine facts. Off and manual pause take priority
  over active sync; the remaining statuses follow the UI precedence from choice
  through up to date. The engine decides when a waiting or failed change is due
  for a notice, and each client localizes labels and deduplicates notices.
  See `docs/sync-status.md` for the input and output contract.
- `purple/purple_sync_local_state.{h,cpp}` - validates and writes versioned,
  device-local `sync/state.json` data: install, creation-device and space IDs;
  an optional account binding token;
  per-stream issue, pending and confirmation counters and the hash for the
  highest issued payload; and config ancestry and per-writer seen sequences.
  Unknown JSON members survive rewrites. Reserving a publish returns a new
  state with a higher `seq` and `pending_seq`, while confirmation clears pending
  only after a matching own record is read back. Pure clone checks report a
  changed device ID, an observed own sequence ahead of local state, or a
  different hash at the same sequence. They require the caller to supply a
  validated own record or an authoritative absence result; unresolved discovery
  leaves the publish gate closed. `ConfirmConfigReadBack` also advances the
  config base and lineage to the validated staged version after exact read-back,
  clears its pending key, and retains equivalent keys only when content is
  unchanged. The platform must persist that returned state before deleting the
  staged record. Optional top-level `own_messages` holds at most 256 confirmed
  config record message IDs with their space, writer identity, sequence,
  payload hash and SHA-256 of the entire canonical envelope; old states without
  it load an empty ledger. Entries from an older space remain valid after a
  local space change. Unknown fields in each entry survive round trips.
  `RecordConfirmedOwnConfigMessage` records a
  validated own server read-back after confirmation, updating an ID after an
  in-place edit or tracking multiple IDs for a duplicate post. A message ID
  cannot be reassigned across spaces.
  `CheckOwnConfigMessageDeletion` allows deletion only when a fresh canonical
  read-back exactly matches a listed ID with a sequence strictly older than
  the confirmed sequence. Even duplicate posts at the current confirmed
  sequence remain protected until a newer version is confirmed.
  `RemoveAbsentOwnConfigMessage` removes that entry only after the caller
  reports authoritative absence for the same ID. The caller persists every
  returned state and performs all Telegram reads and deletes; core does no I/O.

  Each stream may also hold `issued_records`, an ordered log of at most 32
  sequence and canonical-record SHA-256 pairs. Older state files load an empty
  log; unknown members of its entries survive rewrites. After staging a
  reserved config record, call `AppendIssuedConfigRecord` and persist its
  returned state in the same state write as the reservation, before sending.
  It validates the complete canonical config record and its install, creating
  device, sequence and payload hash. A repeated identical append is harmless;
  the oldest pair is evicted when the log reaches 32 entries.
  `AdoptIssuedOwnConfigMessage` can add a discovered older config message to
  the ledger only when its exact record hash remains in this log, its writer
  matches this install and creating device, and its sequence is confirmed.
  Adoption never deletes a message. Retirement still requires a ledger entry
  and a fresh exact-record check through `CheckOwnConfigMessageDeletion`.
  An exact issued record from the install's previous space can also be adopted
  after a space move; an unissued record from any space cannot.
  Existing current-head recording remains valid for state files that predate
  the log. Library log data is parsed and preserved, but library issuance and
  adoption await library payload validation.

  `FormatSyncBindingToken` formats exactly 16 platform-supplied secure random
  bytes as 32 lowercase hex characters. The same token is stored in the
  chosen account's local preferences and in `state.json` as `binding_token`.
  An absent field loads as empty for older states, while a present empty or
  malformed field is invalid. Writing an empty token omits the field.
  `CheckSyncAccountBinding` compares a valid state with the account preference
  bytes and reports bound, missing, malformed, or mismatched outcomes. The
  future publisher must require `Bound` before publishing. The token stays
  unchanged across space moves and install-ID changes; neither it nor the
  device-local state stores a Telegram user ID.

  `PlanSyncPublish` is a pure next-action decision for one install and stream.
  The caller supplies a completed own-record discovery, current device and
  account binding, desired payload hash, local policy, and verified read-backs.
  `ready` means network work may proceed now; while false, the planner waits
  before reconciling, sending, or offering a retirement candidate, but still
  pauses on invalid local state and mismatched staged records.
  It pauses for an invalid binding, clone signal, missing own head, or missing
  staged record, and waits while discovery or another publish is in progress.
  A pending attempt that may have reached the server returns `Reconcile` before
  any resend. `ReserveAndStage` means to reserve a sequence, construct the
  canonical envelope, and persist its staged bytes and issued-record hash
  before asking the planner again. `Unsent` is only for a stage known never to
  have been submitted; after an uncertain response or restart the caller must
  use `MayHaveReachedServer` until an authoritative scan establishes absence.
  `Edit` requires an enabled policy and a fresh exact own-head read-back whose
  full-record hash matches the ledger. A refused edit leads to `Post` for that
  attempt. A confirmed own head absent from the ledger needs reconciliation
  before the next sequence is reserved. `RetireCandidate` names one older
  ledger ID, but does not authorize
  deletion. The caller must freshly fetch the exact canonical server record
  and pass it through the stream's deletion check before deleting. No action
  performs I/O or validates a
  playlist payload. The library stream additionally requires the caller's
  explicit `libraryPayloadValidated` gate, which must come from a separate
  library payload validator before it is enabled.

The platform publisher must build the complete envelope for the reserved
sequence, atomically stage its bytes at
`sync/pending/<stream>-<seq>.json`, durably persist the new state and hash,
then upload. On restart, a pending state requires matching staged bytes;
missing or mismatched bytes pause publishing and report corruption. The stage
can be removed after confirmed read-back. The shared core performs no file or
network I/O. There is no older
`state.json` schema to migrate; partial version 1 files are rejected instead of
guessing defaults.
- `purple/purple_engine.{h,cpp}` - resolves a preset into a flat table of "for
  this list, show and notify are these", and answers what that means for one
  chat. Resolution runs once per config or preset change, never per repaint.
  When the running preset stops resolving, the clients run on the cached
  resolution in `state.toml` (`ToCache`, `FromCache`) rather than on defaults.
  The cache holds the preset's order by list name, and also the list snapshot:
  the definitions (title, members, kinds) of every list that order and its
  views name, as `[[resolved_cache.list_defs]]`. Every list lookup goes through
  `LookupList`, which asks the live `settings.toml` first and the snapshot only
  for a name the file no longer defines. So a file that parses but drops the
  running preset together with its lists (an import, a sync apply, a History
  restore, a hand edit) leaves the chat list as it was instead of hiding and
  silencing every chat. `ToCache` takes the settings so the snapshot carries
  forward through later reloads. A client writes it whenever it differs from
  the stored cache, not only when the resolution changed, because a
  membership-only edit moves the snapshot but not the resolution.
  `SnapshotListsInUse` names the lists currently served from the snapshot, so
  the preset picker can say so. A `state.toml` written before the snapshot
  existed still loads and restores names only, as before. The snapshot makes
  `state.toml` grow with the named lists, about 16 bytes a member, so a client
  must not cap its read of `state.toml` below its cap on `settings.toml`: a
  read refused for size parses as an empty state, which is Normal, and the
  next write would put Normal over the running preset and its cache.
- `purple/purple_screentime.{h,cpp}` - `screentime.log` and everything derived
  from it: the line format and its tolerant parser, session derivation, active
  time, the buckets, the heat map, the period comparison, the budget ledger and
  retention. The log is raw events and nothing else, so every threshold in
  `[screen_time]` is applied at read time and changing one re-derives the
  history you already have. It also holds `FormatSpan()`, the one piece of
  wording in the core: both apps had written "6 h 12 m" for themselves and the
  two spellings had already drifted apart.
- `purple/purple_passcode.{h,cpp}` - maps a passcode candidate typed with the
  Persian keyboard layout to its English key positions. Verification callers
  can try the mapped candidate without changing the stored passcode.
- `purple/purple_types.h` - the two type aliases and the `_q` string literal the
  core borrowed from tdesktop's `base/basic_types.h` before extraction. It
  defers to that header when compiled inside tdesktop and defines them itself
  otherwise.
- `tomlplusplus/toml.hpp` - vendored toml++, verbatim and unmodified (MIT).

## Consumers

- Purple Telegram desktop, the tdesktop fork, as a submodule at
  `Telegram/ThirdParty/purple_core`.
- A future Android fork, built through the NDK.

Both put the repository root on their include path, so
`#include "purple/purple_settings.h"` resolves the same way in either.

## Design contract

- **No dependency beyond Qt Core, system zlib (`-lz`), the vendored toml++, and
  the C++20 standard library.** No Qt Gui, no Qt Widgets, no tdesktop, no
  Android. Anything that needs a window, a network, or a platform belongs in the
  consuming app.
- **Warn, don't fail.** `settings.toml` is hand-owned, so nearly everything
  recoverable is a warning attached to the parse result rather than an error
  that loses the file. A typo degrades to "keep the last good settings and show
  a banner", never to an exception crossing an event handler. The splicer is the
  strict half: if it cannot find the exact line and column it must edit, it
  refuses to write at all rather than guess.
- **Every boolean key ends in `_p`.** A naming convention, enforced by the
  parser, so a key's type is readable from the key.
- **The `version` key** in `settings.toml` names the schema the file speaks. It
  moves only when a key changes *meaning*, because that is the only change an
  older build gets wrong rather than merely misses. It is not a build number and
  not a date.
- Config sync is a pure decision layer. Its `localFp` argument must be a valid
  `SettingsFingerprint()` result for the current file bytes. Malformed local
  fingerprints or persisted base, lineage, pending, or equivalent keys make
  `inputValid` false and produce no head decisions. The highest sequence per
  remote writer is selected before validation; a malformed highest record or
  two different records with the same highest sequence receive `Invalid` and
  suppress that writer's older record. No watermark is changed.
  The classifier rejects more than 16 equivalent base keys. The caller
  validates the full payload, including text and envelope, before considering
  a head for application.
  A `Same` result applies to that head alone: when several maximal heads remain,
  callers must inspect every outcome before clearing local Dirty state or
  choosing an update. The returned head sequence is an advisory watermark.

The full schema reference lives with the desktop app, at `docs/purple/config.md`
in the tdesktop fork.

The shared notification preview exception policy is documented in
[`docs/notifications.md`](docs/notifications.md). It is separate from Work Mode
notification mute decisions.

## Tests

`tests/test_config.cpp` compiles the core's translation units into a small
harness and drives them against several hundred fixture documents - far too
slow to iterate on through a full app build, which is the point.
`tests/test_sync_flow.cpp` runs the settings sync flow end to end on in-memory
devices; `tests/test_sync_chat.cpp` covers peer tokens, message ownership, eligibility
and chat moves; `tests/test_sync_chat_magic.cpp` covers the Magic Purple Sync
lookup and binding. `tests/test_archive.cpp` covers archive
events, transactions, media and purges; `tests/test_archive_codec.cpp` covers
identity and codec compatibility; `tests/test_archive_source.cpp` covers copy-source
provenance. `tests/test_archive_storage.cpp` covers SQL plans, envelopes, key loss
and logout barriers. `tests/test_archive_staging.cpp` covers streaming-media
staging. `tests/test_sync_auto.cpp` covers automatic settings policy.
`tests/test_playback.cpp` covers the private-chat voice queue rule.
`tests/test_ogg_repair.cpp` covers the Ogg finaliser on synthetic streams.
`tests/test_mp4_repair.cpp` covers the round video journal and the MP4 repair
scanner on synthetic MP4Builder-shaped streams. `tests/test_recording.cpp`
covers the nudge schedule, bin expiry and seek clamping.
`tests/test_recording_fuzz.cpp` is a seeded fuzz loop over the Ogg finaliser,
the journal reader and the MP4 repair (truncation, flips, junk, and
well-formed journals with hostile values), checking invariants such as every
recovered sample lying inside the media file; it runs in a few seconds.
`run.sh` compiles the core once and runs all sixteen. Set
`ARCHIVE_SQLITE_TESTS=1` to also execute the SQL against system SQLite.

```sh
QT_PREFIX=/path/to/qt tests/run.sh
```

`QT_PREFIX` must hold `frameworks/QtCore.framework`; it defaults to
`$HOME/code/misc/tdesktop-libs/local/qt`, the prefix the desktop fork builds
against. Without that framework (Linux, or a Qt that is not a framework
build) the script takes Qt Core from pkg-config's `Qt6Core`, so plain
`tests/run.sh` works once a Qt 6 Core development package is installed. The build lands in the gitignored `tests/build/`. The script exits
nonzero if anything fails to compile or any check fails.

## History

This code was extracted from the Purple Telegram desktop fork. Everything before
the extraction commit lives in that repository's history, under
`Telegram/SourceFiles/purple/`.

## License

GPL-2.0-or-later. See `LICENSE` for the version 2 text; the "or any later
version" grant is stated in each source file's header, which is where the
version 3 desktop fork gets its right to link this in.

`tomlplusplus/toml.hpp` is third-party and stays under its own MIT license.

## Account-specific Peek state

`State::accountPeeks` keeps separate active flags, deadlines and end reasons under
stable account keys. `AccountPeekState` projects one account into the existing
Peek policy helpers; `SaveAccountPeek` stores that result and clears the old
shared flag. Missing entries are inactive. Invalid account keys or deadlines
cannot turn a malformed entry into an unlimited Peek. The TOML codec preserves
these entries through restart, separately from shared preset selection and
settings. Desktop uses these entries; the legacy fields remain available for
clients that have not adopted the account-scoped adapter.

## Global Peek controls

`[peek] exit_hidden_chats_p` defaults to true. The optional integer
`start_delay_seconds` stays unset when absent: `PeekStartDelaySeconds(settings,
device)` supplies desktop 0 / mobile 10, while an explicit shared value including 0
wins. `PeekExitHiddenChats(settings)` reads the global exit option.
`SetPeekStartDelay` edits that scalar without serializing the rest of the TOML.
`ready_timeout_seconds` is how long the clients' ready step after a start delay
waits for a confirmation: `PeekReadyTimeoutSeconds(settings)` gives 600 when it
is absent, raises 0 to 9 to the minimum of 10 with a warning, and keeps the
default for anything that is not a non-negative integer. `SetPeekReadyTimeout`
edits it the same way and refuses values below 10, because a timeout too short
to press anything could never be raised again from the app.
The clients own ephemeral countdown/abort UI, delayed setting changes and chat
navigation. No pending activation or binary serialization fields are added.
Focused regression cases live in TestPeekControls; run the existing core suite
when qualifying this change.

## Time pulse

The synced `[time_pulse]` section configures a visual reminder for active
use. It can be enabled independently of screen-time logging. Boldness changes
how prominently every level appears and defaults to `bold` in older configs.

```toml
[time_pulse]
enabled_p = true
boldness = "bold"
interval = "5m"
duration = "20s"
cycle = ["gentle", "stronger", "gentle", "stronger", "gentle", "very_strong"]
idle_after = "120s"
reset_after = "5m"
label_p = true

[time_pulse.levels.gentle]
color = "#38B6A5"
strength = 0.32
breaths = 1

[time_pulse.levels.stronger]
color = "#F5AC49"
strength = 0.50
breaths = 2

[time_pulse.levels.very_strong]
color = "#EE67B3"
strength = 0.72
breaths = 3
```

Boldness accepts `subtle`, `normal`, `bold`, or `intense`. `duration` is how
long one pulse lasts, whatever its number of breaths; one longer than the
interval is cut to it. All four times must be positive. The cycle must have at least one level
and repeats at every completed interval. Colors use six RGB hex digits after
a hash, strength ranges from 0 to 1, and breaths range from 1 to 5. Invalid
values warn and keep their defaults.

## Media playback

`[playback] private_chat_queue_p` (default true, app-wide) is the private-chat
voice queue switch: in a one-to-one chat, a queue you start manually on the
other person's voice or round message plays only their messages next. A value
that is not a boolean, or a `playback` that is not a table, is a warning and
keeps the default. The sync review labels the table Playback.

`[playback] seek_step` (default `"10s"`) is the step of the seek back and
forward controls: `"5s"`, `"10s"`, `"15s"` or `"30s"`, read into
`Playback::seekStepSeconds`. Any other value warns and keeps 10 s.

The floating video message uses its in-chat diameter by default. The synced
`[playback] floating_round_size` accepts `"chat"` or `"120px"` through `"480px"`
for Desktop. `floating_round_size_mobile` accepts `"chat"` or `"20%"` through
`"95%"` of the available short side for Android. Each client reads its own
key, and invalid values warn and use `"chat"`.

`purple/purple_playback.h` holds the rule both clients ask. A manual play makes
a `VoiceQueueAnchor` with `AnchorForManualPlay(settings.playback, chat,
startOutgoing)`: it is confined only when the setting is on, the chat is
`PlaybackChat::OneToOne` and the started message is incoming. Automatic
advances keep the anchor, so a toggle applies from the next manual play.
`QueueKeeps(anchor, candidateOutgoing)` drops only outgoing candidates of a
confined anchor. Direction is Telegram's sender, so forwarded messages count
for whoever forwarded them. Saved Messages (`Self`), groups, channels and
service chats (`Other`) never confine. See
[the media playback design](docs/media-design.md), F3.

## Media recording

`[recording]` (app-wide, labelled Recording in the sync review) holds the
media recording switches of [the media recording design](docs/media-recording-design.md),
read into `Settings::recording`. Booleans, all on by default except
`headset_hold_start_p`: `keep_across_chats_p` (F8), `background_p` (F7,
Android), `round_float_p` (F6), `keep_discarded_p` (discarded recordings go to
the bin), `send_elsewhere_p`, `call_pause_p`, `headset_p`,
`headset_hold_start_p` (Android) and `preview_trim_p`. Durations, in seconds
with 0 for `"off"`: `round_journal` (`"off"`, `"1s"`, `"2s"` or `"5s"`, default
1 s; Off still writes the config header), `bin_keep` (`"off"` or at least 1 h,
default 48 h) and `long_nudge` (`"off"` or at least 1 min, default 30 min). A
value of the wrong shape or out of range warns and keeps the default.
`ParseDuration` accepts a `d` (days) suffix, so `bin_keep = "7d"` reads as
written; it refuses a number of seconds that does not fit an int.

`purple/purple_ogg_repair.h` finalises an interrupted Ogg/Opus voice recording:
`FinaliseOgg(bytes)` or `FinaliseOggFile(path)` walks the pages and checks each
CRC, cuts after the last good page, sets the end-of-stream flag on it with a
recomputed CRC and reports the duration from its granule position (Opus, minus
the pre-skip). A file with no good audio page is left untouched and reported
unrecoverable. `ScanOgg` is the page walker alone.

`purple/purple_round_journal.h` is the round video journal both clients write
next to a recording round: `EncodeRoundJournalStart(config)` (the config
header, written even when `round_journal` is Off), `EncodeRoundJournalTrack`
for a track learned later, and `EncodeRoundJournalBatch(samples)` every
interval. `RecoverRound(media, journal, measure)` in
`purple/purple_mp4_repair.h` reads it, drops journaled samples that are not on
disk or no longer match, scans the rest (the client's `AacFrameMeasure`
decodes AAC frame lengths) and returns the sample list to rebuild, with a
status: Exact, Repaired, Partial or Unrecoverable. See
[the recording formats](docs/recording-formats.md).

`purple/purple_recording.h` holds the rules the clients time against.
`NextNudgeAt(elapsedMs, longNudgeSeconds)` is the recorded time (pauses
excluded) of the next "Still recording" nudge, at every whole multiple of the
interval, and `NudgeDue(previousMs, elapsedMs, ...)` says whether a poll
crossed one. `BinItemExpired(binnedAt, now, binKeepSeconds)` is true from
exactly `bin_keep` after the item entered the bin, never with `"off"` and never
for a time in the future; clients sweep at start and every
`kBinSweepIntervalSeconds`. `SeekTarget(positionMs, durationMs, seekStep,
direction)` stops at 0 going back and one second before the end going forward,
and never moves a forward seek backwards.

## Settings editor

See [the settings editor core contract](docs/settings-editor.md) for key
discovery, source tracing and effective values.

## Settings scope and Reset (source candidate)

The shared per-key scope registry and source-bound Reset/app-wide removal
operations are SOURCE_IMPLEMENTED_UNQUALIFIED. Their genuine prepared cases
have not been compiled or run. See [settings scope and removal](docs/settings-scope-reset.md)
for actual-reader coverage, unknown-data preservation, supported syntax and
version limits. The preceding account codecs remain source-reviewed only.


## Account settings layering source status

The core now has a private source candidate for a missing-version default of 1,
highest-understood version 2, and pure per-key account layering with supplied
fallback texts and separate diagnostics. It is SOURCE_IMPLEMENTED_UNQUALIFIED:
no compiler or test execution is claimed. See [settings layering](docs/settings-layering.md)
for the API, presence/fallback contract, list membership, source order and
remaining frontend/integration obligations.

The pure account path and startup ownership model is documented in
[Account files and startup ownership](docs/account-files-owner-recovery.md).

Voice and round continuation settings are documented in [voice continuation](docs/voice-continuation.md).

## Playlists core

The [playlist library](docs/playlists.md) provides strict format 1 parsing,
canonical merge/contains, local edits and undo, change notices, local-state and
bounded gzip codecs, and pure sync-step planning. A step reconciles current
records with its account/chat memo, merges new snapshots, applies guarded
purges, and plans publication and verified-cover pruning. Clients still own
storage, transport, UI and playback. Sharing is deferred.

## Playlist downloads

The shared [download policy](docs/playlist-downloads.md) keeps per-client file
inventories separate, limits active jobs to two, and fences canceled callbacks.
Run `tests/run.sh` to exercise it with the other core fixtures; set
`PURPLE_CORE_TEST_BUILD` to keep generated test files outside the checkout.

## Copying messages on Desktop

```toml
[copy]
markdown_structure_p = true
```

Normal message copy recognizes Markdown-style lists, headings, quotes, fenced
code and rules in the HTML clipboard format. Set this app-wide option to
`false` to copy those markers literally. The HTML preserves indentation and
repeated spaces in either mode.
