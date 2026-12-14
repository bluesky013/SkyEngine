---
title: "GNS Network Backend"
description: "Encrypted reliable and unreliable UDP transport plugin backed by Valve GameNetworkingSockets and OpenSSL 3.0.18."
plugin: "network-gns"
updated: "2026-12-13"
---

## Overview

`plugins/network-gns` is SkyEngine's production encrypted UDP transport backend built on Valve
`GameNetworkingSockets` (`v1.6.1`), statically linked against pre-Abseil `protobuf` (`v21.12`) and SkyEngine's
bundled OpenSSL 3.0.18 (`USE_CRYPTO=OpenSSL`, `USE_CRYPTO25519=OpenSSL`, `ENABLE_ICE=OFF`).

It implements `sky::net::INetBackend` and enforces transport encryption (`k_ESteamNetworkingConfig_Unencrypted = 0`,
X25519 key exchange + AES-256-GCM) so `NetworkHostConfig::requireEncryption = true` passes on production Dedicated
Servers while plaintext backends (`plugins/network-enet`) are rejected.

## Capabilities

| Capability | Value | Notes |
|---|---|---|
| `reliable` / `unreliable` / `ordered` | `true` / `true` / `true` | Reliable via GNS lane 0, unreliable/unordered via GNS lane 1 (no HOL blocking) |
| `encryption` | `true` | Always enforced (`Unencrypted = 0`); verified via `IsConnectionEncrypted()` |
| `realSendSequence` | `true` | Exposes GNS sender `m_nMessageNumber` |
| `client` / `server` | `true` / `true` | IPv4 and IPv6 UDP sockets |
| `maxChannels` | `255` | Multiplexed via `NetworkHost` 2-byte logical channel header |
| `maxPayload` | `1200` (configurable) | MTU-friendly default for unreliable gameplay snapshots |
| `threading` | `CallerPump` + `OwnedThread` | GNS internal service thread + thread-safe send + ref-counted process runtime |

## Build & configuration

- Plugin switch: `SKY_BUILD_NETWORK_GNS` in `plugins/plugins.json` (enabled by default).
- Third-party dependencies in `cmake/thirdparty.json`: `openssl` (`3.0.18`), `protobuf` (`v21.12`), `gns` (`v1.6.1`,
  patched via `cmake/patches/gns.patch` for SkyEngine's split static OpenSSL 3.0 provider archives).
- Targets:
  - `GnsNetwork.Static` (static library linking `Network` + GNS/protobuf/OpenSSL, Framework-free production source owner)
  - `GnsNetwork` (module DLL linking `GnsNetwork.Static` + `Framework`, registering `GnsBackend` for `NetworkRole::Client` and `NetworkRole::Server`)
  - `GnsNetworkTest` (IPv4/IPv6 conformance, `requireEncryption` gate, live encryption verification, `maxConnections`, heartbeats)

## DedicatedServer usage

```bash
./output/bin/SkyDedicatedServer \
  --backend gns \
  --require-encryption \
  --bind 0.0.0.0:7777 \
  --control 127.0.0.1:8080
```
