# ui Specification

## Purpose

Define SkyEngine's render-agnostic retained UI foundation (`UI.Interface`, `UI` core, optional `UI.FreeType`, headless `UI.Editor`, and Aurora adaptor `UIRender`): retained `UIElement`/`UIContext` tree with 2D transforms and clipping, normalized constraint measurement and incremental layout containers, multi-pointer input routing and deferred tooltip discovery (`UITooltipTarget` / host-owned `TooltipHost`), declarative `UIDocument` and reactive data binding, bitmap glyph atlas text layout, CPU-owned `UISharedTextureRegistry`, and Aurora `UIRenderer` with layout-space SDF rounded shapes.

## Requirements

### Requirement: Render-Agnostic UI Foundation, Retained Tree & Transform/Clip Geometry

`UI.Interface` (`engine/ui`) SHALL expose pure geometry/constraint/draw/provider contracts (`UIRect`, `UIGeometry` affine inversion and corner-mapped `TransformRect`, `UISize`/`UIConstraints`, `UIDrawData`, `IUIFontProvider`, `IUITextureRegistry`, `IUIAssetResolver`, `IUIDataProvider`) with zero widget, renderer, or plugin dependencies; `UI` (`engine/ui/core`) SHALL link only `UI.Interface`, `Core`, and the document parser (zero `aurora/*`, `render/*`, FreeType, `Framework`, or editor dependencies); optional `UI.FreeType` (`SKY_BUILD_FREETYPE`), headless `UI.Editor` (`UIDocumentEditor` with serialization round-trip and undo/redo), and `UIRender` (`engine/ui/render`, linking `UI.Interface`, `Aurora.RHI.Static`, and `Aurora.ShaderCompiler.Static` without `UI`) SHALL remain separate targets. `UIContext` SHALL own a single root `UIElement` supporting hierarchical visibility, cascading `0..1` opacity, `z`-ordered stable painting, persistent `SetSurfaceTransform`/`GetSurfaceTransform` base, on-demand accumulated `UIElement::GetGeometry(extraTransform)` (`surfaceBase * root * ... * element` preserving absolute layout origin), per-field `UIStyle`/`UITheme` class cascade, `UIAnimation` easing/keyframe tweens ticked via `Tick(delta)`, and per-locale string tables. `PushClip` SHALL intersect conservative transformed surface AABBs, and `Paint` SHALL always emit complete render-agnostic `UIDrawData` in surface coordinates even when dirty flags are clean.

#### Scenario: Nested transformed element shares coherent paint, clip, and geometry queries

- **WHEN** an element with a 2D render transform sits inside a transformed clipping container under a non-identity `UIContext` surface transform and DPI scale
- **THEN** `GetGeometry()` before paint, `PushClip` surface-AABB intersection, and emitted `UIDrawData` vertices/clip rects use the identical accumulated affine transform without requiring `UIRender` or leaking GPU types

#### Scenario: Runtime UI builds cleanly without UI.Editor, UI.FreeType, or Aurora

- **WHEN** a runtime consumer links only `UI` with `SKY_BUILD_FREETYPE=OFF` and Aurora include paths absent
- **THEN** compilation succeeds using the built-in fallback font provider and neither `UI.Editor` nor `UIRender` enters the dependency graph

### Requirement: Normalized Constraint Measurement, Containers, Scrolling & Incremental Layout

`UIConstraints` SHALL normalize negative/NaN/infinite bounds (clamping `min <= max` without raising hard maxima) and sanitize padding so `MeasureDesired` (non-virtual wrapper around `OnMeasure`, with final legacy `Measure` bridge on migrated native widgets) always returns finite, clamped outer desired sizes without mutating bounds, scroll state, child lists, or dirty flags. Rule-aware `MeasureForLayout`/`Layout` SHALL resolve Fixed, Auto, Percent, Fill, and anchor rules once while parent-owned final slots call `Arrange` directly, preserving explicit finite logical allocation sizes independent of float edge subtraction. Core widgets (`Panel`, `Button`, `Image` with optional nine-slice, `EditBox`, `Text`, linear `HBox`/`VBox` reserving Fixed/Auto/spacing before allocating nonnegative Fill remainder, slot containers `StackPanel`/`DockPanel`/`GridPanel`/`Overlay` arranging outside `Paint`, clipping `ScrollView` with `ScrollAxes` `Both`/`Horizontal`/`Vertical`/`None` and single-pass AUTO viewport freezing, and virtualized `ListView` materializing only visible fixed-height rows) SHALL propagate `MarkLayoutDirty`/`MarkArrangeDirty` strictly upward (never recursively dirtying descendants). Elements SHALL default to layout-volatile (`SetLayoutVolatile(true)`); controlled widgets opting into `SetLayoutVolatile(false)` (excluding localized `Text`) SHALL support bounded 4-entry normalized measurement caching and `LayoutIfNeeded`/`ArrangeIfNeeded` branch skipping when allocation inputs and volatile descendant counts are unchanged.

