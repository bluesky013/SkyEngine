## Why

Content currently retains only WorldBuilder while generic Curve assets and tools form a separate subsystem. The approved ownership puts reusable Curve data/evaluation in Core and the asset, cook and editor support for foundation objects in Content. Framework must consume World loading through its own interface without linking Content.

## What Changes

- Merge Curve data, evaluation and algorithm tests into Core.
- Consolidate World/Curve schemas, source/product codecs and handlers in Content.Assets.Static with Content.Metadata as their unique registration owner.
- Publish the Framework-owned World loading interface from a Content.World session; keep World entities and safe assembly in Framework.
- Consolidate World/Curve builders and editors in Content; retain generic editor infrastructure and widgets in Sandbox.
- Migrate consumers, manifests, project templates and tests while preserving source/product identities and failure/lifetime contracts.

## Capabilities

### Modified Capabilities

- `assets`: foundation content ownership and persistent compatibility.
- `modules`: process metadata and session-owned World loading.
- `build`: one source owner and downward dependencies.
- `core`: generic Curve data and evaluation.
- `editor-core`: World document consumer interfaces and Content implementations.

## Impact

Core, Framework, Content, Curve, Sandbox, World asset consumers, module manifests and focused tests. This supersedes the directory/target ownership in add-curve-asset and the retained WorldBuilder-only Content scope in refactor-animation-clip-ownership. Their delivered functional evidence remains historical. Animation/Aurora assets remain with their domains. No asset-format migration is required. Implementation, specifications and the dependency diagram are prepared for one commit, subject to explicit approval of its message and file list. Archive remains outside this request.
