## 1. Shared authoring and evaluation
- [x] 1.1 Add default-off reflected channel/clock bindings and renderer-neutral presentation values.
- [x] 1.2 Implement pure validated mapping and bounded cloud motion helpers without integration dependencies.

## 2. Integration
- [x] 2.1 Freeze values and source stamps in validated render payloads; retain static encoding compatibility.
- [x] 2.2 Resolve once per World, enforce source identity/readiness and append transactionally with diagnostics.
- [x] 2.3 Preserve continuous cloud motion and explicit pause/seek/rebind/reset behavior.

## 3. Verification and delivery
- [x] 3.1 Test pure mapping, payload validity, reflected persistence, fake-provider coherence and real World lifecycle.
- [x] 3.2 Verify frozen driven values with native Vulkan/DX12 readbacks and build actual modules/editor.
- [x] 3.3 Run affected regressions/source ownership, validate OpenSpec and document W2a versus remaining W2/E2.
