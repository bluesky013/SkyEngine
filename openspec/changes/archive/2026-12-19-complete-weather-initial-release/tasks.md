The first 24 checked tasks below record delivered initial-release iterations. They do not close all visual,
production-lighting or GPU-performance acceptance gaps. Prioritized follow-ups and their completion
criteria are tracked in the [current Weather backlog](../../../docs/features/weather-system-design.md#current-follow-up-backlog).
The user authorized P0/P1 follow-ups on 2026-11-13; section 9 tracks their implementation.
The earlier lighting-reference iteration did not change production defaults. P2 remains unscheduled.

## 1. Camera-relative precipitation
- [x] 1.1 Add opaque view lists, bounded spawn regions and per-view Particle instances.
- [x] 1.2 Filter per-view payloads and test movement, pruning, restart and budgets.

## 2. Celestial ownership
- [x] 2.1 Implement pure day-cycle evaluation and reflected authoring.
- [x] 2.2 Connect explicit directional-light inputs without authored mutations and verify ownership/lifecycle.

## 3. Physical environment
- [x] 3.1 Add validated physical medium data and shared bounded transport.
- [x] 3.2 Render atmosphere, volumetric fog/clouds with finite-depth and transparent composition.
- [x] 3.3 Export/check shader declarations and add numerical/native coverage.

## 4. Release validation
- [x] 4.1 Build actual modules/editor and run affected CPU/World/render/native regression suites.
- [x] 4.2 Verify source ownership, OpenSpec and authoring/resource deployment.
- [x] 4.3 Document supported initial modes, evidence and explicitly excluded optimization/platform tiers.

Dependency preflight limitations and unaccepted optimization/platform tiers are recorded in verification.md.
## 5. Full-resolution acceptance and transport cost
- [x] 5.1 Add opt-in 1080p landscape captures and warmed submission-to-completion measurements on the three Windows paths.
- [x] 5.2 Avoid unused scattering work in the transmittance draw while preserving shared medium coefficients and output.
- [x] 5.3 Compare before/after captures, run native regressions, and record timings with their limitations.
- [x] 5.4 Remove sample-count discontinuities observed in full-resolution clouds and add native boundary coverage.

## 6. Infinite-ground reference scene
- [x] 6.1 Add a test-only analytic ground intersection through the normal opaque color/depth path and verify finite-distance fog/cloud occlusion.
- [x] 6.2 Capture 1080p ground scenes on Windows backends, including low/high sample budgets and an actual evening sun.
- [x] 6.3 Inspect captures, record remaining artifacts and regression evidence without changing core/render boundaries.
- [x] 6.4 Allocate the bounded ray budget by cloud optical importance so long empty intervals do not pin cloud integration to its minimum quality.

## 7. Cloud and horizon quality
- [x] 7.1 Isolate cloud density, light integration and distance clipping with reproducible native diagnostic captures.
- [x] 7.2 Correct the confirmed rendering defects with bounded work and shared opaque/Particle transport.
- [x] 7.3 Add focused regressions, compare reference captures and run the affected native matrix; record remaining limits.

## 8. Lighting and exposure reference
- [x] 8.1 Verify neutral gray exposure response and add a lit infinite-ground fixture using existing scene-light inputs.
- [x] 8.2 Capture separated exposure/fill comparisons and a declared day/night reference profile without changing global defaults.
- [x] 8.3 Verify Windows native paths and document reference lighting assumptions and remaining physical-lighting limits.

## 9. Authorized P0/P1 completion
- [x] 9.1 WQ-01: Unify celestial/production diffuse-light conventions and verify production gray/exposure references.
- [x] 9.2 WQ-02: Supply renderer-derived sky diffuse light and atmospheric incident transmission; implement and bound the selected cloud scattering approximation.
- [x] 9.3 WQ-03: Remove hard cloud-distance cutoff with consistent opaque/Particle transport and horizon regressions.
- [x] 9.4 WQ-04: Improve low-budget/cloud shape quality with controlled reference captures and bounded work.
- [x] 9.5 WQ-05: Verify reproducible camera motion, cloud crossings, cuts/resize, multiple views and pause/seek.
- [x] 9.6 WQ-06: Add opt-in native GPU timestamps and report sustained Windows quality/cost/memory measurements; select supported tiers from evidence.
- [x] 9.7 WQ-07: Complete reflected editor authoring/undo/save/reload/restart acceptance and a reproducible sample.
- [x] 9.8 WQ-08: Disposition dependency metadata mismatches and run final real-module/CPU/native/shader/ownership/editor verification.

9.7 completion: actual desktop cloud edits, undo/redo, explicit save, close/reopen and two Play/Stop
cycles pass. The final Release editor also accepts precise double input and retains timeScale=2 after
a full process restart. Rain/snow sprites run in the real editor. Generic controls now preserve
double/uint32 types and small-value precision; explicit defaults make unchanged older fog sources
cookable. The focused final regression passes 62 tests, and a fresh copy of all original sample sources
cooks 10 products with zero failures. Earlier disk-only reload, product-dependency audit and Vulkan/DX12
viewport captures retain their recorded scope. See verification.md for the desktop sequence and
known rendering limits; this acceptance does not certify UE visual parity.

## 10. Physical-lighting review and completion (2026-11-14)

The user explicitly requested physical lighting and then review plus gap completion. This extends the
earlier relative-lighting acceptance; section 9 completion does not certify physical calibration.

- [x] 10.1 Review unit, exposure, BRDF and sky coupling contracts; document findings and migration boundaries.
- [x] 10.2 Add explicit photometric celestial/light units and EV100 exposure with validated reflected persistence and legacy modes.
- [x] 10.3 Use energy-conserving dielectric/metallic GGX surface lighting and physical punctual falloff in the production shader.
- [x] 10.4 Derive bounded dynamic diffuse/specular sky lighting and surface cloud transmission through existing renderer ownership.
- [x] 10.5 Verify physical gray/exposure references, material spheres, cloud shadowing and per-view behavior on the Windows native matrix.
- [x] 10.6 Build affected real modules, run regression/export/ownership/spec checks and record actual screenshots, cost and remaining limitations.

## 11. Runtime budget reassessment and cleanup (2026-11-14)

The original request used a 2-3 ms target and required assessment against mature engines and code
cleanup before optimization. The user subsequently replaced that hard target with the UE comparison
in 12.6. Retain the original proposal/evidence, but evaluate current acceptance using that newer scope.

- [x] 11.1 Identify measured pass costs, compare primary UE/other-engine references and document a bounded 2-3 ms proposal and acceptance method.
- [x] 11.2 Separate private environment rendering resources from scene orchestration, format the medium shaders without changing their tokens, and validate affected builds/tests.
- [x] 11.3 Fix the review findings: missing legacy Particle source defaults, physical-medium FP16 overflow under relative exposure, and FP32 filtering/blending capability checks.
- [x] 11.4 Implement and compare cached lighting and reduced-resolution integration; add temporal history only with explicit renderer resource/view lifecycle contracts.
- [x] 11.5 Verify paired weather-on/off GPU cost and image/motion quality on the Windows native matrix, including precipitation and cache-update frames.

11.4 progress: renderer-owned atmosphere/cloud optical-depth images, quarter-linear-resolution S/T
integration, depth-aware reconstruction and analytic noiseless fog lighting are implemented. Physical
units and Weather core dependencies remain unchanged; there is no temporal history. The complete
136-case native suite, expanded realtime Particle cases, renderer integration cases and 18 reference/
realtime captures pass. The post-cache steady/update/motion matrix and UE comparison are recorded
separately in verification.md; the earlier measurements do not establish a universal runtime budget.
11.5 closes with the unchanged-image cache regressions and the 60-combination Release paired matrix.
Its clock/presentation differences and expensive cloud crossings remain explicit measured limits,
not a claim of sustained UE-equivalent cost or a production precipitation-art quality tier.

## 12. Calibration and UE alignment (2026-11-14)

- [x] 12.1 Establish fixed-lux/fixed-EV white-cloud material and 2%/18%/90% card captures; verify photometric exposure and reciprocity on Windows backends.
- [x] 12.2 Compare the documented UE exposure, display, atmosphere and cloud contracts and record a renderer-decoupled alignment plan.
- [x] 12.3 Add explicit compatible lens-transmittance and validated Filmic output settings; compare linear HDR separately from displayed pixels.
- [x] 12.4 Add atmospheric multiple-scattering LUTs and shared sky/medium incident lighting.
- [x] 12.5 Replace the extra cloud octave with a renderer-owned residual-energy hemisphere closure and shadowed mean-ground contribution; validate native zero/thin/light-swap cases, quantify independent slab R/T error, and retain explicit accuracy limits.
- [x] 12.6 Compare weather cost and quality against UE under documented matched conditions; verify the delivered lighting/reconstruction/cache work and select further optimization priorities from measured results. The user superseded the earlier 2-3 ms hard gate with this comparison, and most recently requested measurement before deciding the next optimizations.
- [x] 12.7 Consolidate lighting-resource construction and World snapshot acquisition, remove obsolete primary-design proposals, and verify unchanged cleanup captures and the full Windows regression.
- [x] 12.8 Trial an opt-in middle-gray calibrated display curve using the actual RDC brightness findings; verify native gray anchors, encoding/persistence and unchanged physical HDR with before/after captures. Direct transport, cloud energy and geometry GI remain separate follow-ups.
- [x] 12.9 Replace the rejected pale-orange display experiment with the fixed AP1 film colour chain verified against actual UE LUT anchors; add energy-normalized cloud azimuth response, inspect the same scene and run affected native/shader checks after debugging. Cloud transport error, scene GI and unverified performance parity remain explicit limits in the maintained Aurora design; 12.6 records the completed comparison and next optimization priorities.
- [x] 12.10 Align RefProj fog inputs and atmosphere-driven fog lighting/compositing with UE after the confirmed fog-on/off background diagnosis; keep visible sky, scene height fog and SkyLight lower-hemisphere override distinct. Do not add the rejected speculative ground-reflection model.

- [x] 12.11 Strict cleanup review: remove stale fog/cache assumptions and no-op wrappers, centralize value validation and program selection, reduce header dependencies, update current design contracts, and verify targeted regressions plus the unchanged reference scene.
- [x] 12.12 Cache invariant atmosphere/cloud LUTs and DFG with accepted-submission lifetime tracking; share same-World evaluation within packet extraction; centralize shader parameter decoding without changing the physical model, then validate the combined change.

12.6 closes the comparison and decision, not visual/performance parity: Release editor pass profiles,
the native motion/update pairs, original UE baseline, physical-input-calibrated UE captures and a
fixed-exposure same-session media-on/off run are recorded. Cloud crossings remain expensive;
reconstruction/fallback diagnosis precedes probe reuse and shared integration in the maintained
Aurora design. No further reconstruction optimization or geometry GI is claimed as implemented.

## 13. Post-rebase review follow-ups (2026-11-15)

The origin rebase and focused integration regression pass; the subsequent static review found
four uncovered authoring/rendering boundaries. All four are fixed and covered by the concentrated
regression below; commit and archive remain explicitly deferred by the user.

- [x] 13.1 Reject invalid physical sample budgets during authoring without stopping the editor; cover inputs 1-7, unchanged valid state and undo/redo.
- [x] 13.2 Preserve small Vector3 coefficients when opening and confirming a numeric field; cover Rayleigh channels, unchanged Enter and undo/redo.
- [x] 13.3 Reject arrays supplied for named scalar/enum fields in the new JSON readers, while retaining legitimate array-element decoding; align direct World load with strict cook.
- [x] 13.4 Respect the environment-lighting enabled state when generated sky IBL is selected; retain physical units and verify authored-to-dynamic resource transitions.

## 14. Project delivery and atomic authoring review (2026-11-16)

The subsequent review found a separate project shader inventory omission and two component
mutation gaps. Earlier native/editor acceptance does not cover the project delivery chain.

- [x] 14.1 Include Weather in project shader discovery; verify all four entries, real product-only resolution and development/shipping resource staging, including the sample's asset-relative default World.
- [x] 14.2 Reject invalid precipitation edits and atomically load Weather component JSON; validate Environment/Precipitation persistence during cook and binary validation without constructing runtime components.
- [x] 14.3 Reject attached celestial role conflicts without changing prior values, bindings or editor history; cover JSON loading and legal undo/redo.
- [x] 14.4 Build affected real modules and tools, run concentrated Python/Framework/Weather/editor regressions, and record evidence without committing or archiving.

## 15. Optional numeric bounds review (2026-11-16)

- [x] 15.1 Preserve independent minimum, maximum and step constraints in shared editor controls and preferences persistence; reserve sliders for valid finite two-sided intervals.
- [x] 15.2 Cover unchanged scalar confirmation, invalid numeric input and actual Particle rateScale authoring with undo/redo and dirty-state regressions.
- [x] 15.3 Build affected editor modules and run concentrated core/widget/shell validation; record results without committing or archiving.

## 16. Shared contract consolidation (2026-11-17)

- [x] 16.1 Name domain and consumer capability limits without changing physical values; reject unsupported precipitation batches atomically and preserve published frames.
- [x] 16.2 Share the medium layout with exported shader declarations, assert compatible motion periods at the adaptor boundary, and name fixed numerical policies without changing their values.
- [x] 16.3 Discover engine resource inventories from one declaration convention, centralize reserved host feature IDs, and inject host-owned shader resources into render extensions.
- [x] 16.4 Verify domain boundaries, resource ownership, project staging, shader export dependency closure and real module builds together.

## 17. Renderer quality configuration (2026-11-17)

- [x] 17.1 Introduce validated renderer-owned image sizes, integration samples, cache capacities and medium reconstruction settings with unchanged defaults.
- [x] 17.2 Separate lookup use from transport resolution, preserve the full-resolution reference override, and include storage descriptors and producer sample settings in cache matching.
- [x] 17.3 Verify custom quality, cache reuse/eviction, shared shader ABI and default physical lighting on the Windows native matrix; record the concentrated results without committing or archiving.

## 18. Independent review corrections (2026-11-25)

- [x] 18.1 Include Weather startup modules in created projects and verify development/shipping staging through the real template.
- [x] 18.2 Stage assets.db candidates and read authoritative manifests under planning locks before catalog publication; preserve legacy cache metadata and directory recovery.
- [x] 18.3 Reject individual component removal that breaks a celestial binding; propagate rejection through editor and replication callers and preserve full actor teardown.
- [x] 18.4 Track accepted/completed image content ranges across graphs, including discard, partial updates and failed submissions.
- [x] 18.5 Retain physical sky boundary conditions at zero density; verify vacuum sky/IBL, legacy mode, celestial disks and cloud transport.
- [x] 18.6 Complete valid controls independently of a rejected time increment, with bounded command recovery and one snapshot publication.
- [x] 18.7 Build affected real modules and run concentrated CPU, packaging, editor and Windows native regressions; verify Sample and automatic-exposure exclusions.
