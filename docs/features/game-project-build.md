---
title: "Game Project Build & Packaging"
description: "Creating a game project, building its launcher/module, generating platform IDE projects, and the product-bundle packaging model."
updated: "2026-11-02"
---

## Game Project Build & Packaging

A SkyEngine project is a directory holding the descriptor (`<name>.skyproj`), the source assets (`assets/`),
configuration (`configs/`), a cache (`cache/`), and a single native codebase under `native/`. The game logic ships
as a runtime **module**: a shared library loaded by `ModuleManager`, or a tagged static factory linked into the
host. Generated modules use `sky_add_module` / `REGISTER_MODULE_TAGGED` for both modes. The runtime host (`Launcher`)
is **project-owned** — the engine no longer ships a launcher; it ships
**templates**.

### Creating a project

`python/package_project.py create` is the single implementation (the editor Project Manager shells out to it):

- `engine/templates/game/` — the game skeleton (`native/` CMake entry + module)
- `engine/templates/launcher/<platform>/` — the platform launcher entry, copied into `native/<platform>`

```
<Project>/
  <name>.skyproj  export_presets.json  .gitignore
  native/                       # the single native codebase
    CMakeLists.txt              # independent engine-consuming entry
    CMakePresets.json
    source/                     # game module <Name>Module
    android/  cpp/ java/<pkg>/ res/     # platform launcher entry (copied per platform)
    ios/  macos/  windows/      # platform launcher entry
  assets/ configs/ cache/
  build/<platform>/             # generated build/IDE projects + artifacts
```

The project consumes the engine as a library (its `native/CMakeLists.txt` includes the engine `cmake/*` helpers and
adds the engine + plugin targets) rather than adding the engine's root project — no symlinks, no copied engine
launcher. The target name stays `Launcher`, so engine/plugin `DEPENDENCIES Launcher` registrations keep working.

### Building the launcher and module

```bash
python3 python/package_project.py generate --project <p>.skyproj --preset <name>
cmake --build --preset <platform>      # in <Project>/native
```

Desktop output lands in `<Project>/build/<platform>/bin`: the launcher artifact is named after the **project
identifier** (`<Name>.exe` / `<Name>` / `<Name>.app`) and the game module is `<Name>Module` (`.dylib`/`.so`/`.dll`).
Point `SKY_ENGINE_ROOT` at the engine repository and bootstrap third-party with `python/third_party.py -p <platform>`.
On Win32 the preset is provided but build/run verification is expected on a Windows host.

For optimized editing with symbols and engine assertions, use the new `<platform>-develop` presets; see [Develop builds](develop-build.md). Original publishing presets continue to select Release.

### Renderer descriptor capacity

The project-owned launcher can pass per-frame descriptor budgets through the existing `GameApplication::Init(argc, argv)` arguments:

```text
--aurora-resource-descriptors 8192 --aurora-sampler-descriptors 2048 --aurora-descriptor-sets 4096
```

These optional capacities default to 1024 resource descriptors, 128 sampler descriptors and 256 descriptor sets. Each value must be a separate decimal integer in `[1, 65536]`; missing, duplicate, out-of-range and `--flag=value` arguments fail initialization explicitly. Direct renderer hosts can set the corresponding `RendererInitInfo::resourceDescriptors`, `samplerDescriptors` and `descriptorSets` fields. The provider validates them before device creation and passes them to the existing frame allocation limits. Budgets remain bounded and reset only when a retired frame slot receives a new lease; backend defaults are unchanged.

A crowd with 10 meshes of 25 primitives can require roughly 500 skinned draw bindings across the main and shadow passes, even with one shared texture atlas. The example above provides headroom for that workload without removing mesh parts or disabling shadows. This is a launcher configuration, not a new `.skyproj` or export-preset field. Use the same capacities for all cases in a performance comparison.

### Application identity, export presets, and signing

The descriptor's `settings` holds runtime settings and shared version defaults:

```json
"settings": { "rhi": "vulkan", "versionName": "1.0", "versionCode": 1 }
```

Each Android/HarmonyOS/iOS/macOS export preset owns its required `bundleId`. Android maps it to `applicationId`,
HarmonyOS to `bundleName`, and Apple to `CFBundleIdentifier`. Project creation seeds each preset once with
`com.skyengine.<sanitized-name>`; subsequent exports never derive or inherit an install ID from `.skyproj`.
The Android namespace and manifest Activity name come from the package declaration in the project-owned
`native/android/java/**/SkyEngineActivity.java`; changing a preset ID does not rewrite Java sources.
HarmonyOS signing must match that preset's ID and does not constrain Android's ID.

