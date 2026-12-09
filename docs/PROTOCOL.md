# Maze Connect wire protocol

Status: implemented. This document is the contract that
`core/src/{discovery,pairing,transport,protocol}` and the Kotlin
equivalents in Maze-Connect-Mobile both satisfy; the two implementations
must stay in lock-step (see `mazeconnect::core::kProtocolVersion` /
mobile `Version.kt`).

## Discovery

Unauthenticated, LAN-only, informational only. Periodic (~5s) UDP multicast
`announce` datagram on `239.255.83.10:38271` (subnet broadcast fallback if
multicast is filtered):

```json
{ "protocolVersion": 2, "deviceIdHash": "...", "deviceName": "...", "deviceType": "desktop|mobile", "pairingPort": 0 }
```

Nothing from this beacon is trusted beyond populating a "nearby devices"
list — no capability, filename, or identity claim in it is acted on before
pairing completes.

## Transport

TCP + TLS 1.3 only, hard-pinned `min == max` version (no TLS 1.2 fallback,
ever, on either stack). Mutual auth via self-signed X.509 certs wrapping
each device's long-term EC P-256 identity keypair.

Confidentiality and integrity of the payload come from TLS 1.3 itself.
There is deliberately no second encryption layer inside it: the plan
sketched one, but rolling an additional hand-built AEAD layer over an
already-authenticated channel adds key-management and nonce-reuse failure
modes without addressing any threat TLS 1.3 leaves open here. What *is*
layered on top is an application-level replay window (below), because
message ordering across reconnects is a property TLS does not give us.

## Pairing (TOFU + SAS)

1. User selects a discovered device; a TLS 1.3 connection opens with the
   peer cert intentionally unverified. This insecure window exists *only*
   inside the explicit, user-initiated pairing flow — never reachable from
   the normal post-pairing connection path.
2. Three messages, not two. The nonce exchange is **committed**: the
   initiator sends only a hash of its nonce first, and opens it after the
   responder has already sent its own.

   ```
   initiator -> responder : PairRequest  { commitment = commit(N_i) }
   responder -> initiator : PairResponse { nonce = N_r }
   initiator -> responder : PairReveal   { nonce = N_i }
   ```

   `commit(n) = SHA-256("maze-connect/sas-commit/v1" || len‖n)` — its own
   context string, so it can never collide with the SAS hash over the same
   nonce. The responder checks `commit(N_i)` against what it was sent and
   aborts the link on a mismatch, in constant time.

   Without this round the SAS is worth nothing: a man-in-the-middle running
   both halves finishes the far side first, fixing that code, then searches
   its own nonce until the near side's code matches. Six digits is 10^6 —
   under a second — and then both users see the same number and confirm.
   The commitment is what stops either side moving its contribution after
   learning the other's.
3. Both derive a 6-digit Short Authentication String from
   `SHA-256("maze-connect/sas/v1" || len‖initiatorKey || len‖responderKey ||
   len‖initiatorNonce || len‖responderNonce)`, taking the leading 31 bits
   mod 10^6. Every field is length-prefixed so concatenation is
   unambiguous. See docs/THREAT_MODEL.md for why this is bound to public
   keys rather than the TLS exporter secret.
4. Both users confirm the codes match on-screen. Only then is the peer's
   public-key fingerprint persisted to the pinned-device store.
5. Every later connection must match the pinned fingerprint exactly; on
   mismatch, hard-fail with a visible warning — never silently re-prompt
   TOFU.

## Framing

4-byte big-endian length-prefixed frames. A frame is `[1 byte type][4 bytes big-endian length][payload]`, where type
is `0x01` control or `0x02` data. Control-plane payloads are JSON
with a receiver-enforced max size (rejected before the full frame is
buffered if the length prefix alone exceeds the cap). File-transfer chunks use data frames carrying
`[4 bytes big-endian transferId][chunk]` — no base64 wrapping, and several
transfers may interleave. Per-session
monotonic counters + a replay window sit on top of TLS 1.3's own record
protection. Per-peer token-bucket rate limiting applies to pairing attempts
and new connections.

## Control-message envelope

Every control frame carries the same three envelope keys, kept short because
they are on every message:

```json
{ "v": 2, "t": "hello", "c": 1, ... }
```

