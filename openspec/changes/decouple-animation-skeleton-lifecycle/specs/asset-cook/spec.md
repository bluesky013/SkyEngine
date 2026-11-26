## MODIFIED Requirements

### Requirement: Skeleton builder（.skeleton）

The standalone Skeleton AssetBuilder SHALL belong to Animation.Builder and declare the .skeleton extension. QueryType SHALL continue to return AssetTraits<Skeleton>::ASSET_TYPE, AuroraSkeleton. Request SHALL parse the existing versioned JSON bones with name, parent, translation, scale and xyzw rotation and produce each bone's hierarchy and reference pose. Before publication it SHALL validate counts, unique identities, parent bounds, cycles and finite usable transforms; errors SHALL return diagnostics without relying on assertions during runtime construction. Products SHALL preserve layout signatures. Standalone cooking SHALL depend on Animation assets and Framework cook APIs, not Animation.World, Aurora.Render or a GPU device, and SHALL remain available under supported development configuration when World integration is disabled.

#### Scenario: .skeleton 产出骨架
- **WHEN** a valid multilevel .skeleton source is cooked
- **THEN** boneData names/parents and refPos SHALL match the source and retain a reproducible layout signature

#### Scenario: 无效骨架
- **WHEN** bones contain cycles, duplicate identities, invalid parents, missing reference poses or nonfinite data
- **THEN** cooking SHALL fail with specific diagnostics and SHALL NOT publish a new successful product

#### Scenario: Metadata-only offline cook
- **WHEN** an offline host loads Animation.GraphAssets and Animation.Builder without World or renderer modules
- **THEN** it SHALL cook valid Graph, Clip and standalone Skeleton products with the registered handlers

### Requirement: Mesh builder 产出 skeleton

AuroraMeshBuilder SHALL produce distinct Mesh, AuroraSkin and AuroraSkeleton products for a source with skinning enabled. Mesh SHALL store JOINTS/WEIGHTS, input slot contracts and mesh-space slot bounds, not inverse bind matrices or Skin/Skeleton UUIDs; import metadata SHALL describe default mesh/skin/skeleton combinations. Skin SHALL store slots, inverse binds and bone identities without fixing a Skeleton UUID. Skeleton SHALL preserve ancestor closure/helpers, and rig indices SHALL remain independent of skin slots. Each original binding SHALL be transformed to the agreed model space and validated without globally discarding later offset matrices by bone name. A source without skinning SHALL produce no Skin/Skeleton combination. Aurora cook SHALL retain coordination of the combined candidate while consuming Animation's Skeleton persistent representation; the existing atomic candidate validation/publication contract, generated identities and default associations SHALL remain unchanged, without linking Animation.World or publishing a partial successful combination.

#### Scenario: 蒙皮网格引用 skeleton
- **WHEN** a valid skinned source is cooked
- **THEN** distinct Mesh/Skin/Skeleton products and stable default combinations SHALL be produced, allowing components to persist three explicit UUIDs

#### Scenario: 非蒙皮网格无 skeleton
- **WHEN** a source without skinning is cooked
- **THEN** Mesh SHALL contain no skin bulk or Skeleton reference and import metadata SHALL contain no skinned combination

#### Scenario: Helper 节点和节点空间
- **WHEN** nonidentity mesh/joint transforms or nondeforming helper ancestors are present
- **THEN** output SHALL preserve correct hierarchy and space, and reference-pose skinning SHALL reproduce the cooked vertices

#### Scenario: Multiple bindings preserve shared geometry
- **WHEN** bindings use identical geometry, weights, input slots and model space with different rigs or inverse binds
- **THEN** cook SHALL preserve separate Skin/Skeleton combinations and may share identical Mesh data; unrecoverable associations SHALL fail explicitly

#### Scenario: Invalid Skeleton prevents partial combined success
- **WHEN** Skeleton validation fails while building a combined Mesh/Skin/Skeleton candidate
- **THEN** the existing publication path SHALL reject the candidate as a whole without reporting a partial successful combination
