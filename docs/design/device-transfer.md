# Design: Device-to-Device File Transfer Engine (chunked, checksummed, resume-ready)

> Status: UI-SEND-003 implementation basis. Chunked transfer + receiver disk
> write + SHA-256 verification. Resume (UI-SEND-004), link payloads
> (UI-SEND-005) and event-driven records (UI-SEND-006) build on this protocol.
> Scope: the engine and its wire protocol only; the real peer transport is the
> device-direct-connection chain (libdatachannel data channels), which this
> engine reaches through a frame-transport seam.

## 1. Problem

The airdrop UI records transfer requests in `LocalStore` but no bytes move:
there is no chunked transfer engine behind it. The engine must be testable on
one machine (two engine instances over one socket or an in-memory duplex),
and it must not fake a network path that does not exist.

## 2. Placement

```
apps/desktop/src/services/file_transfer.{hpp,cpp}   engine: framer, sender, receiver, TCP adapter
apps/desktop/tests/file_transfer_test.cpp           in-memory duplex + TCP loopback suites
```

QtCore only for the engine; the TCP adapter adds Qt6::Network. The desktop
library already links both.

## 3. Frame transport seam

`TransferTransport` (abstract QObject): `send_frame(QByteArray)` plus a
`frame_received(QByteArray)` signal. One instance per endpoint direction
pair. Concrete forms:

- **In-memory duplex** (tests): signal-to-slot wiring between two endpoints.
- **TCP loopback adapter** (tests / same-machine demo): `QTcpServer` accept +
  `QTcpSocket`, 4-byte length prefix reassembly.
- **libdatachannel data channel** (future, DDC chain): binary messages map
  1:1 to frames; no engine change expected.

## 4. Wire protocol

Frame = `u32be total_len | u8 type | body`. All JSON bodies are UTF-8
compact `nlohmann`-free Qt JSON (`QJsonDocument`), keys short and stable.

| type | direction | body |
|------|-----------|------|
| OFFER (0x01) | sender → receiver | JSON `{id, name, size, sha256(hex, 64), chunk, purpose}` |
| ACCEPT (0x02) | receiver → sender | JSON `{id, offset}` — offset = resume base (0 fresh) |
| REFUSE (0x03) | receiver → sender | JSON `{id, reason}` reason: `name` / `size` / `exists` / `io` |
| CHUNK (0x04) | sender → receiver | JSON `{id, seq, offset, size}` + raw payload bytes appended after the JSON |
| ACK (0x05) | receiver → sender | JSON `{id, seq, offset}` — the confirmed offset (resume base for UI-SEND-004) |
| DONE (0x06) | sender → receiver | JSON `{id}` after last ACK |
| RESULT (0x07) | receiver → sender | JSON `{id, ok, reason?}` ok=true after digest match and atomic rename |

Flow is stop-and-wait: sender sends one CHUNK, waits for its ACK, then the
next. Sequential ACKs give an unambiguous confirmed-offset log.

## 4b. Resume (UI-SEND-004)

The receiver persists `<name>.part.meta` (JSON: `id`, `name`, `size`,
`sha256`, `chunk`) next to the `.part` file at ACCEPT time. On a re-OFFER
after a link drop (sender reconnects with the same transfer id):

- meta `id` + `sha256` match the offer and the `.part` size is within the
  offer size → resume: re-hash the existing `.part` content, continue at
  its byte size; chunk sequence numbers derive from the offset
  (`seq = offset / chunk`), so no sequence state needs persisting.
- meta missing / mismatched / `.part` oversized → discard both, restart
  from 0 (never resume across different files).
- ACCEPT replies the confirmed offset; the sender seeks there and continues.

Interruption cleanup policy: failures caused by bad data (digest mismatch,
sequence, oversize, io) delete the `.part` and its meta; interruptions
(timeout, receiver destroyed while active) **keep** them — they are the
resume base the reconnect continues from. A fresh transfer overwrites them.

## 4c. Link transfer (UI-SEND-005)

A link share rides the same transport seam and RESULT semantics as files:

| type | direction | body |
|------|-----------|------|
| LINK (0x08) | sender → receiver | JSON `{id, url}` — the complete original link |
| RESULT (0x07) | receiver → sender | `{id, ok, reason?}` — ok=true once the link is delivered to the app |

