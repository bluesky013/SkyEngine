## 1. Implementation ownership

- [x] 1.1 Move backend-neutral contracts and engine/bus/registry logic to Audio core with Core-only dependencies.
- [x] 1.2 Separate clip schema, codecs, import classification and persisted component data into Audio.Assets.Static.
- [x] 1.3 Move World systems, runtime components and asset-to-playback conversion into Audio.World.Static while preserving public include and asset identities.

## 2. Metadata and service boundaries

- [x] 2.1 Establish Audio.Metadata as the sole persistent reflection and asset-handler owner, independent of backend startup.
- [x] 2.2 Establish Audio.World runtime reflection and World registration with symmetric teardown and safe retained-object behavior.
- [x] 2.3 Restrict AudioModule to backend/device lifecycle and retain explicit silent behavior on unavailable devices.
- [x] 2.4 Make SkyAudio.Builder depend explicitly on active metadata and use decoder-only implementation without World/backend linkage.

## 3. Build and host integration

- [x] 3.1 Update CMake production ownership, test linkage, backend/develop gating and static module registration.
- [x] 3.2 Update game, editor, AssetTool and template manifests for explicit metadata/World/device dependencies, keeping fallback host selection unchanged.
- [x] 3.3 Document target ownership and migration requirements without modifying unrelated changes or archived specifications.

## 4. Concentrated validation

- [x] 4.1 Cover core/assets behavior, metadata ownership, World/device shutdown and backend-disabled operation with focused native tests.
- [x] 4.2 Cook and reload a WAV product using metadata/builder modules only; cover invalid input and publication failure without device creation.
- [x] 4.3 Validate backend OFF/ON, develop/shipping and static packaging target boundaries plus CMake source ownership.
- [x] 4.4 Build affected real libraries/modules/hosts and run the consolidated Windows regression, recording exact results and untested platforms.
- [x] 4.5 Validate this OpenSpec change and review the final diff; leave changes uncommitted and unarchived.