For existing projects, copy the old `settings.applicationId` into each intended platform preset's `bundleId`
(preserving published/signed identities), then remove it from `.skyproj`. Missing or invalid preset IDs fail
before cook/build/output changes. Old descriptor IDs are ignored by readers and are not written back.

Per-platform options live in **`export_presets.json`** (committed); secrets live in **`export_credentials.json`**
(never committed), like Godot's `export_presets.cfg` / `export_credentials.cfg`. Credentials resolve **env > file**.

```json
// export_presets.json (committed)
[ { "name": "Game-android", "platform": "android", "variant": "release", "bundleId": "com.acme.game",
    "abis": ["arm64-v8a"], "keystore": "release", "compileSdk": 34, "minSdk": 29, "targetSdk": 33 },
  { "name": "Game-ios",     "platform": "ios",   "bundleId": "com.acme.game.ios", "variant": "release", "packing": "static", "signing": "off" },
  { "name": "Game-macos",   "platform": "macos", "bundleId": "com.acme.game.macos", "variant": "release", "bundle": true, "signing": "off" } ]

// export_credentials.json (not committed)
{ "android": { "release": { "keystorePath": "~/.keys/acme.jks", "storePassword": "...",
                            "keyAlias": "release", "keyPassword": "..." } },
  "apple":   { "teamId": "...", "signingIdentity": "...", "provisioningProfile": "..." } }
```

Preset fields: `bundleId` (required install identity), `versionName`/`versionCode`, `variant`; **Apple**
`signing` (`auto` uses the credentials/team, `off` builds unsigned), `bundle` (macOS `.app`),
`team`/`signingIdentity`/`provisioningProfile` (override credentials); **Android** `abis`/`keystore`/`compileSdk`/
`minSdk`/`targetSdk`/`ndkVersion`; plus `cacheVariables`, `compileDefinitions`, `compileFlags`,
`extraConfigureArgs`, `extraBuildArgs`. These are editable from the editor Project Manager via the reflection panel.

Env overrides: `SKY_ANDROID_KEYSTORE`, `SKY_ANDROID_STORE_PASSWORD`, `SKY_ANDROID_KEY_ALIAS`,
`SKY_ANDROID_KEY_PASSWORD`, `SKY_APPLE_TEAM_ID`, `SKY_APPLE_SIGNING_IDENTITY`, `SKY_APPLE_PROVISIONING_PROFILE`.

Apple signing fields are forwarded when generating/configuring the Xcode project. The current Python
`package` resource collector requires `signing=off`: changing bundle contents after signing would invalidate
the signature. Use `apple-distribute` for signed local archive/export, as described below.
The unsigned IPA below is a package-structure artifact, not an ordinary-device installation result.

### Mobile screen orientation

Set `orientation` in each mobile preset in `export_presets.json`. Omitting the field or using `"default"`
selects **fixed landscape**. New Android, HarmonyOS and iOS presets explicitly use `"landscape"`.

```json
{ "name": "Game-harmonyos", "platform": "harmonyos", "orientation": "landscape" }
```

| Preset value | Android activity | HarmonyOS main ability | iOS supported orientations |
|---|---|---|---|
| `landscape` / `default` | `landscape` | `landscape` | LandscapeLeft |
| `portrait` | `portrait` | `portrait` | Portrait |
| `auto_rotation` | `fullSensor` | `auto_rotation` | Both portrait and both landscape orientations |
| `auto_rotation_landscape` | `sensorLandscape` | `auto_rotation_landscape` | LandscapeLeft, LandscapeRight |
| `auto_rotation_portrait` | `sensorPortrait` | `auto_rotation_portrait` | Portrait, PortraitUpsideDown |

`generate` and `package` apply the policy to the generated Android manifest, HarmonyOS `mainElement` ability,
or iOS export plist. Other abilities and metadata remain intact; project-owned files under `native/` are not
rewritten. The reflected export preset editor uses the same field. Invalid values fail before generation;
desktop presets accept the common landscape/default value without changing window behavior and reject other policies.