#### Scenario: Linear Fill, ScrollView clamping, and ListView virtualization obey budgets without layout in Paint

- **WHEN** an `HBox` combines Fixed and Fill children, a `Vertical` `ScrollView` wraps width-dependent content, and a `ListView` with 1,000 items arranges a 5-row viewport
- **THEN** `HBox` allocates only remaining width to Fill without overlap, `ScrollView` bounds width to the viewport while allowing unbounded vertical scroll extent clamped to `max(0, content - viewport)`, `ListView` measures full height without invoking its factory and materializes only visible rows during `Arrange`, and subsequent `Paint` performs zero layout

#### Scenario: Upward invalidation and incremental skip preserve untouched siblings

- **WHEN** a controlled leaf mutates its desired size inside an arranged tree while an unrelated controlled sibling branch is unchanged and no volatile descendants exist
- **THEN** `MarkLayoutDirty` invalidates only the leaf and its ancestor chain, `LayoutIfNeeded` skips the clean sibling branch, and scrolling via `MarkArrangeDirty` preserves valid desired-size cache entries

### Requirement: Input Routing, Multi-Pointer Capture, Attachment Lifetime & Deferred Tooltip Protocol

`UIEventRouter` SHALL hit-test rendered-surface pointer events in reverse stable paint/`z` order against transformed surface clip AABBs and inverse accumulated geometry (excluding singular/non-invertible subtrees), remap coordinates individually per target, bubbling ancestor, and hover enter/leave receiver into absolute layout coordinates, track focus-on-press, keyboard/IME text routing, wrap-around focus traversal, `UIContext::WantsInput()` gating, and independent per-pointer capture. All router input state SHALL belong strictly to live context attachments: detaching or clearing a subtree (or encountering a singular captured transform) SHALL clear references before invoking deduplicated coordinate-free `OnPointerCancel(pointerId)` without fabricating leave coordinates or accessing destroyed routers/contexts/ancestors across reentrant callbacks. `UIElement` SHALL provide an optional editor-free deferred tooltip protocol (`QueryTooltip` in layout coordinates returning `UITooltipTarget{id, anchor, lifetime}` and `BuildTooltip` constructing owned display content only while the weak binding token and tree attachment remain valid) respecting visibility, clipping, transforms, and occlusion so surfaces such as editor `TooltipHost` can host delayed non-interactive tooltips safely.

#### Scenario: Detach or singular transform cancels captured pointer safely across reentrant callbacks

- **WHEN** a captured `Button` or direct-routed child is detached from its `UIContext` or its accumulated transform becomes singular while a second pointer captures an unrelated branch
- **THEN** the router clears only the affected pointer's state before sending coordinate-free `OnPointerCancel`, leaves the second pointer's capture intact, stops bubbling safely if a handler mutates or destroys ancestors, and never emits a spurious click upon reattachment

#### Scenario: Clipped or rebound tooltip target expires before TooltipHost builds content

- **WHEN** a tooltip-bearing row scrolls outside its parent's clip rect, is detached, or is rebound to another item during a hover delay
- **THEN** its `UITooltipTarget` clip/attachment/weak `lifetime` validation fails and `TooltipHost` discards the candidate without invoking `BuildTooltip` on stale data

### Requirement: Declarative UIDocument, Data Binding, Text Layout & Glyph Atlases