* `v` — protocol version. A mismatch is a **hard stop**: the message is
  refused and there is no negotiation down to an older dialect.
* `t` — message type. An unrecognised name is a protocol violation, never
  guessed at.
* `c` — per-session monotonic counter. `0` is reserved, so an absent or
  zeroed counter can never be a valid first message.

Receivers re-validate every field they read: strings are length-bounded and
refused if they carry control characters, integers are range-checked, and
base64 fields must decode to exactly the expected length. No accessor ever
returns an unchecked peer-supplied value. The single exception is named
`unvalidatedObject()`, so that it cannot be reached for by accident — it is
used for the dashboard snapshot, whose fields are then bounded individually
by the consumer.

## Capability negotiation

`hello` must be the first message on any link; everything downstream — the
device id a pairing is filed under, the capability set, the paired-id
consistency check — is established by it.

```json
{
  "v": 2, "t": "hello", "c": 1,
  "deviceId": "...",
  "deviceName": "...",
  "deviceType": "desktop|mobile",
  "capabilities": ["fileTransfer", "systemStatus"],
  "appVersion": "..."
}
```

`capabilities` is what this build **implements**, which is not the same as
what the peer may use. A capability only arms when both peers advertise it
*and* the local user has enabled it for that specific device. An
advertisement alone grants nothing, and pairing grants nothing beyond
identity.

| Capability | Default | Messages |
| --- | --- | --- |
| `fileTransfer` | on — every incoming file still prompts | `fileOffer` / `fileAccept` / `fileReject` / `fileComplete` / `fileCancel` |
| `systemStatus` | on | `statusRequest` → `statusReport` / `statusUnchanged` |
| `commands` | on | `commandList` → `commandCatalog`, `commandRun` → `commandResult` |
| `ai` | on | `aiModels` → `aiModelList`, `aiPrompt` → `aiChunk`* → `aiDone` |
| `guardControl` | on | `guardStatus` → `guardReport`, `guardRequest` → `guardResult` |
| `openOnPhone` | on | `openOnPhone` (computer → phone only) |
| `media` | on | `mediaRequest` → `mediaState`*, `mediaCommand` |
| `phoneStatus` | on — the phone owner can switch it off | `phoneStatusRequest` → `phoneStatus` (computer asks, phone answers) |
| `findPhone` | on — the phone owner can switch it off | `findPhone` → `findPhoneResult`* (computer → phone) |
| `shareText` | on | `shareText` (phone → computer only) |
| `remoteInput` | **off — opt-in per device on the computer** | `inputSession` → `inputState`*, `inputEvent` |
| `presenter` | on | `inputSession` (mode `presenter`) → `inputState`*, `inputEvent` (slide keys only) |
| `clipboardSync` | on, but each side's owner switch starts off | `clipboardSync` (both ways) |
| `sharedFolder` | on | `folderList` → `folderListing`, `folderFetch` → `folderFetchResult` + a `fileOffer` |
| `approval` | **off — opt-in per device on the computer**, and only once the phone has sent a key | `approvalKey`; `unlockRequest` → `approvalRequest` → `approvalResponse` → `approvalResult`; `approvalCancel` |
| `lockPhone` | on — the phone owner's switch starts off | `lockPhone` → `lockPhoneResult` (computer → phone) |

Every capability is granted by pairing and revocable per device on the
computer. A message is only ever sent to a peer that advertised the
capability it belongs to, so a capability can be added without a protocol
version bump: an older peer never advertises it and is never sent it.

Transfer ids are scoped to the device that offered them. A `fileAccept`,
`fileCancel`, `fileComplete` or data frame from any other device for the
same id is ignored (or, for a data frame, drops that link).

Each side keeps its own id for an incoming transfer and maps the sender's id
to it per link, so two devices that both send their transfer 1 at the same
time never meet. The wire always carries the sender's id.

### Batches, folders and checksums

All three are optional fields; a peer that does not know them reads a plain
offer and asks once per file, as before.

```json
{ "v": 4, "t": "fileOffer", "c": 20, "transferId": 41, "filename": "a.jpg", "size": 204800,
  "batch": "9f2c…", "batchCount": 120, "batchSize": 734003200, "path": "Holiday/Day 1" }
{ "v": 4, "t": "fileComplete", "c": 31, "transferId": 41, "sha256": "<base64, 32 bytes>" }
```

