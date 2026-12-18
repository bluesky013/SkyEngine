---
name: skyengine-coding-rules
description: Enforce SkyEngine C++ coding rules when writing or reviewing engine code. Covers prohibited patterns, preferred idioms, and type safety conventions.
compatibility: opencode
metadata:
  audience: contributors
  source: project conventions
---

# SkyEngine Coding Rules

Load this skill whenever writing, reviewing, or refactoring C++ code in this repository.

## Goal

Enforce project-wide coding conventions so that AI-generated code matches the standards expected by human reviewers.

## Working rules

- Apply these rules to ALL new and modified C++ code (`.h`, `.cpp`, `.inl`).
- When refactoring existing code that violates a rule, fix the violation only if it is within the scope of the current task. Do not silently expand scope.
- If a rule conflicts with an explicit user instruction, follow the user and note the deviation.

## Related skill

- Load `skyengine-clang-style` alongside this skill when the task depends on the repository's current `.clang-format` or `.clang-tidy` behavior.

---

## Rule 1 — No `dynamic_cast`

### Prohibition

Do **NOT** use `dynamic_cast` in any new or modified code.

### Rationale

- `dynamic_cast` requires RTTI, which increases binary size and degrades performance.
- SkyEngine builds may disable RTTI (`-fno-rtti` / `/GR-`), making `dynamic_cast` undefined behavior or a linker error.
- The engine already provides its own type identification and casting mechanisms where safe down-casts are needed.

### What to do instead

| Scenario | Preferred approach |
|---|---|
| Down-cast when the concrete type is **known** at the call site | `static_cast<Derived*>(base)` |
| Down-cast when the type must be **checked** at runtime | Use the engine's own RTTI / type-id system (e.g., type enums, `GetTypeId()`, or template-based safe casts provided by the framework) |
| Branching on multiple subtypes | Prefer the visitor pattern or virtual dispatch |

### Validate before downcasting

- Prefer an existing virtual interface, visitor, type tag, or ownership contract; do not introduce a second type/owner API solely to avoid RTTI.
- Use `static_cast` only after the concrete type is guaranteed. Validate externally supplied objects first, returning an explicit error for unknown owners or mismatched types.
- Native backend objects use `GetDevice()` to verify the exact device before downcasting. This requires the owner contract to guarantee that objects come from that device's implementation; a backend enum alone cannot establish device identity.
- Never mechanically replace `dynamic_cast` with `static_cast` or `reinterpret_cast`. Keep rejection behavior and cover the affected ownership boundary with meaningful negative cases.

### Detection

If you encounter existing `dynamic_cast` during a task, flag it in your response but do **not** remove it unless the current task explicitly covers that code path.

---

## Rule 2 — Explicit `const` on `auto` variables

### Requirement

When using `auto` to receive a return value that should be **const**, always write `const` explicitly. Do **NOT** rely on the return type to propagate const implicitly through `auto`.

### Forms

```cpp
// Good — const intent is visible at the declaration site
const auto  value = GetConfig();        // const by-value
const auto& ref   = GetConfig();        // const lvalue reference
const auto* ptr   = GetConfigPtr();     // pointer-to-const

// Bad — reader must look up GetConfig() to know whether value is const
auto value = GetConfig();               // const-ness hidden
auto& ref  = GetConfig();              // const-ness hidden behind return type
```

### Rationale

- `auto` strips top-level const from value types. A function returning `const T` becomes a mutable `T` when received by plain `auto`. Explicit `const auto` preserves the developer's intent.
- For references (`auto&`), the underlying const-ness is preserved by the language, but writing `const auto&` makes the **intent** immediately obvious without requiring the reader to inspect the callee signature.
- Consistent `const auto` / `const auto&` usage improves readability and prevents accidental mutation.

### Rule summary

| Declaration | When to use |
|---|---|
| `const auto x = ...` | Value should not be modified after initialization |
| `const auto& x = ...` | Binding to an existing object without copying; no mutation intended |
| `const auto* x = ...` | Pointer to data that should not be modified through this pointer |
| `auto x = ...` | Value **will** be modified later (mutable on purpose) |
| `auto& x = ...` | Reference **will** be used to mutate the referred object |

### Detection