Install CLI dependencies with `python -m pip install -r python/requirements.txt`; HarmonyOS manifest generation
uses JSON5 parsing, including comments, single quotes, unquoted keys and trailing commas.

Existing iOS launchers need this cache variable before their `Launcher` target properties:

```cmake
set(SKY_IOS_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist" CACHE FILEPATH "Exported iOS application metadata")
```

Set that target's `MACOSX_BUNDLE_INFO_PLIST` to `"${SKY_IOS_INFO_PLIST}"`. The exporter creates
`build/ios/export/Info.plist` and passes its path to CMake; the original plist remains the metadata source.
Generation reports an explicit migration error for an older launcher without this hook. New projects include it.
Device-qualified iOS orientation arrays are updated along with the common array. Device/OS orientation restrictions
still apply; Android/iOS native package and device acceptance must be checked on their respective toolchains.

### Generating platform projects and packaging

```bash
python3 python/package_project.py generate --project <p>.skyproj --preset <name>
python3 python/package_project.py package  --project <p>.skyproj --preset <name>
```

- **Android**: instantiates `engine/templates/ide/android/` into `<Project>/build/android`, referencing `native/`
  (`externalNativeBuild` → `../../../native/CMakeLists.txt`; `java/res.srcDirs` → `../../../native/android/…`); the
  native library is `lib<Name>.so` (`loadLibrary("<Name>")` + manifest `lib_name` are tokenized). `package` runs the
  bundled gradle wrapper (`:app:assemble<variant>`) and copies the APK to `<Project>/build/android/<Name>-<variant>.apk`.
  It opens directly in Android Studio.
- **iOS / macOS**: `cmake --preset <platform>` in `native/` produces the `.xcodeproj` under `<Project>/build/<platform>`;
  the project launcher consumes `SKY_BUNDLE_ID` / `SKY_APPLE_TEAM_ID` / `SKY_APPLE_SIGNING_IDENTITY` /
  `SKY_APPLE_PROVISIONING_PROFILE`.
  `package` builds the app, cooks/stages resources into the runtime bundle root and collects
  `<Project>/build/ios/<Name>-unsigned.ipa` or `<Project>/build/macos/<Name>-macos.zip`.
  The macOS `.app` itself remains under `bin/<Config>/`. Archives preserve executable modes and symlinks.

Android build prerequisites (from the environment):

- `ANDROID_HOME` (or `ANDROID_SDK_ROOT`) with platform/build-tools and `ANDROID_NDK_HOME` (NDK `28.1.13356709`).
- `SKY_3RD_PATH` pointing at the Android third-party output (`python/third_party.py -p Android`).
- `JAVA_HOME` with a Gradle-compatible JDK (Gradle 8.10.2 supports up to Java 22; JDK 17/21 recommended). Some
  IDE-bundled runtimes are too new (e.g. a Java 25 JBR fails with `Unsupported class file major version 69`).

When several host configurations exist, `SKY_HOST_TOOLS_DIR` explicitly selects the directory containing
`AssetTool` and `ShaderCookTool` (for example `output/bin/Debug`). An explicit directory never falls back to
another configuration when a tool is missing. Without this variable, the existing Develop-first lookup remains.

### Signed Apple archive and local export

Run on macOS with Xcode, CMake and the selected platform's third-party dependencies. Copy an Apple preset
to a signed preset with `signing: "auto"`; keep `bundle: true` for macOS. Select existing signing materials
through the preset, external credentials or the environment variables above. iOS requires
a team; an external export-options plist can also supply `teamID`. Signing materials must already be
available to Xcode. This command does not create certificates or enable provisioning updates.

Apple `variant` accepts `debug` or `release` (default `release`) and selects Debug/Release throughout
configuration, archive and collection. `versionName`/`versionCode` override descriptor defaults in generated
export plist copies; project-owned source plists remain intact. Select the configuration with `variant`,
rather than `extraBuildArgs --config`.

```bash
python3 python/package_project.py apple-distribute --project <p>.skyproj --preset Game-macos-signed --archive-only
python3 python/package_project.py apple-distribute --project <p>.skyproj --preset Game-macos-signed --export-options <external-options.plist>
python3 python/package_project.py apple-distribute --project <p>.skyproj --preset Game-ios-signed --export-options <external-options.plist> --device <UDID> --launch
```