- **`batch`** (≤ 64 chars), **`batchCount`** (≤ 1000), **`batchSize`**: the
  files of one send. The receiver shows the batch as one question. When the
  user accepts it, the rest of that batch is taken without asking — only
  within the smallest count and size any of its offers announced, and only
  for ten minutes. A batch the user did not accept still asks.
- **`path`**: the folder below the receiver's inbox the file goes into,
  `/`-separated, at most 16 levels and 1024 characters. Each part goes
  through the filename rule; empty, `.` and `..` parts, a leading `/` and
  backslashes refuse the offer. The receiver creates the folders one by one,
  refuses a symlink anywhere on the way, and checks the canonical result is
  still inside the inbox.
- **`sha256`** on `fileComplete`: the hash of the bytes sent. When present
  the receiver compares it and discards a file that does not match.

A sender streams one file at a time to each device, in the order offered;
the rest wait accepted. A receiver registers up to 2000 accepted transfers
but opens at most 16 files at once — a file opens with its first data. The
largest file is 64 GiB.

Each device can be set, on the receiving side only, to have its files taken
without asking ("auto-accept"). It is off by default and set per device.

### Media cover art

A player entry in `mediaState` may carry `artKey` (hex, names the picture)
and `artwork` (base64 JPEG, at most 320 px on its longest edge), read from the
player's `mpris:artUrl` — a local file or an http(s) address, at most 16 MB
read and only if it decodes as an image. The computer sends `artwork` once
per key per device; later states carry only `artKey`, and the receiver shows
the picture it kept. A new `mediaRequest` sends the covers again. Receivers
take the picture only as strict base64 of a JPEG no larger than 1024 px.

### Computer ↔ computer

A computer paired with another computer uses the same requests a phone makes
(`statusRequest`, `commandList`/`commandRun`, `mediaRequest`/`mediaCommand`,
`folderList`/`folderFetch`). The answers are taken only as answers to a
request it made, from the device it asked. The asked side's own per-device
switches decide whether it answers, exactly as for a phone.

## systemStatus

`statusRequest` carries nothing but the envelope. That is the whole of the
requester's influence: it cannot name a probe, pass an argument, or make the
desktop's status helper run more often than that helper's own cache allows.

`statusReport` answers with **either** a snapshot or a reason there isn't
one, as one message type rather than two:

```json
{ "v": 2, "t": "statusReport", "c": 9, "status": { "hostname": "...", "metrics": [...], ... } }
{ "v": 2, "t": "statusReport", "c": 9, "error": "maze-tools is not installed" }
```

The snapshot is nested under `status` rather than flattened into the
envelope, so no future field of it can collide with `v`, `t` or `c`.

A report is only accepted from a device the receiver actually asked. Being
paired is not by itself a licence to put content on someone's screen.

## media

The computer's MPRIS players (anything in the desktop's own media controls)
and its default output volume.

`mediaRequest` carries `subscribe`. It is always answered with one
`mediaState`; with `subscribe: true` the computer also pushes a `mediaState`
whenever a player changes, until a request with `false` arrives or the link
drops. Only a device that asked may have a `mediaState` shown.

```json
{ "v": 4, "t": "mediaRequest", "c": 4, "subscribe": true }
{ "v": 4, "t": "mediaState", "c": 7, "media": {
    "players": [ { "id": "spotify", "name": "Spotify", "status": "playing",
                   "title": "…", "artist": "…", "album": "…",
                   "lengthMs": 231000, "positionMs": 12000,
                   "canPlay": true, "canPause": true, "canNext": true,
                   "canPrevious": false, "canSeek": true, "volume": 50 } ],
    "active": "spotify", "systemVolume": 40, "systemMuted": false,
    "notice": "Spotify has no previous track" } }
{ "v": 4, "t": "mediaState", "c": 7, "media": { "error": "no desktop session bus" } }
```

`positionMs` is the position when the state was sent; the phone moves it
forward itself while `status` is `playing`. `volume` is absent for a player
without its own volume; `systemVolume` is absent when the computer has no
volume tool.