When reviewing or writing code, if a variable received via `auto` is never modified after initialization, prefer `const auto` (or `const auto&` / `const auto*`).

---

## Rule 3 — Prefer forward declarations over `#include`

### Include delimiters and paths

- Use `<...>` for standard/system/third-party headers and project headers exposed through a target's include interface, even within that target. Keep the declared module path, e.g. `<aurora/rdg/FrozenFrameGraph.h>` or `<graph/FrameGraphBuilder.h>`; existing backend include roots use `<VulkanDevice.h>`.
- Use `"..."` for implementation-private headers, test helpers, and private generated headers, e.g. `"VulkanFrameCompiler.h"`, `"rdg/VulkanRDGBackend.h"`, or `"shaders/FrameGraphSPIRV.h"`. A private include directory or test access does not make a header public.
- Include the source's matching header first, with the delimiter determined by its visibility. Keep existing include groups; clang-format sorts within groups but does not choose delimiters.
- Use `/` in paths. Do not use `../` to bypass a module's public include path; existing private generated paths are allowed. Delimiters never grant access across a forbidden module boundary.
- During review, check quoted public headers and angle-bracket private headers against CMake include roots; fix only the task's affected code. Do not replace every quoted include mechanically.

### Requirement

In **header files** (`.h` / `.inl`), prefer forward-declaring a type over including its full definition whenever the full definition is not required.

### When a forward declaration is sufficient

A full `#include` is **not needed** when the header only uses a type in these ways:

| Usage in header | Forward declare? |
|---|---|
| Pointer or reference (`T*`, `T&`, `const T&`) | Yes |
| Return type of a declared (not defined) function | Yes |
| Parameter type of a declared (not defined) function | Yes |
| `std::unique_ptr<T>`, `std::shared_ptr<T>` member (destructor not in header) | Yes |
| Template type argument that the template does not instantiate | Yes |

### When `#include` is required

| Usage in header | Must include? |
|---|---|
| Base class (`class Foo : public Bar`) | Yes |
| Member variable by value (`Bar m_bar;`) | Yes |
| `sizeof(T)` or accessing members of `T` | Yes |
| Inline / template function body that calls `T` methods | Yes |
| `static_cast` / `reinterpret_cast` to `T` (needs complete type) | Yes |

### How to apply

```cpp
// Good — header only uses pointer; forward declare
// Foo.h
namespace sky {
class Bar;          // forward declaration

class Foo {
public:
    void Process(Bar* bar);
private:
    Bar* m_bar = nullptr;
};
} // namespace sky

// Foo.cpp — include the full definition where it is actually needed
#include "Bar.h"

void Foo::Process(Bar* bar) {
    bar->DoWork();  // full definition required here, and we have the #include
}
```

```cpp
// Bad — unnecessary include in header
// Foo.h
#include "Bar.h"   // ← full definition not needed here

class Foo {
public:
    void Process(Bar* bar);
private:
    Bar* m_bar = nullptr;
};
```

### Rationale

- Reduces header coupling and transitive include chains, improving compile times.
- Makes dependency relationships explicit: the `.cpp` that actually uses the type includes the header.
- Minimizes recompilation cascades when an included header changes.

### Guidelines

1. **Headers**: Always ask "do I need the full definition here?" before writing `#include`. If not, forward declare.
2. **Source files (`.cpp`)**: Include whatever is needed; forward declarations in `.cpp` files are rarely useful and can be confusing.
3. **Do not forward declare** standard library types (e.g., `std::vector`, `std::string`) — always `#include` their headers.
4. **Nested / inner classes** cannot be forward declared from outside their enclosing class — `#include` is required.

### Detection

When adding a new `#include` to a header, verify that the included type is used in a way that requires its full definition. If only pointers, references, or declarations are involved, replace the `#include` with a forward declaration.

---

## Rule 4 — C/C++ source files must be ASCII-only

### Requirement

All new and modified C/C++ source files must contain **ASCII characters only**, including:

- code
- comments
- string literals
- character literals
- preprocessor directives

This rule applies to `.c`, `.cc`, `.cpp`, `.cxx`, `.h`, `.hh`, `.hpp`, `.hxx`, and `.inl` files.

### Prohibition

