//
// Created by blues on 2024/6/2.
//

#pragma once

#include <script/ScriptStatus.h>
#include <script/ScriptValue.h>

struct _object;
typedef struct _object PyObject;

namespace sky::py {

    bool InitializeReflectionBindings();
    // Releases Python references while the interpreter is alive and the GIL is held.
    void DetachReflectionBindings();
    // Frees C++ backing arrays after Py_FinalizeEx completes.
    void ReleaseReflectionBindingStorage();

    PyObject *ScriptObjectToPython(const script::ScriptObject &value);
    PyObject *AnyToPython(const Any &value);
    bool      PythonToAny(PyObject *obj, const TypeInfoRT *info, Any &out);
    bool      PythonToInferredAny(PyObject *obj, Any &out);

} // namespace sky::py