- Sender side is `LinkTransferSender`: send LINK, await RESULT (same
  watchdog), terminal states done / refused (receiver reason) / failed.
- Receiver rules: LINK while a file transfer is active → RESULT `busy`
  (the file slot stays untouched); idle → validate → emit
  `link_received(id, url)` and RESULT ok=true.
- Validation at engine level: non-empty after trim, ≤ 4096 chars, no
  control characters — the **complete original link** must survive the
  round trip byte-identical; scheme filtering is the app's job (its URL
  detector decides what is downloadable).
- The engine never auto-creates downloads: `link_received` is a handoff
  signal. The desktop page offers 新建下载, which opens the add-download
  dialog with the URL prefilled (user confirms — optional, not automatic).

## 4d. Transfer-event records (UI-SEND-006)

Share records are the app-level ledger fed by transfer events:

- Every send (file or link) creates a record with a pre-generated id and
  machine-readable status `sending`; the engine's events drive it:
  progress → in-session progress line, finished(ok) → `completed`,
  finished(!ok) → `failed`, user cancel → `canceled`. Four states are
  distinct in storage (canonical keys; display maps through
  `share_status_label`, legacy free-text like 本机演示 passes through).
- Records never store one-time codes: `add_share_record` rejects any
  record whose content / target / method equals a live 6-digit code
  (digit-normalized compare).
- The app layer only; the engine stays record-agnostic (signals only).

## 4e. Clipboard sync (UI-SYNC-001)

Clipboard sync rides the same transport seam and frame family:

| type | direction | body |
|------|-----------|------|
| CLIPBOARD (0x09) | any peer → any peer | empty JSON; **raw payload = UTF-8 text** |

- `ClipboardSyncService` (apps/desktop/src/services/clipboard_sync.hpp):
  binds a `TransferTransport`, hooks `QClipboard::dataChanged`, and
  mirrors plain text to the peer. Fire-and-forget — no ACK, no retry;
  best effort by design.
- **Switch is the single source of truth**: `LocalStore` `sync.clipboard`
  is read live on every outbound event and every inbound frame. Toggling
  the page switch (persisted immediately) stops propagation in both
  directions — nothing is sent, nothing is applied.
- Loop suppression: the text most recently applied from the remote
  (`last_applied_`) is not re-sent when our own `dataChanged` fires for
  it. Consequence: re-copying identical text locally is not propagated
  (the peer already has it) — accepted trade-off.
- Gates (both directions, whole entry skipped — never truncated):
  plain text only (`QClipboard::text()`, empty ⇒ non-text content),
  UTF-8 payload ≤ 512 KiB (`kMaxClipboardBytes`).
- `text_received(text)` is the UI handoff signal; the service never
  touches focus or notifications.
- Real cross-machine transport = the DDC chain, same as file transfer;
  loopback/in-memory transports carry tests until then.

## 4f. Download history sync (UI-SYNC-002)

Periodic/one-shot push of the local download list to paired peers:

| type | direction | body |
|------|-----------|------|
| TASKSYNC (0x0A) | any peer → any peer | JSON `{device, records:[{id, name, state, t}]}` |

- `device` = sender's display label (the host supplies it; engine does
  not guess identity). `state` = opaque machine string passed through
  from the task snapshot (display mapping stays app-side). `t` =
  updated-at epoch ms — merge clock.
- Merge rules (apps/desktop/src/services/task_history_sync.hpp):
  key = (task_id, source device) — the same task seen from two devices
  stays two rows; within one key the record with the greater `t` wins;
  merge is idempotent (re-push ⇒ no duplicates, no state regression).
- Storage: `LocalStore::synced_downloads()` / `save_synced_downloads()`
  — records are stored verbatim after merge, so the "no duplicates"
  invariant lives in `merge_synced_downloads` (tested pure).
- Gates: `sync.download_history` switch is live-read on both outbound
  push and inbound merge — off stops propagation both ways.
- Caps: ≥ 1 record per frame, ≤ `kTaskSyncMaxRecords` (200) per frame;
  entries with empty task_id are dropped at build time. Records carry
  no URLs/secrets beyond the display fields listed above.