Do **NOT** place non-ASCII characters in C/C++ source files, even when they appear only in comments or disabled code.

Examples of forbidden content include:

- Chinese, Japanese, or Korean characters in comments
- full-width punctuation such as `，` `。` `：` `；` `（` `）`
- smart quotes such as `“` `”` `‘` `’`
- em dashes / en dashes such as `—` `–`
- ellipsis `…`
- non-breaking spaces, full-width spaces, zero-width characters, or other invisible Unicode characters
- Unicode math symbols such as `×` `÷` `−`

### Rationale

- Source portability is more predictable when files stay within the basic source character set expected by C/C++ toolchains.
- Non-ASCII characters can be mis-decoded on different compilers, shells, terminals, editors, or Windows code pages.
- Visually similar Unicode characters can hide mistakes that are hard to spot during review.
- Invisible Unicode whitespace and control characters can introduce confusing parse, copy/paste, and diff problems.

### What to do instead

| If you want to write | Use this instead |
|---|---|
| `，` `。` `：` `；` | `,` `.` `:` `;` |
| `（` `）` `【` `】` | `(` `)` `[` `]` |
| `“` `”` `‘` `’` | `"` `'` or plain ASCII quotes |
| `—` `–` | `--` or `-` |
| `…` | `...` |
| `×` `÷` `−` | `*` `/` `-` |
| `　` or non-breaking space | plain ASCII space |
| localized text inside comments | English ASCII comments |
| non-ASCII user-facing text in source | move the text to assets/resources, or use explicit escaped byte/code-point sequences only when unavoidable |

### Prevention

1. Configure your editor to save C/C++ files as UTF-8 **without BOM**, but keep the file contents ASCII-only.
2. Disable smart punctuation / smart quotes for code editing.
3. When using an IME, switch back to ASCII input before editing code or comments.
4. Be careful with copy/paste from documents, chat tools, browsers, and issue trackers; they often introduce full-width punctuation or invisible characters.
5. Before submitting, scan changed C/C++ files for non-ASCII characters with your preferred search or validation tool.

### Detection

If you encounter existing non-ASCII characters in C/C++ source files during a task, replace them with ASCII-safe equivalents only when that file is already in scope for the current change. Otherwise, flag the issue in your response instead of silently expanding scope.

---

## Rule 5 — No trailing underscore on member variables

### Prohibition

Do **NOT** use a trailing underscore suffix (`_`) on class member variables in new or modified code.

### Rationale

- The majority of the SkyEngine codebase uses plain member names without a trailing underscore.
- Trailing underscores add visual noise and do not match the dominant repository style.

### What to do instead

Use descriptive, plain camelCase names for member variables.

```cpp
// Good
class Widget {
private:
    bool visible = false;
    std::string name;
};

// Bad
class Widget {
private:
    bool visible_ = false;
    std::string name_;
};
```

### Detection

If you encounter existing trailing-underscore members during a task, do **not** rename them unless they are already in scope.

---

## Rule 6 — Comments explain "why", not "what"

### Requirement

Prefer self-documenting code. Do **NOT** add comments that merely restate what the code does. Keep comments that explain non-obvious design decisions, invariants, ownership, or rationale ("why").

### Comments to omit

Comments that restate the code add noise and are removed:

```cpp
// Bad — restates the code
int i = 0;            // declare i and set to 0
i++;                  // increment i
class Foo {
    Foo();            // constructor
};
```

Also omit:

- Per-line comments on obvious statements (`// return value` above `return value;`).
- Comments that just repeat a method or variable name.
- Redundant trailing comments on self-evident parameter names.
- Long file-header banners beyond a one- or two-line purpose note.

### Comments to keep (key design comments)

Keep a comment when removing it would force a reader to reverse-engineer intent:

| Comment answers | Example |
|---|---|
| Non-obvious rationale | "GPU_ONLY so the buffer cannot be host-mapped." |
| Invariant / contract | "v1 textures are always GPU_ONLY." |
| Ownership / lifetime | "unique_ptr member makes the object non-copyable." |
| Delegation / boundary | "Upload delegates to the RHI queue; no staging logic here." |
| Deliberate limitation / follow-up | "Linear packer never frees; a pooled allocator is a follow-up." |
| API contract (threading, validity) | "Returns nullptr until the resource is created." |