`UIDocument` SHALL load declarative JSON element trees (`type`, optional `name`, `props` supporting specialized `layout`/`visual`/`button` groups plus generic flattened dotted scalar properties such as `text.wrap`, `bindings`, and `children`) through extensible `UIElementRegistry` and `IUIAssetResolver`, reporting structured non-throwing diagnostics for unknown types, duplicate names, or missing assets while maintaining functional parity with the C++ `UIBuilder`. `UIDataContext` and `IUIDataProvider` SHALL drive reactive property bindings with built-in `remap`, `format`, and `boolToVisible` converters that re-evaluate only on context changes. `UITextSystem` SHALL resolve fonts through `IUIFontProvider` (built-in deterministic fallback or optional `UI.FreeType`), pack bitmap glyphs into `UIFontAtlas` pages (`0x40000000+` IDs with paired `AddRegistry`/`RemoveRegistry` replay and zero calls to detached backends), resolve `Text` localization keys dynamically, and share one exact line-layout algorithm across measurement and emission (handling explicit newlines, per-line alignment, and finite-width soft wrapping using explicit logical deflated content width so fractional placement origins never cause measure/paint line-break drift).

#### Scenario: Declarative document with bindings and wrapped text matches C++ builder at fractional origins

- **WHEN** a `UIDocument` containing `text.wrap = true`, a `remap` data binding, and a localization key is loaded alongside an equivalent `UIBuilder` tree arranged at fractional origin `500.1`
- **THEN** both trees produce identical hierarchy, bound updates (skipping unchanged evaluations), and line breaks matching measured height, and changing locale updates `Text` automatically

#### Scenario: Font atlas reattachment replays existing pages without dangling detached registries

- **WHEN** a secondary backend texture registry detaches from `UITextSystem` and is destroyed, and another registry later reattaches
- **THEN** subsequent glyph rasterization updates only live registries, and the reattached registry receives all current `0x40000000+` atlas pages under their existing IDs exactly once

### Requirement: UISharedTextureRegistry & Aurora UIRenderer with Layout-Space Rounded SDFs

`UITextSystem` SHALL own a backend-independent CPU `UISharedTextureRegistry` separate from `GetRegistry()`'s borrowed default backend, allocating automatic shared IDs in `[0x20000000, 0x3FFFFFFF]` and accepting explicit shared IDs `>= 0x80000000` (such as editor `WHEEL_TEXTURE_ID`, preserving immutable pixels and re-ensuring them on reset backends), isolated from low surface-local/viewport IDs and `0x40000000+` glyph pages; attaching a backend via `AddRegistry` SHALL replay current RGBA8 images and mirror subsequent updates/releases to live backends only. `UIRenderer` (`engine/ui/render`) SHALL translate `UIDrawData` through Aurora `GraphicsEncoder` / `ResourceGroup` (binding per-batch textures/samplers in Batch set 3, applying clip rects as scissors, honoring `DeviceCapability::clipSpaceYDown` for upright rendering across Vulkan/DX12/Metal, routing UI shaders through `ShaderResolver`/`ShaderLocalCache`, double/triple-buffering per-frame GPU vertex/index data, and queuing CPU texture updates into fresh GPU generations retired only after submission completion). Rounded-shape draws SHALL evaluate anti-aliased signed-distance functions from UV-interpolated layout-space coordinates against authored layout center, half-size, and radius (preserving standard texture UVs on textured quads and staying compatible with offline shader validation).

#### Scenario: Shared CPU textures synchronize across main and floating surfaces with generation-safe GPU updates

- **WHEN** editor icons (`0x20000000+`) and the color wheel (`0x80000000`) are registered before a floating surface attaches, and an owned shared image is later updated while a frame is in flight
- **THEN** the newly attached surface receives all existing shared RGBA8 images under identical IDs, `UpdateTexture` queues CPU pixels without mapping active staging buffers, upload creates a fresh GPU generation while retiring replaced generations only after completion, and releasing local or glyph IDs through the shared catalog is rejected

#### Scenario: Transformed rounded shapes render anti-aliased without MSAA across backends

- **WHEN** a rotated or scaled rounded panel and a textured image quad are rendered through `UIRenderer` on Vulkan, DX12, and Metal
- **THEN** both render upright with correct scissor clipping, the rounded panel evaluates its SDF accurately in layout space via UV coordinates with smooth corners, and the image quad samples its normal texture UVs