`mediaCommand` carries `player` (an `id` from the last `mediaState`),
`action` and `value`:

| `action` | `value` |
| --- | --- |
| `play`, `pause`, `playPause`, `next`, `previous`, `stop` | ignored |
| `seek` | position in ms (clamped to the track) |
| `setVolume` | player volume, 0–100 |
| `systemVolume` | output volume, 0–100 (`player` ignored) |
| `systemMute` | 1 mute, 0 unmute (`player` ignored) |

Both strings are looked up on the computer — the action in a fixed table,
the player among the ones it found itself — and never used to build a bus
name, a method or an argv. A command that cannot be carried out is answered
with a `mediaState` whose `notice` says why; a command that worked is
answered by the change itself. More than a few commands a second from one
device are dropped unanswered.

## phoneStatus

The phone's own reading, for the computer's dashboard. The direction is the
reverse of `systemStatus`: the **computer** asks and the **phone** answers.

`phoneStatusRequest` carries nothing but the envelope. `phoneStatus` answers
with either a reading nested under `status`, or `error`:

```json
{ "v": 4, "t": "phoneStatus", "c": 9, "status": {
    "battery": { "level": 82, "charging": true, "plug": "ac",
                 "temperature": 314, "health": "good" },
    "storage": { "free": 49392123904, "total": 274877906944 },
    "memory":  { "available": 3221225472, "total": 8589934592 },
    "network": { "type": "wifi", "signal": 3, "metered": false },
    "ringer": "vibrate", "dnd": true, "powerSave": false, "screenOn": true,
    "model": "SM-S911B", "manufacturer": "samsung", "android": "15",
    "uptimeMs": 277200000 } }
{ "v": 4, "t": "phoneStatus", "c": 9, "error": "this phone has status sharing switched off" }
```

Every field is optional. `temperature` is tenths of a degree Celsius, as
Android reports it; sizes are bytes; `signal` is 0-4 bars and only sent for
Wi-Fi. The enumerations are closed:

| Field | Values |
| --- | --- |
| `battery.plug` | `ac`, `usb`, `wireless`, `dock`, `none` |
| `battery.health` | `good`, `overheat`, `dead`, `cold`, `overvoltage`, `failure`, `unknown` |
| `network.type` | `wifi`, `cellular`, `ethernet`, `vpn`, `none` |
| `ringer` | `normal`, `vibrate`, `silent` |

What is deliberately **not** in it: the Wi-Fi network name (it needs location
permission and says where the phone is), location, IMEI, phone number,
accounts, contacts, messages, installed apps.

The computer accepts a `phoneStatus` only from a device it asked, and passes
it through `phonestatus::sanitize()`, which copies a field only if it has the
right type, is in range and — for the enumerations — is one of the values
above. A field that fails is absent, never defaulted: a battery drawn as 0%
because the reading was malformed would be a false alarm.

The phone answers either way: a refusal carries `error`, so the dashboard can
say "sharing is off on the phone" rather than wait. A phone caches its
reading for two seconds, so a fast poll costs nothing.

## findPhone

Make a phone ring so it can be found — on the alarm stream at full volume,
which is audible in silent and vibrate mode, with vibration, until someone
taps "Found it", the computer stops it, or two minutes pass.

```json
{ "v": 4, "t": "findPhone", "c": 5, "ring": true }
{ "v": 4, "t": "findPhoneResult", "c": 6, "ringing": true }
{ "v": 4, "t": "findPhoneResult", "c": 7, "ringing": false }
{ "v": 4, "t": "findPhoneResult", "c": 8, "ringing": false, "error": "ringing is switched off on this phone" }
```

The phone answers every `findPhone`, and sends `ringing: false` again when
the ringing stops on its side — tapped, timed out, or unable to play — so
the computer never shows "Stop ringing" for a quiet phone. The computer
accepts a `findPhoneResult` only while it has a ring outstanding to that
device; after a `ringing: false`, nothing more is taken until it rings again.

## shareText

Text or a link from the phone — its clipboard, or anything shared to Maze
Connect from another app — for the computer's clipboard.

```json
{ "v": 4, "t": "shareText", "c": 11, "text": "https://example.com/article" }
```