### Comment length

- A non-diagram comment MUST be at most **two lines**. If the rationale needs more, put it in the change's
  `design.md` or in `docs/`, not inline.
- Diagrams / ASCII tables may exceed that; keep them only when a picture conveys the design faster than text.

### Guidance

- Before writing a comment, ask: "Would removing this comment change how a reader understands the design?" If the answer is no, drop it.
- If a comment and the code disagree, fix the comment or delete it — never leave a stale comment.
- For public/header API, a concise purpose comment per type or non-obvious method is expected; implementation details inside a function body rarely need comments.

### Detection

When reviewing or writing code, flag comments that only paraphrase the adjacent line, or that exceed two lines without being a diagram. Keep only the comments that carry design intent, rationale, or a non-obvious contract.

---

## Rule 7 — Build system: no hardcoded local absolute paths

### Requirement

Build configuration (`CMakeLists.txt`, `cmake/*.cmake`, `cmake/thirdparty.json`, `cmake/patches/*`, `python/*.py`) SHALL NOT hardcode local absolute paths (e.g. `D:/Code/Engine/...`, `/home/user/...`). Every path SHALL be derived from CMake variables (`${CMAKE_CURRENT_SOURCE_DIR}`, `${CMAKE_BINARY_DIR}`), the bootstrap's `3RD_PATH` / `3RD_FIND_PATH`, or a relative path.

### Why

Hardcoded absolute paths only exist on the author's machine, breaking CI and other developers, and make builds non-reproducible.

### What to use instead

- Third-party deps: declare in `cmake/thirdparty.json`, reference via `3RD_PATH/<pkg>` (resolved by the bootstrap).
- Files inside the repo: relative to `${CMAKE_CURRENT_SOURCE_DIR}` or the repo root.
- Cross-package artifacts: CMake cache variables set by the bootstrap (e.g. `3RD_FIND_PATH`).

### Detection

Flag any `-D...=`, `URL`, `SOURCE_DIR`, include path, or patch content containing a drive letter (`C:/`) or a home-directory prefix (`/home/`, `/Users/`).

---

## Rule 8 — Cross-DLL shared state: no per-DLL `static` singletons / one-shot guards

### Context

Core/Framework and every `*.Static` library (`Aurora.Adaptor.Static`, `AuroraCook.Static`, `Content.Adaptor`, `Physics`, `Network`, ...) are **static libraries linked into each module DLL**. Any function-local `static` therefore gets **one copy per DLL**, not one per process. State that must be visible process-wide (registries, caches, "run once" flags) silently breaks when read from another module.

### Prohibitions

1. Do **NOT** implement a process-wide shared registry/cache with a function-local `static T instance;`.
2. Do **NOT** use a function-local `static bool` as an "only register once" / idempotent-init guard when the guarded work touches shared state (e.g. registering types into the shared `SerializationContext`, registering a backend into a shared registry).

Both compile and appear to work within one module, then fail once a second module participates — a missing registration (consumer sees an empty registry) or a **duplicate registration assert** (`SerializationContext::Register` -> `SKY_ASSERT(!types.count(id))`).

### What to do instead

| Need | Use |
|---|---|
| Process-wide singleton registry/cache | `class X : public sky::Singleton<X>` + `friend class sky::Singleton<X>;` (instance stored in `Environment`, cross-DLL unique). Keep a `static X &Get()` only if callers need a reference. |
| Shared reflection metadata | One metadata owner in the process definition phase. Consumers declare dependencies and only bind. No Once/once_flag/static flag/existing-type skip/scratch node. |
| Purely module-local / non-shared state | a plain function-local `static` is fine |

### Examples

```cpp
// Bad — per-DLL singleton; another module's registrations are invisible
X &X::Get() { static X instance; return instance; }

// Good — cross-DLL unique
class X : public Singleton<X> {
    friend class Singleton<X>;
    X() = default;
};
X &X::Get() { return *Singleton<X>::Get(); }
```

```cpp
// Bad — per-DLL guard; the second DLL re-registers into the shared context -> assert
void Reflect(SerializationContext *ctx) { static bool done = false; if (done) return; done = true; ctx->Register<T>(...); }

// Good — the sole metadata owner calls this during definition creation.
void Reflect(SerializationContext *ctx) { ctx->Register<T>(...); }
```