`--export-options` must identify an external Xcode plist outside the generated distribution directory.
Use a `method` compatible with the existing certificate/profile, `destination: export`, a matching `teamID`,
and `manageAppVersionAndBuildNumber: false` to preserve the preset version. `--archive-only` verifies only
the signed application archive and cannot be combined with export options or device installation.
Installation requires an explicit iOS device UDID; `--launch` requires `--device`.

Results live in `<Project>/build/<platform>/distribution/`: `Application.xcarchive`, `export/` (one IPA on
iOS or one app on macOS), phase logs and `result.json`. The command checks application-archive identity,
versions, executable, resource hashes and certificate signature before reporting success. Previous and
partial deliverables are retired on a failed distribution attempt; logs and compiled-object cache remain.
The workflow performs local export only; it does not upload to App Store/TestFlight or notarize macOS apps.

Signed archive resources are staged by the launcher's build step before Xcode's final CodeSign step.
Verification and export inspection only read the signed bundle. Existing projects must reconcile the
Apple archive helper in the current `engine/templates/game/native/CMakeLists.txt` and its invocation in
the platform launcher template, preserving project-specific sources and targets. macOS metadata also uses
the `SKY_MACOS_INFO_PLIST` cache hook, analogous to the iOS hook above. Older projects receive an explicit
migration error rather than having their native sources overwritten.

### Module packaging (dynamic / static)

Runtime modules are built and loaded two ways, selected by an option / export preset:

- **dynamic** (default): each module is a shared library (`REGISTER_MODULE`), loaded by `ModuleManager` via dlopen.
- **static** (`SKY_MODULE_PACKAGING=static`, preset `packing`): modules are compiled into the host. Each uses
  `REGISTER_MODULE_TAGGED(name)` producing a unique `sky_module_create_<tag>()` factory, where the tag is injected
  per module by `sky_add_module()` (`SKY_MODULE_TAG` = target name with `.`/`-` -> `_`). At configure time `sky_generate_static_modules()` emits `RegisterStaticModules.cpp` from the
  modules declared via `sky_add_module()`; the project launcher links those static modules plus the generated cpp,
  and `Application` calls `SkyEngineRegisterStaticModules(ModuleManager&)` before `LoadModules`. Static bundling also
  applies on platforms where dlopen of module code is restricted (e.g. iOS).

Modules opt in by declaring their target with `sky_add_module(...)` (instead of `sky_add_library(... SHARED)`) and
using `REGISTER_MODULE_TAGGED`.

The generated iOS preset selects static runtime modules. Its dynamically loaded Metal backend is an embedded
`Frameworks/Aurora.Metal.framework`, with a bundle-relative loader path and RPATH. macOS deploys modules beside
the executable under `Contents/MacOS`. Apple DEFAULT selects Metal; explicit backend/project preferences remain effective.

### Packaging ships cooked products