Read with `Message::text()` rather than `string()`: tab, line feed and
carriage return are allowed, because a clipboard is rarely one line. Every
other control character is refused, and so are the bidirectional overrides
and isolates (U+202A-202E, U+2066-2069), which are how a link is made to
display as somewhere it does not go. At most 16 384 characters — longer is
refused, never truncated. At most five per device in ten seconds; the rest
are dropped, so a phone cannot keep overwriting the clipboard.

The computer puts the text on its clipboard and raises a notification. An
http(s) link is **opened only if the user clicks that notification** — a
paired phone can offer a link, never open one.

## remoteInput and presenter

The phone moves the computer's pointer and types (`full`), or presses a fixed
handful of slide keys (`presenter`). The computer injects through the desktop's
RemoteDesktop portal only: the first session shows the desktop's own consent
dialog on the computer's screen, and the consent is remembered until revoked
in System Settings.

```json
{ "v": 4, "t": "inputSession", "c": 3, "start": true, "mode": "full" }
{ "v": 4, "t": "inputState", "c": 9, "active": true, "mode": "full" }
{ "v": 4, "t": "inputEvent", "c": 4, "kind": "move", "dx": 12.5, "dy": -3 }
{ "v": 4, "t": "inputEvent", "c": 5, "kind": "button", "button": "left", "action": "click" }
{ "v": 4, "t": "inputEvent", "c": 6, "kind": "scroll", "dy": -1 }
{ "v": 4, "t": "inputEvent", "c": 7, "kind": "key", "key": "c", "action": "tap", "mods": ["ctrl"] }
{ "v": 4, "t": "inputEvent", "c": 8, "kind": "text", "text": "hello" }
```

* `remoteInput` is the one capability pairing does **not** grant
  (`optInCapabilities()`): a phone that can type can open a terminal. It is
  switched on per device on the computer, and never added to an older
  pairing by the capability migration.
* A key is a **name** from a fixed table (`escape`, `enter`, `left`, `f5`,
  `volumeUp`, single letters and digits…) — never a keysym number. Modifiers
  are `ctrl`, `alt`, `shift`, `super`.
* Presenter mode accepts only `kind: key`, `action: tap`, no modifiers, and
  only `left`, `right`, `pageUp`, `pageDown`, `home`, `end`, `f5`,
  `escape`, `blank`.
* Motion is clamped to ±400 per event, scroll to ±20 steps, text to 256
  characters and refused whole if it holds control characters other than tab
  and newline, or bidi overrides. At most 240 events a second get through.
* A phone that is not allowed full control is not simply refused: the
  computer asks its owner (Deny / Allow once / Always allow) and answers
  `inputState` with `pending: true` meanwhile. The answer starts the session
  without the phone asking again; "once" lasts exactly one session; no
  answer within a minute is a refusal.
* One device at a time. A session ends after two minutes without input,
  when the link drops, when the capability is revoked (checked per event),
  or from the computer's Stop button; `inputState` with `active: false` says
  so. The computer shows a banner for as long as a session lasts.

## clipboardSync

```json
{ "v": 4, "t": "clipboardSync", "c": 12, "text": "copied text" }
```

Sent by either side when its clipboard changes and **its owner's switch** is
on; applied by the receiver only if **its** switch is on too. Read with
`text()` like `shareText`; 16 384 characters; five per device per ten
seconds. Text a password manager marked secret (`x-kde-passwordManagerHint`
on the desktop, `EXTRA_IS_SENSITIVE` on Android) is never sent. Android lets
an app read its clipboard only while focused, so a phone sends when Maze
Connect is opened.

## sharedFolder

One folder on the computer (`~/Maze Connect Shared`), and nothing else.

```json
{ "v": 4, "t": "folderList", "c": 5, "requestId": 7, "path": "Photos/2026" }
{ "v": 4, "t": "folderListing", "c": 11, "requestId": 7, "path": "Photos/2026",
  "entries": [ { "name": "a.jpg", "dir": false, "size": 204800, "mtime": 1790000000000 } ] }
{ "v": 4, "t": "folderFetch", "c": 6, "requestId": 8, "path": "Photos/2026/a.jpg" }
{ "v": 4, "t": "folderFetchResult", "c": 12, "requestId": 8, "transferId": 31 }
{ "v": 4, "t": "fileOffer", "c": 13, "transferId": 31, "filename": "a.jpg", "size": 204800 }
```

