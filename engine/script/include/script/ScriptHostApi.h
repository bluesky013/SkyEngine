//
// Created on 2026/12/14.
//

#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {

    typedef uint32_t SkyScriptResultCode;
    typedef uint64_t SkyScriptObjectHandle;

    typedef enum SkyScriptValueKind : uint32_t {
        SKY_SCRIPT_VALUE_NONE   = 0,
        SKY_SCRIPT_VALUE_BOOL   = 1,
        SKY_SCRIPT_VALUE_INT64  = 2,
        SKY_SCRIPT_VALUE_UINT64 = 3,
        SKY_SCRIPT_VALUE_DOUBLE = 4,
        SKY_SCRIPT_VALUE_STRING = 5,
        SKY_SCRIPT_VALUE_OBJECT = 6,
        SKY_SCRIPT_VALUE_END    = 7
    } SkyScriptValueKind;

    // Flat C value cell for P/Invoke, Mono internal calls, Rust FFI, and WASM host imports.
    typedef struct SkyScriptValueC {
        SkyScriptValueKind kind;
        uint32_t           reserved;
        union {
            int64_t               i64;
            uint64_t              u64;
            double                f64;
            const char           *utf8;
            SkyScriptObjectHandle objectHandle;
        } payload;
        uint32_t stringLength;
    } SkyScriptValueC;

    typedef struct SkyScriptHostApiV1 {
        uint32_t abiVersion;
        uint32_t structSize;

        void (*Log)(uint32_t level, const char *tag, const char *message);

        uint32_t (*HasType)(const char *typeName);
        SkyScriptResultCode (*CreateObject)(const char *typeName, SkyScriptObjectHandle *outHandle);
        SkyScriptResultCode (*DestroyObject)(SkyScriptObjectHandle handle);

        SkyScriptResultCode (*GetMember)(SkyScriptObjectHandle handle,
                                         const char           *memberName,
                                         SkyScriptValueC      *outValue);
        SkyScriptResultCode (*SetMember)(SkyScriptObjectHandle  handle,
                                         const char            *memberName,
                                         const SkyScriptValueC *value);
        SkyScriptResultCode (*InvokeMethod)(SkyScriptObjectHandle  handle,
                                            const char            *methodName,
                                            const SkyScriptValueC *args,
                                            uint32_t               argCount,
                                            SkyScriptValueC       *outResult);

        // Releases UTF-8 strings returned inside SkyScriptValueC::payload.utf8.
        void (*FreeString)(const char *utf8);
        const char *(*GetLastError)();

        // Sequence container operations (appended cleanly; callers verify structSize).
        SkyScriptResultCode (*SequenceLength)(SkyScriptObjectHandle handle, uint64_t *outLength);
        SkyScriptResultCode (*SequenceGet)(SkyScriptObjectHandle handle, uint64_t index, SkyScriptValueC *outValue);
        SkyScriptResultCode (*SequenceSet)(SkyScriptObjectHandle handle, uint64_t index, const SkyScriptValueC *value);
        SkyScriptResultCode (*SequenceAppend)(SkyScriptObjectHandle handle, const SkyScriptValueC *value);
        SkyScriptResultCode (*SequenceClear)(SkyScriptObjectHandle handle);

        // Handle-validated World/Actor/Component operations (UUID strings avoid raw pointer lifetime coupling).
        SkyScriptResultCode (*WorldFindActorByName)(const char  *worldRuntimeIdUtf8,
                                                    const char  *actorNameUtf8,
                                                    const char **outActorUuidUtf8);
        SkyScriptResultCode (*ActorHasComponent)(const char *worldRuntimeIdUtf8,
                                                 const char *actorUuidUtf8,
                                                 const char *componentTypeUtf8,
                                                 uint32_t   *outHasComponent);
        SkyScriptResultCode (*ComponentGetProperty)(const char      *worldRuntimeIdUtf8,
                                                    const char      *actorUuidUtf8,
                                                    const char      *componentTypeUtf8,
                                                    const char      *fieldPathUtf8,
                                                    SkyScriptValueC *outValue);
        SkyScriptResultCode (*ComponentSetProperty)(const char            *worldRuntimeIdUtf8,
                                                    const char            *actorUuidUtf8,
                                                    const char            *componentTypeUtf8,
                                                    const char            *fieldPathUtf8,
                                                    const SkyScriptValueC *value);
    } SkyScriptHostApiV1;

} // extern "C"

namespace sky::script {

    constexpr uint32_t SCRIPT_HOST_ABI_VERSION_1 = 1;

    // Returns the process-unique C ABI dispatch table shared across DLLs via Environment.
    const SkyScriptHostApiV1 *GetScriptHostApiV1();

} // namespace sky::script