### Detection

Search for function-local `static bool` and `static <Type> instance;` (e.g. `grep -rn "static bool\|static .* instance;"`). For each, ask: is the guarded/held state read or written by more than one module DLL? If yes, it is a bug. For reflection, inspect every caller and remove duplicate ownership at the source. Once/once_flag/existing-type checks are prohibited even when process-shared. Test main or gtest Environment owns fixture metadata; constructors, getters and per-test SetUp only consume it.

---

## Rule 9 — Editor / asset-view: investigate first, respect lifecycle, reuse framework

### Context

Editor UI (asset viewer, custom content providers, inspector) is event-driven and shares the asset/cook/UI subsystems. Doing heavy work mid-event or hand-rolling facilities the framework already provides causes crashes (use-after-free) and inconsistent UI. Observed failures: cooking during a pointer event (UAF), wrong source-path resolution, broken/overflowing scroll, no caret, inconsistent button hover.

### Prohibitions

1. Do **NOT** run heavy work (asset **cook** / reload / rebuild of the UI tree) inside a pointer/key/text event dispatch. Cooking (`BuildAllTargets`) rewrites products and can rebuild the very widget being dispatched → **use-after-free**. Event handlers only **enqueue** a request (`AssetCookService::RequestCook`); the deferred queue is drained on the main thread in the editor tick (once per frame). Save/close enqueue too — never cook inline.
2. Do **NOT** guess formats/schemas. Read the parser + spec + spec-of-record first (e.g. a material technique is an inline `MaterialTechniqueData {tag, shader, entry, renderState}`, **not** a deprecated `.tech` path string).
3. Do **NOT** hand-roll facilities the framework owns: source paths → `AssetDataBase::GetAbsoluteSourcePath(id, out)`; scroll clipping → the viewer element with `SetClipsChildren(true)` + `PushClip` (children positioned at full height, clipped by the viewport).
4. Do **NOT** let custom content replace the reflected cook-settings section: `BUNDLE` and `DATA` sections **coexist** (spec).
5. Do **NOT** ship temp diagnostics (`Diag(...)`/debug logs), demo projects, or dead endpoints. Remove them once verified.

### What to do instead

- **Investigate before coding**: `grep`/read the schema, parser, callers, and the spec delta; state the model you're implementing, then implement.
- **Separate edit from commit**: edits mutate an in-memory buffer + set a dirty flag; the base window owns **Save**, which writes the source **once** (batch all field mutations into one read/write) and enqueues a cook (`AssetCookService::RequestCook`); the editor tick drains it.
- **Cross-thread asset events arrive on the main thread**: `OnAssetBuildFinished` (cook worker / out-of-process monitor) and `OnAssetLoaded` (load worker) are posted to the `ThreadRole::Main` queue via `ThreadDispatcher` and broadcast when the main role dispatches (once per frame, before the tick). Do not assume a listener runs on a worker thread.
- **Reuse UI**: reflected values → `ReflectedFormView`; buttons → a **shared** button (hover/pressed/disabled), not per-row `uidraw` hand-drawing; text edit → show a real caret.
- **Get facts early**: when something misbehaves (missing rows, crash), add checkpoints/logging to find the exact step instead of blind edits; remove them after.
- **Mind lifecycle**: events are dispatched while elements/asset data are live; don't destroy/reload them mid-dispatch.

### Examples

```cpp
// Bad — cook inline during the edit event; rebuilds the widget being dispatched -> UAF crash
onEdited = [&]{ Persist(field); BuildAllTargets(asset); };

// Good — buffer on edit; write once + enqueue on Save; drained on the main thread in the editor tick
onEdited = [&]{ Buffer(field); dirty = true; };
bool Save() { WriteSource(buffer); AssetCookService::Get()->RequestCook(asset); dirty = false; }
```

```cpp
// Bad — guessed path (wrong for engine-mounted assets)
abs = workspaceRoot + "/" + relativeSourcePath;

// Good — framework resolves the mount root
db->GetAbsoluteSourcePath(id, abs);
```

### Detection

