## MODIFIED Requirements

### Requirement: LodGroup 资产数据与版本
`LodGroupAssetData::Load` SHALL decode into a local candidate, validate `version == CURRENT_VERSION`, bounded level count (`<= 64`), remaining stream bytes, and finite `screenSize`, and SHALL invalidate the archive without clobbering pre-existing valid output on failure.

#### Scenario: Malformed or mismatched LodGroup version leaves prior valid data intact
- **WHEN** `LodGroupAssetData::Load` reads an unsupported version, oversized level count, or NaN `screenSize`
- **THEN** the archive is marked invalid and any pre-existing `LodGroupAssetData` levels remain unmodified

## ADDED Requirements

### Requirement: Targeted scene asset cache invalidation
`SceneAssetSource::Refresh` SHALL consume `AssetManager::ConsumeProductChanges(lastProductSerial, changed)` and incrementally evict only affected image, material, skeletal-tuple (`meshId`/`skinId`/`rigId`/`matId`), and mesh payload caches while advancing `loadedRevision = manual + lastProductSerial`, falling back to full cache clear only when the change feed overflows or manual revision advances.

#### Scenario: Single product hot-reload evicts only affected scene caches
- **WHEN** one asset product is republished while unrelated meshes/textures remain cached in `SceneAssetSource`
- **THEN** `Refresh()` evicts only the changed asset and dependent skeletal/material tuples without missing concurrent changes or wiping unrelated caches
