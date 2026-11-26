## MODIFIED Requirements

### Requirement: Skeleton 资产桥接

`engine/animation/assets` SHALL provide `SkeletonAssetData` with the existing version and `sky::SkeletonData` fields `boneData` (`Name` and `parentIndex`) and `refPos` (`Transform`), serialized field by field, and `AssetTraits<sky::Skeleton>` with `DataType = SkeletonAssetData`, `ASSET_TYPE = "AuroraSkeleton"` and binary serialization. It SHALL provide `FetchOrCreateSkeletonByAsset` through validated Skeleton construction. The public `aurora/adaptor/assets/SkeletonAsset.h` include SHALL remain compatible by forwarding to Animation declarations. `Animation.GraphAssets` SHALL uniquely register SkeletonAssetData and the Skeleton asset handler; Aurora metadata SHALL NOT duplicate that registration. Aurora consumers SHALL use the Animation asset contract, while aurora/core SHALL NOT define Skeleton/Bone or depend on Animation.

#### Scenario: 注册骨架资产
- **WHEN** Animation.GraphAssets metadata registration completes
- **THEN** AssetManager SHALL have one Skeleton handler and AssetTraits<Skeleton>::ASSET_TYPE SHALL remain AuroraSkeleton

#### Scenario: 骨架数据往返
- **WHEN** SkeletonAssetData is serialized and deserialized
- **THEN** version, boneData names/parents, refPos and layout identity SHALL remain unchanged

#### Scenario: 构建运行时骨架
- **WHEN** FetchOrCreateSkeletonByAsset receives a valid nonempty Skeleton asset
- **THEN** it SHALL return a valid SkeletonPtr with one runtime bone per stored bone without requiring a renderer

### Requirement: Renderer adapter is independent of Skeleton service publication

Both AuroraModule and the Aurora.Render runtime entry SHALL manage renderer provider, host and launcher lifecycle without creating, registering, inspecting or withdrawing IAnimationSkeletonSource. Skeleton source availability SHALL belong to the Animation.World session.

#### Scenario: Direct renderer adapter without animation services
- **WHEN** a caller initializes the renderer adapter with no Skeleton source or module manager
- **THEN** Skeleton source availability SHALL NOT affect provider-only or host initialization

#### Scenario: External Skeleton owner
- **WHEN** an external Skeleton service exists during direct adapter or Aurora.Render initialization, host failure or shutdown
- **THEN** the renderer owner SHALL preserve that service

### Requirement: Runtime assembly owns the Skeleton service session

The Animation.World runtime entry SHALL compose the Skeleton and Clip asset sources and animation host with explicit registration ownership and actual source/request/result ownership. Defining DLL code SHALL remain process resident without per-object code tokens. Aurora.Render provider-only startup SHALL publish only its renderer services and SHALL NOT be required for animation asset service publication.

#### Scenario: Provider-only module session
- **WHEN** Aurora.Render loads in provider-only mode independently of Animation.World
- **THEN** its renderer provider SHALL be available and it SHALL neither publish nor withdraw Skeleton or Clip providers

#### Scenario: Renderer initialization fails after source publication
- **WHEN** Animation.World has published its Skeleton source and an independent renderer initialization fails
- **THEN** the Animation-owned source SHALL remain available
- **AND** renderer rollback SHALL leave services owned by others unchanged

#### Scenario: Duplicate runtime owner
- **WHEN** another Animation.World session attempts to publish a Skeleton source over an active owner
- **THEN** initialization SHALL fail explicitly
- **AND** cleanup SHALL NOT withdraw the active owner's services

#### Scenario: Animation initialization fails after source publication
- **WHEN** Animation host setup fails after this session has registered asset sources
- **THEN** the session SHALL withdraw only its own publications, drain accepted work and release partial state so initialization can be retried

### Requirement: Service withdrawal and code lifetime are distinct

Animation.World shutdown SHALL withdraw its owned animation interfaces and prevent new work before draining its host and accepted requests, then release its session-owned sources. Renderer shutdown SHALL NOT control the lifetime of Skeleton services. Outstanding requests/results SHALL retain the actual operation, asset and resource owners required after service withdrawal or module manager destruction. The loader SHALL keep defining code process resident without per-object code tokens.

#### Scenario: Request outlives its module session
- **WHEN** a caller retains a Skeleton request or result across Animation.World shutdown and module manager destruction
- **THEN** the global source interface SHALL be withdrawn
- **AND** the retained object's required data SHALL remain owned until its last use, while defining code stays resident even after the object is released

#### Scenario: Repeated module session
- **WHEN** initialization/shutdown is repeated or cleanup follows partial failure
- **THEN** the session SHALL neither duplicate registration nor unregister another owner