`path` is relative, `/`-separated. The computer refuses absolute paths,
backslashes, empty, `.` and `..` segments, hidden names, control characters,
more than 32 levels or 1024 characters; any symlink on the way; and any
result whose canonical path is outside the folder. Listings leave out hidden
files, symlinks and special files, 500 entries at most.

`folderPreview {requestId, path, size: "thumb"|"large"}` asks for a picture
of one image file; `folderPreviewResult` carries it as base64 JPEG (`data`,
`width`, `height`) or an `error`. The format is decided from the file's
content, files over 60 MB or 120 MP are not decoded, the decoder is asked for
the reduced size directly and capped by an allocation limit, and the JPEG is
kept under 280 KiB (160 px thumbnails, 1280 px large). At most 60 previews
per device per ten seconds and four decoding at once. A `fileOffer` for a
picture may carry the same kind of preview as `thumbnail` (480 px); older
peers ignore the field. The phone accepts a preview only as bounded, strictly
decoded base64 of a JPEG no larger than 2048 px on either edge.

A fetch answers with `folderFetchResult` **before** the `fileOffer`, on the
same ordered link. The phone accepts an offer without prompting only if its
id was promised that way, by that computer, for a fetch it made; every other
offer still asks.

## approval

A phone unlocks this computer, and approves `sudo`/polkit prompts on it,
with its owner's fingerprint. Two keys are involved and they are not the
same key: the phone's **identity** key carries the TLS link and signs with
nobody present; its **approval** key lives in the Android Keystore
(StrongBox where there is one), is created with
`setUserAuthenticationRequired` and a zero timeout, is invalidated when a
fingerprint is added, works only while the phone is unlocked, and signs one
challenge per authentication through BiometricPrompt's `CryptoObject`.

```json
{ "v": 4, "t": "approvalKey", "c": 3, "key": "<base64 SPKI DER, P-256>" }
{ "v": 4, "t": "approvalKey", "c": 3 }
```

Sent by the phone after every `hello`, and whenever its owner sets
approvals up or removes them; no `key` withdraws it. The computer keeps it
with the pairing. **Receiving a key grants nothing**: `approval` is an
opt-in capability (`optInCapabilities()`), switched on per phone in the
computer's Settings, next to the key's code (first 8 bytes of SHA-256 of
the SPKI, `XXXX-XXXX-XXXX-XXXX`) which the phone shows too. A key that
differs from the stored one switches `approval` back **off** for that phone
and closes anything open; it is not possible for a key the owner did not
look at to unlock anything. Keys that are not P-256, or carry trailing
bytes, are refused. Five per device per minute.

### What is signed

```
"maze-connect/approval/v1"
  || lp(purpose) || lp(host) || lp(user) || lp(detail)
  || lp(nonce)   || lp(code) || lp(issuedAt as decimal ASCII)
  || lp(SHA-256 of the verifying computer's identity SPKI)
```

`lp(x)` is a 4-byte big-endian length then x; strings are UTF-8. ECDSA
P-256 with SHA-256, DER-encoded (8–72 bytes). The last field the phone takes
from **its own pin** for the link the request came over, never from the
request — so an answer given to one computer is worthless to another.
`core/src/crypto/Approval.cpp`, the phone's `ApprovalSigning.kt` and
`pam/approval_core.c` build exactly these bytes; `tst_approval`,
`ApprovalSigningTest` and `test_approval_core` all assert the digest
`ecb44638…b7c7` for the same fixed challenge.

### Unlocking the screen

```json
{ "v": 4, "t": "unlockRequest", "c": 7 }
{ "v": 4, "t": "approvalRequest", "c": 12, "requestId": 3, "purpose": "unlock",
  "host": "maze", "user": "berk", "detail": "Unlock the screen",
  "nonce": "<32 bytes>", "issuedAt": 1790000000, "codeRequired": false }
{ "v": 4, "t": "approvalResponse", "c": 8, "requestId": 3, "signature": "<DER>" }
{ "v": 4, "t": "approvalResult", "c": 13, "requestId": 3, "ok": true }
```