- Search for `BuildAllTargets(` / synchronous cook / heavy reload calls reachable from `OnPointerEvent`/`OnKeyEvent`/`OnTextInput`/`SetOnEdited`; event handlers should only `RequestCook`.
- Cross-thread asset events are main-thread: `OnAssetBuildFinished` / `OnAssetLoaded` arrive on the main role (via `ThreadDispatcher`), never a worker.
- Search for custom content that returns early when a DATA view exists (should render BUNDLE **and** DATA).
- Search for manual string-joining of source paths, manual scroll clamping, missing caret, ad-hoc hover.

---

## Rule 8 - Reuse existing implementations before adding new code

### Requirement

Before creating a new file, class, CMake target, tool, or subsystem, **search the repository for an existing
implementation** and reuse or extend it instead of duplicating it.

### Rationale

The repository already provides many utilities, tools and subsystems (e.g. the asset cook worker
`tools/asset_tool`, the asset/packaging pipeline, reflection panels, registries and `Singleton<T>`). Duplicating
them causes drift, broken invariants and rejected reviews. (Real incident: a second headless cook tool was written
that re-implemented `AssetTool`'s project bootstrap and ignored its IPC path.)

### How to apply

1. Search first - grep/glob for the capability, tool/target names in `CMakeLists.txt` / `plugins/plugins.json`, and
   the relevant `engine/*` interfaces - before writing anything.
2. Prefer extending an existing tool/host/module: add a mode/flag or a small seam rather than a parallel
   implementation.
3. If duplication is truly unavoidable, justify it in the change `design.md` (why the existing one cannot be reused).
4. If you introduced a duplicate, remove it and fold the behavior into the existing component.

### Detection

When adding a tool/target/file, if something similar already exists, flag it and reuse it. Re-implementing bootstrap,
registration, or serialization that another component already performs is a red flag.

## Rule 10 - Enum bounds and asset validation boundaries

### Requirement

- Do not use a concrete business enumerator as the upper bound of its entire enum, such as
  `value <= ShaderPlatform::HARMONYOS` or `ReadEnum(value, ShaderTarget::DXIL)`.
- Contiguous enums use an exclusive `END` / `COUNT` sentinel. Check the lower bound as needed and reject
  the sentinel itself. Keep existing serialized values unchanged when adding it.
- Separate **untrusted external inputs** from **trusted cooked binary products**:
  - **Untrusted external boundaries** (JSON/text source assets, Editor/MCP/CLI inputs, network messages,
    external plugin APIs, and cook/builder validation): validate every external integer before casting to
    the enum (especially before narrowing to an 8-bit underlying type) and preserve the caller's valid output
    on decode failure. Treat `UNKNOWN` / `UNDEFINED` according to the separate domain contract.
  - **Trusted cooked binary products** (`.bin` / `.pkg` emitted by engine builders/cookers): keep binary
    `Load()` focused on structural and memory safety (schema version, stream truncation, bounded container
    allocation counts against OOM, and variant/table discriminators). Do **not** layer redundant per-field
    business/enum validation (such as `BlendState` or `StencilState` fields) in cooked binary deserializers
    or downstream runtime consumers (`SceneAssetSource`, render bridges); validate once at authoring/cook.
- Sparse enums and bit flags require an explicit membership check or valid-bit mask at untrusted boundaries.
  A supported subset uses explicit members; enum range validity does not establish backend capability support.
- Do not replace the last member with a literal or `END - 1`. Use the exclusive boundary directly.

### Review checks

1. Inspect enum comparisons (`<`, `<=`, `>`, `>=`), reader bounds, loop limits and enum-indexed array sizes.
   A concrete enumerator used as a range limit is a review finding; comparisons with business meaning
   must be distinguished from whole-enum bounds.
2. Follow each changed enum through untrusted external decoding (JSON/CLI/MCP/network) and cook-time
   validation. Reject invalid values before narrowing and preserve the caller's valid output on failure.
3. Verify the last valid member, `END` / `COUNT`, a value above it and the input integer's maximum value at
   the authoring/cook boundary. Avoid duplicating per-field render-state checks in cooked binary `Load()` or
   runtime consumption paths.

<!-- Future rules go here as ## Rule N sections -->
