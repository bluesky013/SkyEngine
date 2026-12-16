## MODIFIED Requirements

### Requirement: Editor cook requests are deferred and deduplicated

`AssetCookService::RequestCook` SHALL offload source snapshot preparation and build submission onto `AssetExecutor::PushCookTask(...)` off the UI thread, support direct tracking of generated child assets, allow cooking scene sources (including native layered `.world` scenes) whenever a registered `AssetBuilder` handles their extension, and serve `AssetMutationService::Import(..., cook=true)`.

#### Scenario: Import with cook=true routes through AssetCookService off the UI thread
- **WHEN** a user imports an asset with `cook=true` or requests a cook on a generated child or layered `.world` scene
- **THEN** the request is deduplicated and prepared/executed on `cookPool` without blocking the UI thread
