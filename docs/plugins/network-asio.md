---
title: "Asio Network Backend"
description: "Standalone Asio + OpenSSL 3.0.18 Cluster TCP/mTLS transport and non-blocking HTTP/1.1 Control server."
module: "network-asio"
updated: "2026-12-13"
---

## Overview

`plugins/network-asio` provides the cloud-native `Cluster` and `Control` transport implementations for the
[Network module](../modules/network.md). It builds strictly on **Standalone Asio** (`asio-1-30-2`, `ASIO_STANDALONE`,
zero Boost dependency) and **OpenSSL 3.0.18**.

| Build switch | Source | Default |
|---|---|---|
| `SKY_BUILD_NETWORK_ASIO` | `plugins/plugins.json` | `ON` (skipped on `SKY_MOBILE`) |

## Targets

| Target | Type | Links | Contents |
|---|---|---|---|
| `AsioNetwork.Static` | STATIC | `Network`, `NetworkControl`, `3rdParty::asio`, `3rdParty::openssl` | `AsioTcpTlsBackend`, `AsioWebSocketBackend`, `AsioControlServer` |
| `AsioNetwork` | MODULE | `AsioNetwork.Static`, `Framework` | `AsioNetworkModule` (`Cluster` role registration), `plugin.json` |
| `AsioNetworkTest` | TEST | `AsioNetwork.Static`, `NetworkCluster`, googletest | TCP conformance, real mTLS conformance & Cluster RPC, 4-lane `OwnedThread` sharding, live HTTP/1.1 control server, RFC 6455 `ws://` and `wss://` conformance |

## Components

- **`AsioTcpTlsBackend`** (`INetBackend`): length- and sequence-framed TCP stream transport with optional OpenSSL
  3.0.18 TLS/mTLS (`AsioTlsConfig` accepts both PEM memory buffers and file paths) and optional multi-lane
  `io_context` sharding (`ioLaneCount > 1` enables `supportsPerLanePump = true`, `PumpLane`, and `WakeupLane` with
  `ConnectionIdHash` lane pinning). Reports `reliable = true`, `ordered = true`, `encryption = tls.enabled`,
  `realSendSequence = true`, `wakeupSupport = true`, `maxPayload = 16384`. All Asio calls use non-throwing
  `asio::error_code` overloads.
- **`AsioWebSocketBackend`** (`INetBackend`): RFC 6455 WebSocket backend supporting plaintext (`ws://`) and OpenSSL
  TLS/mTLS (`wss://`), HTTP Upgrade with SHA-1/Base64 `Sec-WebSocket-Accept`, client masking, binary frames,
  fragmented message reassembly, Ping/Pong, and Close frames for browser/Wasm interoperability.
- **`AsioControlServer`**: non-blocking HTTP/1.1 listener dispatching `/healthz`, `/readyz`, `/metrics`,
  `/admin/drain`, and `/admin/redirect` to `ControlPlaneService`, plus `SendHttpRequest` helper.
- **`AsioNetworkModule`**: registers `AsioTcpTlsBackend` under `NetworkRole::Cluster` in `NetworkBackendRegistry`.

## Third-party packaging

Standalone Asio is declared in `cmake/thirdparty.json` (`asio-1-30-2`, header-only with `cmake/patches/asio.patch`)
and discovered via `cmake/thirdparty/Findasio.cmake`. OpenSSL 3.0.18 is discovered via `cmake/thirdparty/Findopenssl.cmake`.
