---
title: "Network Transports Plugin"
description: "Consolidated transport plugin providing UDP (ENet) and optional Stream (Asio TCP/mTLS + WebSocket) factories for TransportRegistry."
plugin: "network"
updated: "2026-12-18"
---

## Overview

`plugins/network` is the single network transport plugin domain registered in `plugins/plugins.json` (`SKY_BUILD_NETWORK_PLUGIN`). It contains transport implementations that register independent per-session factories in `sky::net::TransportRegistry`:

| Subdirectory | Targets | Registered Names | Switch |
|---|---|---|---|
| `plugins/network/udp` | `Network.Transport.Udp.Static` / `Network.Transport.Udp` | `"udp"` (priority 100), `"enet"` (priority 90) | `SKY_BUILD_NETWORK_PLUGIN=ON` (desktop) |
| `plugins/network/stream` | `Network.Transport.Stream.Static` / `Network.Transport.Stream` | `"tcp"` (priority 80), `"ws"` (priority 70) | `SKY_BUILD_NETWORK_PLUGIN=ON` AND `SKY_BUILD_NETWORK_STREAM=ON` (desktop) |

## UDP Transport (`plugins/network/udp`)

- Backed by ENet (`3rdParty::enet`), supporting `ReliableOrdered`, `ReliableUnordered`, `UnreliableSequenced`, and `Unreliable`.
- Uses a cross-DLL refcounted `Singleton<EnetRuntime>` so `enet_initialize()` / `enet_deinitialize()` remain balanced across multiple transport instances and DLLs.
- Handles `ENET_EVENT_TYPE_DISCONNECT_TIMEOUT`, resolves ephemeral bind port `0`, implements real `StopListen()`, and drains pending reliable `Redirect` packets via `enet_peer_disconnect_later()`.

## Optional Stream Transports (`plugins/network/stream`)

- Built only when `-DSKY_BUILD_NETWORK_STREAM=ON`. Fails loudly with CMake `FATAL_ERROR` if `asio` or `openssl` is missing from `3RD_PATH`.
- Compiled with `ASIO_STANDALONE` and `ASIO_NO_EXCEPTIONS` (zero C++ exception usage).
- **`TcpTlsTransport`** (`"tcp"`): length-delimited reliable-ordered TCP/TLS/mTLS with TLS 1.2+ floor, SNI + hostname verification (`expectedServerName`), per-lane `io_context` sharding (`PumpLane`/`WakeupLane`), bounded write queue backpressure, and graceful `Redirect` flush.
- **`WebSocketTransport`** (`"ws"`): RFC 6455 binary WebSocket (`ws://` and `wss://`) with strict upgrade path/header validation, handshake-gated data frame queueing, bounded continuation/ping defenses, and per-lane sharding.

## Dependencies

- Depends on: `Network`, `Framework` (module entrypoints only), `3rdParty::enet`, and optionally `3rdParty::asio` + `3rdParty::openssl`.
- Depended on by: runtime modules (`Launcher`, `SandboxEditor`) via `configs/modules_*.json` optional dependencies; `SkyDedicatedServer` executable links static transport libraries only in its app entrypoint (`SkyDedicatedServer.Static` never links plugins directly).
