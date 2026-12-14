---
title: "SkyEngine Documentation"
description: "Index of SkyEngine technical documentation."
updated: "2026-11-15"
---

## SkyEngine Documentation

Technical documentation for engine contributors and technical users. All documents are written in English, in
Markdown, and grounded in the current repository state.

### Architecture

- [Multi-Platform Support](architecture/platform-support.md) - per-OS status of window/input/filesystem/process
  backends and RHI, with open TODOs and build caveats.

### Modules

- [Network Module](modules/network.md) - backend-swappable multiplayer transport, multi-lane I/O & buffer pooling,
  sessions, replication v2, client prediction & lag compensation, world sync, lockstep, control plane, cluster RPC,
  and editor diagnostics (`Network`, `NetworkControl`, `NetworkCluster`, `NetworkReplication`, `NetworkPrediction`,
  `NetworkEcs`, `NetworkWorld`, `NetworkLockstep`, `Network.Editor`).

### Plugins

- [Asio Network Backend](plugins/network-asio.md) - standalone Asio multi-lane TCP/mTLS (`AsioTcpTlsBackend`),
  RFC 6455 WebSocket `ws`/`wss` (`AsioWebSocketBackend`), and HTTP/1.1 control server (`AsioControlServer`).
- [ENet Network Backend](plugins/network-enet.md) - reliable/unreliable UDP channels over ENet.
- [GNS Network Backend](plugins/network-gns.md) - encrypted reliable/unreliable UDP transport over Valve
  GameNetworkingSockets (X25519 + AES-256-GCM).
- [PVS Plugin](plugins/pvs.md) - precomputed visibility: render-independent core, runtime culling glue, streaming,
  visibility queries and serialization.

### Editor

- [Editor Framework Design](editor/editor-framework-design.md) - startup/project-manager flow and overall layout
  design for the sandbox (non-Qt) editor.
- [Editor Framework Status](editor/editor-framework-status.md) - current implementation state, build/run, gotchas,
  and next steps (session handoff).
- [Reflection Widget Framework](editor/reflection-widget-framework.md) - reflection-driven editor property UI.
- [Play-In-Editor (PIE)](editor/play-in-editor.md) - world duplication, the play session, and editor controls.
- [Editor UI Sizing & DPI Scaling](editor/ui-sizing-and-scaling.md) - single style source, content-derived sizing, DPI/UI scaling.
- [Editor Toolbar](editor/editor-toolbar.md) - quick-action toolbar (Open/Save/Undo/Redo), with a UE/JetBrains/VS Code/Unity comparison.

### Features

- [Soft-Body Technology and Architecture Comparison](features/softbody-technology-comparison.md) - simulation
  families, versioned solver/library evidence, mobile tradeoffs, and alternative coexistence architectures.
- [Multi-Provider Deformable Integration Plan](features/softbody-integration-plan.md) - scene-based selection,
  interaction domains, engine contracts, assets, Aurora presentation, mobile budgets, and delivery gates.
- [Weather System and Aurora Environment Rendering](features/weather-system-design.md) - weather simulation,
  engine/weather ownership, W1/E1/W2a/W2b/W2c and physical initial-release status and decoupling audit, adaptor integration and staged delivery.
- [Weather Sky Atmosphere Fog and Clouds on Aurora](aurora/environment-rendering-design.md) - Weather render
  features, shared optical transport, fog/cloud lighting, Aurora composition and resource requirements.
- [Asset Pipeline](features/asset-pipeline.md) - source identities, the mounted source namespace, product bundles,
  loading, on-demand cook, cook configuration and the dependency graph.
- [Game Project Build & Packaging](features/game-project-build.md) - creating a project, building its module,
  application identity/signing, platform IDE project generation, and the product-bundle packaging model.
- [Cross-Platform Determinism](features/cross-platform-determinism.md) - constraints for bit-identical results
  across platforms: fixed-width integers, byte/char handling, endianness, floating point, ordering, and the
  `SKY_DETERMINISTIC_FP` build option.
- [World Subsystems](features/world-subsystems.md) - the declarative world subsystem registry, `WorldDesc`,
  JSON persistence, and the editor world-config surface.
- [Shader System](features/shader-system.md) - aurora's slang-based shader pipeline and the pre-generated
  `GlobalBlock.gen.h` (how and when to regenerate it for cross builds).

### Adding documents

- One topic per file; group by `architecture/`, `modules/`, `plugins/`, `features/`, or `guides/`.
- Start each file with YAML frontmatter (`title`, `description`, optional `module`, `updated`).
- Use `##` as the top-level heading inside the body (the title lives in the frontmatter).
- Add a link here whenever a document is added.