* The phone asks; the computer never puts an unlock prompt on a phone by
  itself, and the phone takes an `unlock` challenge only from the computer
  it asked within the last 30 s.
* Refused up front, with `approvalResult` `requestId: 0`, when the
  capability is off, there is no key, the screen **is not locked** (no
  fingerprint is asked for nothing), or the phone asked more than five
  times in a minute.
* The computer verifies with the stored key, over the challenge it made and
  its own identity, checks again that the session is locked, and calls
  logind's `Session.Unlock()` on its own session (or, for the daemon, the
  user's display session) — a D-Bus call, no process, nothing from the phone
  in it. One challenge per request id; a replayed answer finds nothing open.
* `approvalCancel` closes a challenge: timeout (45 s), a newer request, the
  key changing, the capability being revoked.

### sudo and polkit (`pam_mazeconnect`)

The same messages with `purpose` `sudo` or `polkit` and `codeRequired: true`,
but the challenge is made — and the answer verified — by
`pam_mazeconnect.so`, as root, not by this app:

1. PAM makes a 32-byte nonce, takes the time, the host, the user, a detail
   (`sudo · pts/3`) and a random two-digit **code**, and writes the code to
   the terminal (or the polkit dialog). The code is **never sent**.
2. It sends the rest to this app's relay (below), which forwards an
   `approvalRequest` to every connected phone with `approval` on and a key.
3. The owner types the code on the phone and touches the sensor; the phone
   signs with the code it was given *by the owner*. The first signature is
   handed to PAM; the other phones get `approvalCancel`.
4. PAM verifies against the keys root enrolled in
   `/etc/maze-connect/approvers/<user>` and the code it showed. A signature
   over any other code does not verify, so something that only sees the
   relay cannot get an approval for a `sudo` it started out of sight: the
   owner never saw that code.
5. PAM reports `verified`, the relay sends `approvalResult`.

A phone refuses a `sudo`/`polkit` challenge that does not require a code,
raises at most six a minute per computer, and shows one approval at a time.

### The relay

`$XDG_RUNTIME_DIR/maze-connect/approval.sock`, in a directory created 0700
and refused if it is anyone else's or open to anyone else. Connections from
uid 0 only (`SO_PEERCRED`), four at once, three seconds to send the request.

```
PAM → relay  {"v":1,"purpose":"sudo","host":"…","user":"…","detail":"…",
              "nonce":"<b64>","issuedAt":n,"timeoutMs":30000}\n
relay → PAM  OK <b64 signature> <b64 verifier fingerprint>\n
             ERR <printable ASCII reason>\n
PAM → relay  {"v":1,"verified":true|false}\n
```

The relay validates the request (purpose `sudo`/`polkit` only — never
`unlock`; `user` must be the user it runs as; bounded, control-free
strings; 32-byte nonce; `issuedAt` within five minutes; timeout 5–60 s) and
answers `ERR` **at once** when no phone can approve, so sudo goes straight
to the password. Its answer is fixed-form text so that the side running as
root never parses JSON from a process it does not trust.

## lockPhone

```json
{ "v": 4, "t": "lockPhone", "c": 5 }
{ "v": 4, "t": "lockPhoneResult", "c": 9, "locked": true }
{ "v": 4, "t": "lockPhoneResult", "c": 9, "locked": false, "error": "locking is switched off on this phone" }
```

The phone locks only if its owner switched it on **and** granted Maze
Connect the device-admin `force-lock` policy (its only policy) in Android's
own dialog; switching it off removes the grant. At most three a minute per
computer. The computer takes a `lockPhoneResult` only while it has asked.
The phone says afterwards which computer locked it.

## Scope

v2 dropped notification mirroring, clipboard sync and ping/find-my-device:
KDE Connect already does those. What remains is managing the machine itself,
file transfer, and — since desktop 1.2.0 / mobile 0.14.0 — its media
players. Desktop 1.3.0 / mobile 0.15.0 added the phone's side: its status
on the computer's dashboard, find-my-phone, and sharing text to the
computer. Deferred: remote input, SMS.

Desktop 1.5.0 / mobile 0.17.0 added `approval` (unlock and sudo/polkit with
the phone's fingerprint) and `lockPhone`. Neither needed a version bump: a
message only goes to a peer that advertised its capability.