A shipped project packages the target platform's **cooked product bundles** (`product.index` plus `<uuid>.bin`
payloads; see [Asset Pipeline](asset-pipeline.md)) together with the game module and engine bundles. The raw
`assets/` sources are **not** shipped. The runtime loads product bundles only (engine `common`/`tex_*` plus the
project's cooked bundle) and requires no source catalog.

The project launcher's `--project <dir>` is a **development** mode: it mounts the project tree (including `assets/`)
and relies on on-demand cook in the editor. It is a convenience, not the shipping layout.

### Asset cook paths

Assets are authored under `assets/` and shipped as **cooked product bundles** (see [Asset Pipeline](asset-pipeline.md)).
Cook is performed by `AssetBuilderManager` (builders registered by modules such as `Aurora.Cook`); three entry points exist:

- **Editor on-demand**: the editor cooks a asset when it is first loaded (source catalog resolves missing products).
- **Out-of-process worker**: `tools/asset_tool` (target `AssetTool`) is a headless worker that mounts the project +
  engine filesystems, loads the builder modules, and serves cook requests over the length-prefixed frame protocol
  (`asset-cook-ipc`) when the host selects the out-of-process runner.
- **Headless batch (`--cook-all`)**: the same tool with `--project <dir> --engine <bundle> --cook-all --platform <p>`
  cooks every source into `<project>/products/` and exits (used by `python/package_project.py` before packaging, and
  the `--migrate` one-shot uses the same bootstrap).

### Product bundles in a package

A package ships only the bundles a **distribution** needs (an export preset), so a platform can ship several packages
without cross-tier UUID conflicts (quality tiers use distinct bundle names, e.g. `tex_low` vs `tex_hd`):

- Bundles are staged under `products/<bundle>/`:
  - **Android** → the APK's `assets/products/<bundle>/` (read at runtime via the APK asset filesystem).
  - **HarmonyOS** → the HAP's `resources/rawfile/products/<bundle>/`.
  - **iOS** → `<Name>.app/products/<bundle>/`.
  - **macOS** → `<Name>.app/Contents/Resources/products/<bundle>/`.
  - **non-bundle desktop** → `products/<bundle>/` beside the launcher.
- `package`/`generate` invoke the headless worker (`tools/asset_tool` -> `AssetTool
  --project <dir> --engine <bundle> --cook-all --platform <p>`) to cook into `<Project>/products/`.
  Android and HarmonyOS share one cook/staging sequence before Gradle/Hvigor;
  Apple `package` stages into the built unsigned app before collecting its archive;
  `apple-distribute` stages through the launcher before Xcode signs.
- `package_project.py` copies `<Project>/products/<bundle>` for each selected bundle and writes
  **`products/bundles.json`** (`{ platform, distribution, bundles: [...] }`). Selection comes from the preset's
  `bundles` list, else the cook config's distribution.
- `GameApplication` reads `products/bundles.json` and mounts **exactly** those bundles (no filesystem enumeration);
  when the manifest is absent it falls back to `common`. `--project` dev mode skips product bundles.
- With `assetPackaging: "pkg"` the staged `configs/` and `products/` are packed into `resourceNNN.pkg` volumes plus
  a `resource.meta` manifest at the bundle root (see the asset pipeline doc). The volumes are read-only
  `PackageFileSystem`s; product publishing/cook still writes to the native filesystem. `assetPackagingVolumeBytes`
  sets the per-volume byte limit (0 = single volume). Android keeps the volumes in `assets/` and disables APK
  compression for them. `shaderCachePackaging: "separate"` moves `products/shaders/` into its own
  `shader.meta`/`shaderNNN.pkg` group so the shader cache can be distributed or updated independently.

Missing AssetTool or a failed cook stops the command. Old APK/HAP/IPA/ZIP deliverables are retired before cooking.
Each export prepares configuration/product staging once; Apple also rebuilds the app directory while reusing
compiled objects, avoiding stale disabled-module binaries.

`stage_runtime_resources` is the common implementation for configs, selected products and development shader sources.
Android/HarmonyOS native builds do not write application assets/rawfile. Apple `package` also disables native resource
deployment (`SKY_DEPLOY_RUNTIME_RESOURCES=OFF`) and invokes the common stage after building the unsigned app.
Signed Apple archives disable that ordinary deployment owner and use the launcher's pre-sign `stage-runtime`
step instead. Standalone desktop/Apple IDE builds keep ordinary deployment enabled; Apple `generate` explicitly
restores it. macOS app data goes to `Contents/Resources`, while executables/modules stay in `Contents/MacOS`.
Runtime DLL/.so/framework collection remains separate from game resources.

After changing mobile assets/configs/export presets, rerun `generate` or `package` before building in Android Studio
or DevEco; a native-only rebuild consumes the previously generated resources. Existing projects created with older
templates must update the resource deployment block of `native/CMakeLists.txt` from the current game template
(including `SKY_DEPLOY_RUNTIME_RESOURCES`) and remove the separate project shader staging target. Preserve their
project-specific sources/targets. Newly created projects already contain this change; the local HarmonyPhysics
acceptance project also uses it and is excluded from version control under `examples/`.

### Reproducible cross-platform smoke test

`python3 python/tests/create_package_smoke.py --dir <parent>` creates one lean game and prints Android/iOS/macOS
package commands. `python3 python/tests/run_asset_tool_package_tests.py` exercises valid/rejected image cooks
against the built AssetTool. Set `SKY_3RD_PATH` for each platform and use a compatible JDK for Android.

See the [resolved-issue ledger](../../openspec/changes/archive/2026-10-16-complete-native-platform-services/validation.md#修复与补齐问题总表)
and [actual package acceptance](../../openspec/changes/archive/2026-10-16-complete-native-platform-services/package-validation.md)
for executed checks, exact versions, artifact hashes and the untested device/signing/GPU cases.
