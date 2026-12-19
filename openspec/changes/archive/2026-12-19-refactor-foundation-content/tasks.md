## 1. Ownership and implementation

- [x] 1.1 Merge Curve data/evaluation into Core and consolidate Curve assets/builders in Content.
- [x] 1.2 Move World asset/source implementations and registration to Content; retain safe generic World assembly in Framework.
- [x] 1.3 Introduce the Framework World loader interface and Content session implementation with explicit failure and ownership handling.
- [x] 1.4 Move World/Curve editor implementations to Content and decouple editor infrastructure with consumer-owned interfaces.
- [x] 1.5 Migrate manifests, templates, consumers, source owners and tests; reconcile active ownership documentation.

## 2. Verification

- [x] 2.1 Validate OpenSpec, source ownership and module configuration.
- [x] 2.2 Build affected real libraries, modules, tools and test executables in the existing Windows cache.
- [x] 2.3 Run focused Core/Content/Framework/editor and affected consumer regressions; review dependency and metadata boundaries.
- [x] 2.4 Record results and remaining platform limitations; leave commit/archive for explicit user approval.
- [x] 2.5 Fix the missing-manifest editor fallback and verify New World and World Config through the real editor UI.
- [x] 2.6 Export and review the engine/plugin dependency PNG with distinct compile/load arrows; prepare the combined commit and verify the origin base.
