# Design: Device Direct Connection (P2P) — Device Code & NAT Traversal

> Status: hardware fingerprint and public Relay confirmed. An interim
> leaderless group model is accepted; membership and recovery details will be
> reviewed during implementation.
> Scope: give Falcon real device-to-device direct connections, replacing the
> current local-only pairing UI.

## 1. Problem

The current desktop pairing flow (`apps/desktop/src/dialogs/flow_dialogs.cpp`,
`ShowCodeDialog` / `PairCodeDialog`) is **local-only**: `LocalStore::issue_code()`
generates a random 6-digit code into a local JSON file with a 120 s TTL, and
`verify_code()`/`consume_code()` check that same local file. No network exists
behind the UI — the peer device is never contacted. Device IDs are
`make_id("dev_")` = timestamp + random, so identity does not survive a
reinstall.

## 2. Direct Paths and Public Relay

Falcon addresses a selected device by its authenticated endpoint public key.
It prefers a reachable direct candidate, including a candidate on the LAN.
Off the LAN, the devices connect outbound to a configured public Relay and
exchange authenticated connection candidates through a signaling service.
They attempt a direct path while the Relay provides a way to reach the peer.
When the transport can move to a verified direct path, it prefers it.
If a path change requires reconnecting, an in-progress transfer resumes from
its verified offset. [iroh connection model](https://www.iroh.computer/blog/iroh-on-QUIC-multipath)

The Relay is publicly reachable. Access is scoped to authorized endpoints.
Signaling and encrypted forwarding can share a deployment, with separate
authorization. The Relay uses routing metadata and forwards encrypted
payloads. Group membership and device operation permissions are verified
separately. If the Relay is unavailable, endpoints can still use a known
reachable direct path. Otherwise the app reports a connection failure and
retries with backoff. Measure the direct-connect rate on Falcon deployments.

## 3. Hardware Fingerprint and Endpoint Identity

1. **Hardware fingerprint.** Use a reliable TPM 2.0 EK public key where
   available, falling back to DMI/SMBIOS hardware identifiers. Normalize
   the selected inputs on-device and keep raw identifiers off the wire.
   With no reliable hardware input, use a random identifier stored on disk.
2. **Endpoint key.** Each device generates a separate signing key and keeps it
   in protected local storage. Enrollment binds its public key to the device
   record. The hardware fingerprint helps identify the same machine.
   Authentication requires proof of possession of the endpoint key.
3. **Device code.** Render the hardware identifier as a short checked display
   code, such as `FLCN-7K3AB-9QM2X-D4`. Invitations carry separate
   short-lived credentials for enrollment.

When the hardware and fingerprint source stay the same, reinstalling the OS
can yield the same device code. Trust continues if the original endpoint key
remains available. A replacement key requires fresh authorization. This also
covers VM clones that report an identical fingerprint. The existing `DeviceId`
module derives a signing key from hardware inputs. Integration needs to
separate hardware identification from endpoint authentication.

## 4. Implementation stack (C++17, decision)

| Option | Verdict |
|---|---|
| **A. libdatachannel** (chosen) | C/C++ WebRTC data channels with ICE for path selection and TURN for Relay fallback |
| B. quiche/msquic + hand punching | more modern wire, but punching + relay all hand-written |
| C. iroh sidecar process | separate process and version lifecycle |
| D. reuse syncbond | pairing protocol reference only; it is an oplog sync engine, wrong fit for bulk file transfer |

OpenSSL 3.x is already in the tree (`libs/core` links `OpenSSL::Crypto`).

## 5. Module placement (matches repo layering)

```
libs/protocols/include/falcon/protocols/net/device_id.hpp     hardware-derived device identifier
libs/protocols/src/net/device_id.cpp
libs/protocols/include/falcon/protocols/net/peer_punch.hpp    hole-punch session (iroh-style simultaneous UDP)
libs/protocols/src/net/peer_punch.cpp
apps/daemon/src/rpc/                                          expose pair/status methods over JSON-RPC
```

`libs/protocols/src/net/port_mapper.{hpp,cpp}` supplies UPnP/NAT-PMP
mapping candidates where available. In the production connection flow, ICE
evaluates candidate paths. The independent UDP probe provides module-level
evidence. Connection integration validates actual transfers over the
selected direct and Relay paths.

## 6. Wire summary

- Pairing: SPAKE2-derived session key (pattern follows syncbond's RFC 9382
  usage), mutual key confirmation, then Ed25519 identity exchange.
- Signaling: the public deployment lets authenticated devices exchange
  connection candidates and locate online endpoints.
- Transport: WebRTC data channels use DTLS over a selected direct or TURN
  path. Bind the negotiated transport fingerprint to the paired device key.
  Validate DTLS negotiation and path changes using the selected build.
  [ICE RFC 8445](https://datatracker.ietf.org/doc/html/rfc8445) ·
  [libdatachannel](https://github.com/paullouisageneau/libdatachannel)

## 7. Acceptance (user-visible)

1. Two Falcons on different LANs exchange device codes → direct UDP path
   established, measured (not assumed) direct/relay split logged.
2. OS reinstall or disk swap with unchanged hardware input → same device code.
   A retained endpoint key reconnects. A replacement key requires authorization.
3. Blocking the direct path exercises encrypted public Relay fallback.
   A reachable LAN path still works when the Relay is unavailable.
4. With three devices in a group, switching off the first member leaves the
   other two able to operate within their permissions.
   [Group authority discussion](function-plans/03-devices.zh.md#f09)
