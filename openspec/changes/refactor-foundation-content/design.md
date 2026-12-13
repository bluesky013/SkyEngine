## Context

The user approved retaining Content for foundation-object asset support on 2026-11-27. Curve is a generic evaluator without a World service. World persistence currently has built-in registration and direct GameApplication consumption in Framework, so moving files alone would create a reverse dependency.

## Ownership

| Owner | Responsibility |
| --- | --- |
| Core | Curve data, validation, interpolation and extrapolation |
| Framework | World/Actor/Component, generic assembly, asset infrastructure and the World asset loading consumer interface |
| Content.Assets.Static | World/Curve schemas, source/product codecs and conversion |
| Content.Metadata | Unique process-definition metadata and handler registration |
| Content.World | Session-owned implementation of the Framework World loading interface |
| Content.Builder.Static / Content.Builder.Module | World and Curve cook |
| Content.Editor.Static / Content.Editor | World/Curve documents, content-specific views and provider registration |
| Sandbox | Editor interfaces, commands, reflected forms, generic widgets and shell/viewport composition |

Content assets depend on Framework/Core. Content builder never depends on World sessions or editor. Framework contains no Content headers or link dependencies. The World loading interface exposes only a source path, World result and explicit diagnostic; failures preserve the previous result. Service initialization rejects a competing owner, and shutdown only withdraws the session's own service. Metadata registration remains independent of session retries.

World source and product formats move with their validation and reconstruction logic. Framework keeps a safe initial actor assembly operation instead of friendship with a Content schema. World reconstruction preserves subsystem-before-component attachment and failure rollback. Streaming residency remains Framework behavior; its source encoding belongs to Content.

EditorCore consumes a World document interface. Content supplies the concrete document; Content-specific panels use editor-side provider seams. Shell and widgets do not link Content.Editor. SandboxModule is the composition root and may assemble Content editors. General curve widgets remain in EditorWidgets and consume Core.

The editor's missing-manifest fallback preserves the same required provider ordering: Content.Editor depends on Content.Metadata, and SandboxModule depends on Content.Editor. It checks module registration failures before startup. World source editing does not require the Content.World product-loading service.

The [dependency diagram](../../../docs/architecture/content-dependencies/skyengine-dependencies.png) includes the engine subsystems and all ten plugins. Solid arrows show compile/link dependencies; dashed arrows show module loading dependencies. Repeated references to the same target reduce crossing, and grouped nodes show the union of their external dependencies. The adjacent README, JSON snapshot and renderer document the diagram's scope and regeneration.

## Compatibility

World and Curve asset type names, reflection identities and serialized layouts remain unchanged. All in-tree consumers and supplied manifests migrate together; legacy header forwarding is allowed only from the new implementation owner's include root and must not add a Framework-to-Content dependency. Old Curve module names are replaced by Content.Metadata/Builder.Module/Editor. Current custom manifests must make the same explicit migration.

Custom manifests replace Curve.Assets with Content.Metadata, Curve.Builder with Content.Builder.Module and Curve.Editor with Content.Editor. Applications using default World products load Content.World with its Content.Metadata dependency. C++ callers use `content/assets/WorldAsset.h` and the `SaveWorldJson`/`LoadWorldJson` functions in `content/assets/WorldSource.h`; successful source loading returns an unbuilt World candidate for explicit Build. The old World member JSON methods are removed. Pure Curve consumers use `core/math/Curve.h`; legacy curve headers forward from Core/Content include roots.

Content.Editor.Documents separates UI-free World documents/commands from the UI editor target, allowing EditorCore tests without Sandbox UI. Content.Editor itself follows SKY_BUILD_SANDBOX because the shell's World panels need it even when SKY_DEVELOP is OFF. General ModalDialog and panel chrome contracts moved to EditorWidgets/EditorUi so Content views do not depend on EditorShell.

## Validation

Configure the existing VS 2022 cache after closing SandboxEditor. Run source ownership and module-configuration checks, build real Core/Framework/Content libraries and modules, SandboxModule and affected consumer targets. Exercise curve sampling/source/product round trips, World source/product validation and rollback, loader conflicts/restart, editor document/history/provider behavior, and existing Framework lifecycle regressions. Record actual results without claiming unrun platform/UI acceptance.