- Fire-and-forget like clipboard sync (no ACK). Real transport and the
  push cadence belong to the DDC chain host.

## 4g. Personal dictionary sync (UI-SYNC-003)

Snapshot-with-tombstones sync of the user dictionary:

| type | direction | body |
|------|-----------|------|
| DICTSYNC (0x0B) | any peer → any peer | JSON `{device, entries:[{w, on, t}]}` |

- **Store owns the truth**: `LocalStore::dictionary_entries()` — one
  row per word `{word, present, updated_at}`; deletions keep the row as
  a tombstone (`present=false`). `dictionary_words()` returns present
  words only. `add_dictionary_word` / `remove_dictionary_word` bump
  `updated_at` (wall clock, ms).
- **Why tombstones**: a plain union of word sets resurrects deleted
  words on the next merge. With tombstones + entry-wise `t`-wins merge
  (`merge_dictionary_entries`), delete beats the older add everywhere
  and a later re-add beats the older tombstone — both ends converge to
  the same word set after each side pushes once.
- Merge is idempotent, keyed by word; strict `>` wins (ties keep the
  local row — no oscillation).
- Gates: `sync.dictionary` switch live-read both directions, same as
  4e/4f. Caps: empty words dropped, ≤ `kDictSyncMaxEntries` (500) per
  frame, words ≤ 64 chars (validation at store add).
- Service (`dictionary_sync.hpp`): `push_snapshot(device)` reads the
  real store and sends; inbound frames merge + save + `merged` signal.

## 4h. Phrase sync (UI-SYNC-004)

Quick-phrase library sync — same snapshot-with-tombstones shape as 4g,
plus **modify** as a first-class op:

| type | direction | body |
|------|-----------|------|
| PHRASESYNC (0x0C) | any peer → any peer | JSON `{device, entries:[{id, text, on, t}]}` |

- Store: `PhraseEntry{id, text, present, updated_at}` — id is stable
  across modify (modify = same id, new text, newer t); delete keeps the
  row as a tombstone. `add_phrase` / `modify_phrase` / `remove_phrase`
  bump `updated_at`; `phrases()` returns present texts in stored order.
- Merge (`merge_phrase_entries`): key = id, entry-level `t` strictly
  wins — newest of add/modify/delete applies everywhere, ties keep the
  local row (no oscillation), re-merge idempotent. Mutual push ⇒ both
  ends converge to the same id → text mapping.
- Switch semantics: `sync.phrases` gates propagation only — turning it
  off stops both directions but **never touches local data** (phrases
  stay in the store; the switch is a sync gate, not a data switch).
- Caps/gates identical to 4g (empty text dropped, ≤
  `kPhraseSyncMaxEntries` 500 per frame, text ≤ 256 chars at store).

## 5. Receiver rules

- Save to `<save_dir>/<name>.part`; incremental `QCryptographicHash::Sha256`
  while writing.
- Name sanitize: reject path separators, `..`, leading dots, empty names.
- Size gate: refuse offers above `max_file_size` (default 2 GiB) before any
  payload flows.
- Final name: refuse if the target already exists (no silent overwrite).
- DONE: compare computed digest with OFFER digest; match → rename `.part` to
  final; mismatch / IO error → delete `.part`, RESULT fail. No partial file
  is ever left under its final name.
- Every failure answers with REFUSE/RESULT + a machine-readable reason and
  cleans the `.part` file it created.

## 6. Sender rules

- Compute SHA-256 of the source before OFFER (streams, does not load whole
  file).
- Sequential CHUNK/ACK; watchdog timer (default 30 s, configurable) on any
  awaited reply → state `failed`.
- Terminal states: `done` / `failed` / `refused`; `refused` carries the
  receiver's reason.

## 7. Acceptance (UI-SEND-003)

1. Two engines over in-memory duplex: random file byte-identical at the
   receiver, SHA-256 equal, `.part` cleaned.
2. Multi-chunk reassembly: file spanning N chunks with ACK-per-chunk.
3. Corrupted chunk in flight → receiver fails the transfer, no final file,
   no `.part` residue.
4. REFUSE paths exercised: existing final file, oversize offer, bad name.
5. Empty file and UTF-8/space filenames round-trip.
6. Two engines over real TCP loopback (adapter): checksum equality end to
   end.
