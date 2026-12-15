## MODIFIED Requirements

### Requirement: Linux build configuration
Linux builds SHALL configure and build `AssetTool` as a stateless batch cook CLI (with `linux` texture preset mapped to `tex_pc` and ASTC fallback where `ispc_texcomp` is unavailable), without requiring any persistent worker protocol handshake.

#### Scenario: Linux AssetTool builds as stateless batch CLI
- **WHEN** Linux CI builds and runs `AssetTool --help` or `AssetTool --cook-all`
- **THEN** it executes batch cooking directly without spawning a persistent worker IPC handshake

### Requirement: Linux priority and scope
Linux headless support SHALL cover `Core`, `Framework`, and stateless batch `AssetTool` execution for offline cooking and product auditing without relying on retired out-of-process cook worker daemons.

#### Scenario: Headless Linux batch cook and product audit succeed
- **WHEN** `AssetTool --cook-all` and `AssetTool --audit-products` run on Linux
- **THEN** both complete deterministically as standalone CLI invocations
