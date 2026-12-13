## ADDED Requirements

### Requirement: Export preset schema carries the asset packaging mode

The export preset manifest, the C++ reflected `ExportPreset` field set, and the packaging CLI SHALL all include `assetPackaging` (`loose`/`pkg`), `assetPackagingVolumeBytes` (0=single volume, positive=per-volume byte limit), and `shaderCachePackaging` (`embedded`/`separate`), with legacy presets omitting them behaving as `loose`/`0`/`embedded` while all pre-existing field formats stay unchanged.

#### Scenario: Manifest and reflection agree
- **WHEN** the C++ export preset conformance test compares reflected members to the manifest
- **THEN** `assetPackaging` SHALL be present in both and the key sets SHALL still match

#### Scenario: CLI key is validated
- **WHEN** the packaging CLI conformance test checks preset key accesses
- **THEN** `assetPackaging` SHALL exist in the manifest and an unknown value SHALL be rejected

#### Scenario: Legacy preset defaults to loose
- **WHEN** a preset without `assetPackaging` is loaded by the editor and consumed by the CLI
- **THEN** it SHALL behave as `loose` and SHALL round-trip without dropping existing fields

#### Scenario: Volume size is editable and validated
- **WHEN** the user edits `assetPackagingVolumeBytes` in the reflected form and packaging consumes the preset
- **THEN** the value SHALL persist as an integer and SHALL drive the volume limit (0 = single volume)
