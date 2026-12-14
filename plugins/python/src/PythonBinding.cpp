//
// Created by blues on 2024/6/2.
//

#include <python/PythonBinding.h>

#include <core/logger/Logger.h>
#include <framework/serialization/SerializationContext.h>
#include <script/ScriptReflectionBridge.h>

#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#define PY_SSIZE_T_CLEAN
#include <Python.h>

static const char *TAG = "PythonBinding";

namespace sky::py {
namespace {

    using script::ScriptDiagnostic;
    using script::ScriptErrorCode;
    using script::ScriptObject;
    using script::ScriptReflectionBridge;
    using script::ScriptStorageKind;

    struct PySkyObject {
        PyObject_HEAD
        ScriptObject object;
    };

    struct PySkyFunction {
        PyObject_HEAD
        PyObject    *owner;
        std::string *name;
    };

    struct PySkyContainer {
        PyObject_HEAD
        PyObject    *owner;
        std::string *memberName;
        ScriptObject container;
        bool         needsWriteBack;
    };

    struct MemberClosure {
        std::string memberName;
    };

    class PyRef {
    public:
        PyRef() = default;
        explicit PyRef(PyObject *obj) : ptr(obj)
        {
        }
        ~PyRef()
        {
            Py_XDECREF(ptr);
        }

        PyRef(const PyRef &)            = delete;
        PyRef &operator=(const PyRef &) = delete;

        PyRef(PyRef &&other) noexcept : ptr(other.ptr)
        {
            other.ptr = nullptr;
        }
        PyRef &operator=(PyRef &&other) noexcept
        {
            if (this != &other) {
                Py_XDECREF(ptr);
                ptr       = other.ptr;
                other.ptr = nullptr;
            }
            return *this;
        }

        PyObject *Get() const
        {
            return ptr;
        }
        PyObject *Release()
        {
            PyObject *tmp = ptr;
            ptr           = nullptr;
            return tmp;
        }
        explicit operator bool() const
        {
            return ptr != nullptr;
        }

    private:
        PyObject *ptr = nullptr;
    };

    std::mutex                                  g_bindingMutex;
    PyTypeObject                               *g_functionType   = nullptr;
    PyTypeObject                               *g_sequenceType   = nullptr;
    PyTypeObject                               *g_fixedArrayType = nullptr;
    PyTypeObject                               *g_mapType        = nullptr;
    std::unordered_map<Uuid, PyTypeObject *>    g_typeCache;
    std::unordered_map<PyTypeObject *, Uuid>    g_typeIds;
    std::vector<std::string *>                  g_specNames;
    std::vector<std::vector<PyGetSetDef> *>     g_getsetArrays;
    std::vector<std::vector<MemberClosure *> *> g_closureArrays;

    PyTypeObject *GetOrCreateType(const TypeNode *node);

    void SetPythonError(const ScriptDiagnostic &diag)
    {
        PyObject *excType = PyExc_RuntimeError;
        switch (diag.code) {
        case ScriptErrorCode::OVERFLOW_RANGE:
            excType = PyExc_OverflowError;
            break;
        case ScriptErrorCode::OUT_OF_RANGE:
            excType = PyExc_IndexError;
            break;
        case ScriptErrorCode::MEMBER_NOT_FOUND:
        case ScriptErrorCode::FUNCTION_NOT_FOUND:
        case ScriptErrorCode::READ_ONLY:
            excType = PyExc_AttributeError;
            break;
        case ScriptErrorCode::TYPE_NOT_FOUND:
            excType = PyExc_KeyError;
            break;
        case ScriptErrorCode::TYPE_MISMATCH:
        case ScriptErrorCode::INVALID_ARGUMENT:
            excType = PyExc_TypeError;
            break;
        default:
            excType = PyExc_RuntimeError;
            break;
        }
        PyErr_SetString(excType, diag.message.c_str());
    }

    const TypeInfoRT *ResolveElementInfo(const ContainerInfo *info)
    {
        if (info == nullptr) {
            return nullptr;
        }
        return info->valueTypeInfo != nullptr ? info->valueTypeInfo
                                              : ScriptReflectionBridge::FindTypeInfo(info->GetValueTypeId());
    }

    const TypeInfoRT *ResolveKeyInfo(const ContainerInfo *info)
    {
        if (info == nullptr) {
            return nullptr;
        }
        return info->keyTypeInfo != nullptr ? info->keyTypeInfo
                                            : ScriptReflectionBridge::FindTypeInfo(info->GetKeyTypeId());
    }

    bool WriteBackIfNeeded(PySkyContainer *self)
    {
        if (!self->needsWriteBack || self->owner == nullptr || self->memberName == nullptr) {
            return true;
        }
        auto      *ownerObj = reinterpret_cast<PySkyObject *>(self->owner);
        const auto diag     = ScriptReflectionBridge::SetMember(ownerObj->object, *self->memberName, self->container.ToAny());
        if (!diag) {
            SetPythonError(diag);
            return false;
        }
        return true;
    }

    bool FindSkyTypeId(PyTypeObject *type, Uuid &outId)
    {
        std::lock_guard<std::mutex> lock(g_bindingMutex);
        for (PyTypeObject *cursor = type; cursor != nullptr; cursor = cursor->tp_base) {
            const auto it = g_typeIds.find(cursor);
            if (it != g_typeIds.end()) {
                outId = it->second;
                return true;
            }
        }
        return false;
    }

    bool IsSkyObjectType(PyTypeObject *type)
    {
        Uuid unused;
        return FindSkyTypeId(type, unused);
    }

    PyObject *MakeSkyObject(const TypeNode *node, const ScriptObject &value)
    {
        PyTypeObject *type = GetOrCreateType(node);
        if (type == nullptr) {
            return nullptr;
        }

        auto *obj = reinterpret_cast<PySkyObject *>(type->tp_alloc(type, 0));
        if (obj == nullptr) {
            return nullptr;
        }
        new (&obj->object) ScriptObject(value);
        return reinterpret_cast<PyObject *>(obj);
    }

    PyObject *MakeContainerProxy(PyTypeObject      *proxyType,
                                 PyObject          *ownerObj,
                                 const std::string &memberName,
                                 const ScriptObject &container)
    {
        if (proxyType == nullptr) {
            PyErr_SetString(PyExc_RuntimeError, "container proxy type is not initialized");
            return nullptr;
        }
        auto *proxy = reinterpret_cast<PySkyContainer *>(proxyType->tp_alloc(proxyType, 0));
        if (proxy == nullptr) {
            return nullptr;
        }
        Py_XINCREF(ownerObj);
        proxy->owner          = ownerObj;
        proxy->memberName     = new std::string(memberName);
        proxy->needsWriteBack = (container.Kind() == ScriptStorageKind::OWNED_VALUE && ownerObj != nullptr);
        new (&proxy->container) ScriptObject(container);
        return reinterpret_cast<PyObject *>(proxy);
    }

    void ContainerDealloc(PyObject *selfObj)
    {
        auto *type = Py_TYPE(selfObj);
        auto *self = reinterpret_cast<PySkyContainer *>(selfObj);
        self->container.~ScriptObject();
        delete self->memberName;
        Py_XDECREF(self->owner);
        type->tp_free(selfObj);
        Py_DECREF(type);
    }

    bool CollectSequenceItems(PyObject *iterable, const TypeInfoRT *elemInfo, std::vector<Any> &outItems)
    {
        if (PyUnicode_Check(iterable) || PyBytes_Check(iterable)) {
            PyErr_SetString(PyExc_TypeError, "expected a sequence of elements, not str/bytes");
            return false;
        }
        PyRef fast(PySequence_Fast(iterable, "expected an iterable"));
        if (!fast) {
            return false;
        }
        const Py_ssize_t count = PySequence_Fast_GET_SIZE(fast.Get());
        PyObject       **items = PySequence_Fast_ITEMS(fast.Get());
        outItems.clear();
        outItems.reserve(static_cast<size_t>(count));
        for (Py_ssize_t i = 0; i < count; ++i) {
            Any converted;
            if (!PythonToAny(items[i], elemInfo, converted)) {
                return false;
            }
            outItems.push_back(std::move(converted));
        }
        return true;
    }

    bool ExtractMappingEntries(PyObject                         *mapping,
                               const TypeInfoRT                 *keyInfo,
                               const TypeInfoRT                 *valInfo,
                               std::vector<std::pair<Any, Any>> &outEntries)
    {
        PyRef items(PyMapping_Items(mapping));
        if (!items) {
            return false;
        }
        PyRef fastItems(PySequence_Fast(items.Get(), "mapping items() must return a sequence"));
        if (!fastItems) {
            return false;
        }
        const Py_ssize_t count = PySequence_Fast_GET_SIZE(fastItems.Get());
        PyObject       **rows  = PySequence_Fast_ITEMS(fastItems.Get());
        outEntries.clear();
        outEntries.reserve(static_cast<size_t>(count));
        for (Py_ssize_t i = 0; i < count; ++i) {
            PyRef pair(PySequence_Fast(rows[i], "mapping item must be a 2-element sequence"));
            if (!pair) {
                return false;
            }
            if (PySequence_Fast_GET_SIZE(pair.Get()) != 2) {
                PyErr_SetString(PyExc_TypeError, "mapping item must contain exactly 2 elements");
                return false;
            }
            PyObject **pairItems = PySequence_Fast_ITEMS(pair.Get());
            Any        k;
            Any        v;
            if (!PythonToAny(pairItems[0], keyInfo, k) || !PythonToAny(pairItems[1], valInfo, v)) {
                return false;
            }
            outEntries.emplace_back(std::move(k), std::move(v));
        }
        return true;
    }

    Py_ssize_t SequenceLength(PyObject *selfObj)
    {
        const auto *self  = reinterpret_cast<const PySkyContainer *>(selfObj);
        size_t      count = 0;
        const auto  diag  = ScriptReflectionBridge::SequenceLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return static_cast<Py_ssize_t>(count);
    }

    int SequenceContains(PyObject *selfObj, PyObject *itemObj)
    {
        const auto *self     = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto *elemInfo = ResolveElementInfo(self->container.Info()->containerInfo);
        Any         converted;
        if (!PythonToAny(itemObj, elemInfo, converted)) {
            PyErr_Clear();
            return 0;
        }
        bool       found = false;
        const auto diag  = ScriptReflectionBridge::SequenceContains(self->container, converted, found);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return found ? 1 : 0;
    }

    PyObject *SequenceGetItem(PyObject *selfObj, Py_ssize_t index)
    {
        const auto *self  = reinterpret_cast<const PySkyContainer *>(selfObj);
        size_t      count = 0;
        auto        diag  = ScriptReflectionBridge::SequenceLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (index < 0) {
            index += static_cast<Py_ssize_t>(count);
        }
        if (index < 0 || static_cast<size_t>(index) >= count) {
            PyErr_SetString(PyExc_IndexError, "sequence index out of range");
            return nullptr;
        }
        Any value;
        diag = ScriptReflectionBridge::SequenceGet(self->container, static_cast<size_t>(index), value);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        return AnyToPython(value);
    }

    int SequenceAssItem(PyObject *selfObj, Py_ssize_t index, PyObject *valueObj)
    {
        auto  *self  = reinterpret_cast<PySkyContainer *>(selfObj);
        size_t count = 0;
        auto   diag  = ScriptReflectionBridge::SequenceLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        if (index < 0) {
            index += static_cast<Py_ssize_t>(count);
        }
        if (index < 0 || static_cast<size_t>(index) >= count) {
            PyErr_SetString(PyExc_IndexError, "sequence index out of range");
            return -1;
        }
        if (valueObj == nullptr) {
            diag = ScriptReflectionBridge::SequenceErase(self->container, static_cast<size_t>(index));
            if (!diag) {
                SetPythonError(diag);
                return -1;
            }
            return WriteBackIfNeeded(self) ? 0 : -1;
        }

        const auto *elemInfo = ResolveElementInfo(self->container.Info()->containerInfo);
        Any         converted;
        if (!PythonToAny(valueObj, elemInfo, converted)) {
            return -1;
        }
        diag = ScriptReflectionBridge::SequenceSet(self->container, static_cast<size_t>(index), converted);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return WriteBackIfNeeded(self) ? 0 : -1;
    }

    PyObject *SequenceSubscript(PyObject *selfObj, PyObject *indexObj)
    {
        const Py_ssize_t index = PyNumber_AsSsize_t(indexObj, PyExc_IndexError);
        if (index == -1 && PyErr_Occurred() != nullptr) {
            return nullptr;
        }
        return SequenceGetItem(selfObj, index);
    }

    int SequenceAssSubscript(PyObject *selfObj, PyObject *indexObj, PyObject *valueObj)
    {
        const Py_ssize_t index = PyNumber_AsSsize_t(indexObj, PyExc_IndexError);
        if (index == -1 && PyErr_Occurred() != nullptr) {
            return -1;
        }
        return SequenceAssItem(selfObj, index, valueObj);
    }

    PyObject *SequenceAppend(PyObject *selfObj, PyObject *args)
    {
        auto     *self = reinterpret_cast<PySkyContainer *>(selfObj);
        PyObject *item = nullptr;
        if (!PyArg_ParseTuple(args, "O", &item)) {
            return nullptr;
        }
        const auto *elemInfo = ResolveElementInfo(self->container.Info()->containerInfo);
        Any         converted;
        if (!PythonToAny(item, elemInfo, converted)) {
            return nullptr;
        }
        const auto diag = ScriptReflectionBridge::SequenceAppend(self->container, converted);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *SequenceExtend(PyObject *selfObj, PyObject *args)
    {
        auto     *self     = reinterpret_cast<PySkyContainer *>(selfObj);
        PyObject *iterable = nullptr;
        if (!PyArg_ParseTuple(args, "O", &iterable)) {
            return nullptr;
        }
        const auto      *elemInfo = ResolveElementInfo(self->container.Info()->containerInfo);
        std::vector<Any> items;
        if (!CollectSequenceItems(iterable, elemInfo, items)) {
            return nullptr;
        }
        for (const auto &item : items) {
            const auto diag = ScriptReflectionBridge::SequenceAppend(self->container, item);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *SequencePop(PyObject *selfObj, PyObject *args)
    {
        auto      *self  = reinterpret_cast<PySkyContainer *>(selfObj);
        Py_ssize_t index = -1;
        if (!PyArg_ParseTuple(args, "|n", &index)) {
            return nullptr;
        }
        size_t count = 0;
        auto   diag  = ScriptReflectionBridge::SequenceLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (count == 0) {
            PyErr_SetString(PyExc_IndexError, "pop from empty sequence");
            return nullptr;
        }
        if (index < 0) {
            index += static_cast<Py_ssize_t>(count);
        }
        if (index < 0 || static_cast<size_t>(index) >= count) {
            PyErr_SetString(PyExc_IndexError, "pop index out of range");
            return nullptr;
        }
        Any removed;
        diag = ScriptReflectionBridge::SequenceGet(self->container, static_cast<size_t>(index), removed);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        diag = ScriptReflectionBridge::SequenceErase(self->container, static_cast<size_t>(index));
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        return AnyToPython(removed);
    }

    PyObject *SequenceErase(PyObject *selfObj, PyObject *args)
    {
        auto      *self  = reinterpret_cast<PySkyContainer *>(selfObj);
        Py_ssize_t index = 0;
        if (!PyArg_ParseTuple(args, "n", &index)) {
            return nullptr;
        }
        size_t count = 0;
        auto   diag  = ScriptReflectionBridge::SequenceLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (index < 0) {
            index += static_cast<Py_ssize_t>(count);
        }
        if (index < 0 || static_cast<size_t>(index) >= count) {
            PyErr_SetString(PyExc_IndexError, "sequence index out of range");
            return nullptr;
        }
        diag = ScriptReflectionBridge::SequenceErase(self->container, static_cast<size_t>(index));
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *SequenceClear(PyObject *selfObj, PyObject *)
    {
        auto      *self = reinterpret_cast<PySkyContainer *>(selfObj);
        const auto diag = ScriptReflectionBridge::SequenceClear(self->container);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *SequenceRepr(PyObject *selfObj)
    {
        PyRef list(PySequence_List(selfObj));
        if (!list) {
            return nullptr;
        }
        return PyUnicode_FromFormat("sky.sequence(%R)", list.Get());
    }

    PyMethodDef g_sequenceMethods[] = {
        {"append", SequenceAppend, METH_VARARGS, "append an element"},
        {"extend", SequenceExtend, METH_VARARGS, "append elements from an iterable"},
        {"pop", SequencePop, METH_VARARGS, "remove and return item at index (default last)"},
        {"erase", SequenceErase, METH_VARARGS, "erase an element by index"},
        {"clear", SequenceClear, METH_NOARGS, "clear all elements"},
        {nullptr, nullptr, 0, nullptr},
    };

    Py_ssize_t FixedArrayLength(PyObject *selfObj)
    {
        const auto *self  = reinterpret_cast<const PySkyContainer *>(selfObj);
        size_t      count = 0;
        const auto  diag  = ScriptReflectionBridge::FixedArrayLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return static_cast<Py_ssize_t>(count);
    }

    int FixedArrayContains(PyObject *selfObj, PyObject *itemObj)
    {
        const auto *self     = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto *elemInfo = ResolveElementInfo(self->container.Info()->containerInfo);
        Any         converted;
        if (!PythonToAny(itemObj, elemInfo, converted)) {
            PyErr_Clear();
            return 0;
        }
        bool       found = false;
        const auto diag  = ScriptReflectionBridge::FixedArrayContains(self->container, converted, found);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return found ? 1 : 0;
    }

    PyObject *FixedArrayGetItem(PyObject *selfObj, Py_ssize_t index)
    {
        const auto *self  = reinterpret_cast<const PySkyContainer *>(selfObj);
        size_t      count = 0;
        auto        diag  = ScriptReflectionBridge::FixedArrayLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (index < 0) {
            index += static_cast<Py_ssize_t>(count);
        }
        if (index < 0 || static_cast<size_t>(index) >= count) {
            PyErr_SetString(PyExc_IndexError, "fixed array index out of range");
            return nullptr;
        }
        Any value;
        diag = ScriptReflectionBridge::FixedArrayGet(self->container, static_cast<size_t>(index), value);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        return AnyToPython(value);
    }

    int FixedArrayAssItem(PyObject *selfObj, Py_ssize_t index, PyObject *valueObj)
    {
        if (valueObj == nullptr) {
            PyErr_SetString(PyExc_TypeError, "cannot delete element from fixed array");
            return -1;
        }
        auto  *self  = reinterpret_cast<PySkyContainer *>(selfObj);
        size_t count = 0;
        auto   diag  = ScriptReflectionBridge::FixedArrayLength(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        if (index < 0) {
            index += static_cast<Py_ssize_t>(count);
        }
        if (index < 0 || static_cast<size_t>(index) >= count) {
            PyErr_SetString(PyExc_IndexError, "fixed array index out of range");
            return -1;
        }
        const auto *elemInfo = ResolveElementInfo(self->container.Info()->containerInfo);
        Any         converted;
        if (!PythonToAny(valueObj, elemInfo, converted)) {
            return -1;
        }
        diag = ScriptReflectionBridge::FixedArraySet(self->container, static_cast<size_t>(index), converted);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return WriteBackIfNeeded(self) ? 0 : -1;
    }

    PyObject *FixedArraySubscript(PyObject *selfObj, PyObject *indexObj)
    {
        const Py_ssize_t index = PyNumber_AsSsize_t(indexObj, PyExc_IndexError);
        if (index == -1 && PyErr_Occurred() != nullptr) {
            return nullptr;
        }
        return FixedArrayGetItem(selfObj, index);
    }

    int FixedArrayAssSubscript(PyObject *selfObj, PyObject *indexObj, PyObject *valueObj)
    {
        const Py_ssize_t index = PyNumber_AsSsize_t(indexObj, PyExc_IndexError);
        if (index == -1 && PyErr_Occurred() != nullptr) {
            return -1;
        }
        return FixedArrayAssItem(selfObj, index, valueObj);
    }

    PyObject *FixedArrayRepr(PyObject *selfObj)
    {
        PyRef list(PySequence_List(selfObj));
        if (!list) {
            return nullptr;
        }
        return PyUnicode_FromFormat("sky.fixed_array(%R)", list.Get());
    }

    Py_ssize_t MapLength(PyObject *selfObj)
    {
        const auto *self  = reinterpret_cast<const PySkyContainer *>(selfObj);
        size_t      count = 0;
        const auto  diag  = ScriptReflectionBridge::AssociativeCount(self->container, count);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return static_cast<Py_ssize_t>(count);
    }

    int MapContains(PyObject *selfObj, PyObject *keyObj)
    {
        const auto *self    = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto *keyInfo = ResolveKeyInfo(self->container.Info()->containerInfo);
        Any         keyAny;
        if (!PythonToAny(keyObj, keyInfo, keyAny)) {
            PyErr_Clear();
            return 0;
        }
        bool       found = false;
        const auto diag  = ScriptReflectionBridge::AssociativeContains(self->container, keyAny, found);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return found ? 1 : 0;
    }

    PyObject *MapSubscript(PyObject *selfObj, PyObject *keyObj)
    {
        const auto *self    = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto *keyInfo = ResolveKeyInfo(self->container.Info()->containerInfo);
        Any         keyAny;
        if (!PythonToAny(keyObj, keyInfo, keyAny)) {
            return nullptr;
        }
        Any        value;
        const auto diag = ScriptReflectionBridge::AssociativeGet(self->container, keyAny, value);
        if (!diag) {
            if (diag.code == ScriptErrorCode::OUT_OF_RANGE) {
                PyErr_SetObject(PyExc_KeyError, keyObj);
            } else {
                SetPythonError(diag);
            }
            return nullptr;
        }
        return AnyToPython(value);
    }

    int MapAssSubscript(PyObject *selfObj, PyObject *keyObj, PyObject *valueObj)
    {
        auto       *self    = reinterpret_cast<PySkyContainer *>(selfObj);
        const auto *cInfo   = self->container.Info()->containerInfo;
        const auto *keyInfo = ResolveKeyInfo(cInfo);
        Any         keyAny;
        if (!PythonToAny(keyObj, keyInfo, keyAny)) {
            return -1;
        }
        if (valueObj == nullptr) {
            bool       erased = false;
            const auto diag   = ScriptReflectionBridge::AssociativeErase(self->container, keyAny, erased);
            if (!diag) {
                SetPythonError(diag);
                return -1;
            }
            if (!erased) {
                PyErr_SetObject(PyExc_KeyError, keyObj);
                return -1;
            }
            return WriteBackIfNeeded(self) ? 0 : -1;
        }
        const auto *valInfo = ResolveElementInfo(cInfo);
        Any         valAny;
        if (cInfo->associativeView->IsMap() && !PythonToAny(valueObj, valInfo, valAny)) {
            return -1;
        }
        const auto diag = ScriptReflectionBridge::AssociativeSet(self->container, keyAny, valAny);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return WriteBackIfNeeded(self) ? 0 : -1;
    }

    PyObject *MapKeys(PyObject *selfObj, PyObject *)
    {
        const auto      *self = reinterpret_cast<const PySkyContainer *>(selfObj);
        std::vector<Any> keys;
        const auto       diag = ScriptReflectionBridge::AssociativeKeys(self->container, keys);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        PyRef list(PyList_New(static_cast<Py_ssize_t>(keys.size())));
        if (!list) {
            return nullptr;
        }
        for (size_t i = 0; i < keys.size(); ++i) {
            PyObject *item = AnyToPython(keys[i]);
            if (item == nullptr) {
                return nullptr;
            }
            PyList_SetItem(list.Get(), static_cast<Py_ssize_t>(i), item);
        }
        return list.Release();
    }

    PyObject *MapValues(PyObject *selfObj, PyObject *)
    {
        const auto                      *self = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto                      *view = self->container.Info()->containerInfo->associativeView;
        std::vector<std::pair<Any, Any>> entries;
        const auto                       diag = ScriptReflectionBridge::AssociativeEntries(self->container, entries);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        PyRef list(PyList_New(static_cast<Py_ssize_t>(entries.size())));
        if (!list) {
            return nullptr;
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            PyObject *item = AnyToPython(view->IsMap() ? entries[i].second : entries[i].first);
            if (item == nullptr) {
                return nullptr;
            }
            PyList_SetItem(list.Get(), static_cast<Py_ssize_t>(i), item);
        }
        return list.Release();
    }

    PyObject *MapItems(PyObject *selfObj, PyObject *)
    {
        const auto *self = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto *view = self->container.Info()->containerInfo->associativeView;
        if (!view->IsMap()) {
            PyErr_SetString(PyExc_TypeError, "items() is only supported for map containers");
            return nullptr;
        }
        std::vector<std::pair<Any, Any>> entries;
        const auto                       diag = ScriptReflectionBridge::AssociativeEntries(self->container, entries);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        PyRef list(PyList_New(static_cast<Py_ssize_t>(entries.size())));
        if (!list) {
            return nullptr;
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            PyRef pair(PyTuple_New(2));
            if (!pair) {
                return nullptr;
            }
            PyObject *pyKey = AnyToPython(entries[i].first);
            if (pyKey == nullptr) {
                return nullptr;
            }
            PyTuple_SetItem(pair.Get(), 0, pyKey);
            PyObject *pyVal = AnyToPython(entries[i].second);
            if (pyVal == nullptr) {
                return nullptr;
            }
            PyTuple_SetItem(pair.Get(), 1, pyVal);
            PyList_SetItem(list.Get(), static_cast<Py_ssize_t>(i), pair.Release());
        }
        return list.Release();
    }

    PyObject *MapGet(PyObject *selfObj, PyObject *args)
    {
        PyObject *keyObj     = nullptr;
        PyObject *defaultObj = Py_None;
        if (!PyArg_ParseTuple(args, "O|O", &keyObj, &defaultObj)) {
            return nullptr;
        }
        const auto *self    = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto *keyInfo = ResolveKeyInfo(self->container.Info()->containerInfo);
        Any         keyAny;
        if (!PythonToAny(keyObj, keyInfo, keyAny)) {
            PyErr_Clear();
            Py_INCREF(defaultObj);
            return defaultObj;
        }
        Any        value;
        const auto diag = ScriptReflectionBridge::AssociativeGet(self->container, keyAny, value);
        if (!diag) {
            if (diag.code == ScriptErrorCode::OUT_OF_RANGE) {
                Py_INCREF(defaultObj);
                return defaultObj;
            }
            SetPythonError(diag);
            return nullptr;
        }
        return AnyToPython(value);
    }

    PyObject *MapUpdate(PyObject *selfObj, PyObject *args)
    {
        PyObject *mapping = nullptr;
        if (!PyArg_ParseTuple(args, "O", &mapping)) {
            return nullptr;
        }
        auto       *self  = reinterpret_cast<PySkyContainer *>(selfObj);
        const auto *cInfo = self->container.Info()->containerInfo;
        if (!cInfo->associativeView->IsMap()) {
            PyErr_SetString(PyExc_TypeError, "update() expects a map container");
            return nullptr;
        }
        std::vector<std::pair<Any, Any>> parsed;
        if (!ExtractMappingEntries(mapping, ResolveKeyInfo(cInfo), ResolveElementInfo(cInfo), parsed)) {
            return nullptr;
        }
        for (const auto &[k, v] : parsed) {
            const auto diag = ScriptReflectionBridge::AssociativeSet(self->container, k, v);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *MapAdd(PyObject *selfObj, PyObject *args)
    {
        PyObject *keyObj = nullptr;
        if (!PyArg_ParseTuple(args, "O", &keyObj)) {
            return nullptr;
        }
        auto       *self  = reinterpret_cast<PySkyContainer *>(selfObj);
        const auto *cInfo = self->container.Info()->containerInfo;
        if (cInfo->associativeView->IsMap()) {
            PyErr_SetString(PyExc_TypeError, "add() is only supported for set containers");
            return nullptr;
        }
        const auto *keyInfo = ResolveKeyInfo(cInfo);
        Any         keyAny;
        if (!PythonToAny(keyObj, keyInfo, keyAny)) {
            return nullptr;
        }
        const auto diag = ScriptReflectionBridge::AssociativeSet(self->container, keyAny, Any());
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *MapDiscard(PyObject *selfObj, PyObject *args)
    {
        PyObject *keyObj = nullptr;
        if (!PyArg_ParseTuple(args, "O", &keyObj)) {
            return nullptr;
        }
        auto       *self    = reinterpret_cast<PySkyContainer *>(selfObj);
        const auto *keyInfo = ResolveKeyInfo(self->container.Info()->containerInfo);
        Any         keyAny;
        if (!PythonToAny(keyObj, keyInfo, keyAny)) {
            PyErr_Clear();
            Py_RETURN_NONE;
        }
        bool       erased = false;
        const auto diag   = ScriptReflectionBridge::AssociativeErase(self->container, keyAny, erased);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (erased && !WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *MapRemove(PyObject *selfObj, PyObject *args)
    {
        PyObject *keyObj = nullptr;
        if (!PyArg_ParseTuple(args, "O", &keyObj)) {
            return nullptr;
        }
        auto       *self    = reinterpret_cast<PySkyContainer *>(selfObj);
        const auto *keyInfo = ResolveKeyInfo(self->container.Info()->containerInfo);
        Any         keyAny;
        if (!PythonToAny(keyObj, keyInfo, keyAny)) {
            return nullptr;
        }
        bool       erased = false;
        const auto diag   = ScriptReflectionBridge::AssociativeErase(self->container, keyAny, erased);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (!erased) {
            PyErr_SetObject(PyExc_KeyError, keyObj);
            return nullptr;
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *MapClear(PyObject *selfObj, PyObject *)
    {
        auto      *self = reinterpret_cast<PySkyContainer *>(selfObj);
        const auto diag = ScriptReflectionBridge::AssociativeClear(self->container);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        if (!WriteBackIfNeeded(self)) {
            return nullptr;
        }
        Py_RETURN_NONE;
    }

    PyObject *MapIter(PyObject *selfObj)
    {
        PyRef keys(MapKeys(selfObj, nullptr));
        if (!keys) {
            return nullptr;
        }
        return PyObject_GetIter(keys.Get());
    }

    PyObject *MapRepr(PyObject *selfObj)
    {
        const auto *self = reinterpret_cast<const PySkyContainer *>(selfObj);
        const auto *view = self->container.Info()->containerInfo->associativeView;
        if (!view->IsMap()) {
            PyRef keys(MapKeys(selfObj, nullptr));
            if (!keys) {
                return nullptr;
            }
            return PyUnicode_FromFormat("sky.set(%R)", keys.Get());
        }
        PyRef dict(PyDict_New());
        if (!dict) {
            return nullptr;
        }
        std::vector<std::pair<Any, Any>> entries;
        const auto                       diag = ScriptReflectionBridge::AssociativeEntries(self->container, entries);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        for (const auto &[k, v] : entries) {
            PyRef pyK(AnyToPython(k));
            PyRef pyV(AnyToPython(v));
            if (!pyK || !pyV || PyDict_SetItem(dict.Get(), pyK.Get(), pyV.Get()) != 0) {
                return nullptr;
            }
        }
        return PyUnicode_FromFormat("sky.map(%R)", dict.Get());
    }

    PyMethodDef g_mapMethods[] = {
        {"keys", MapKeys, METH_NOARGS, "list container keys"},
        {"values", MapValues, METH_NOARGS, "list container values"},
        {"items", MapItems, METH_NOARGS, "list (key, value) tuples for map containers"},
        {"get", MapGet, METH_VARARGS, "get value for key or default"},
        {"update", MapUpdate, METH_VARARGS, "insert/update entries from a mapping"},
        {"add", MapAdd, METH_VARARGS, "insert a key into a set container"},
        {"discard", MapDiscard, METH_VARARGS, "remove a key if present"},
        {"remove", MapRemove, METH_VARARGS, "remove a key or raise KeyError"},
        {"clear", MapClear, METH_NOARGS, "clear all entries"},
        {nullptr, nullptr, 0, nullptr},
    };

    PyObject *MemberGet(PyObject *selfObj, void *closure)
    {
        const auto *self = reinterpret_cast<const PySkyObject *>(selfObj);
        const auto *mc   = static_cast<const MemberClosure *>(closure);
        if (!self->object.IsValid()) {
            PyErr_SetString(PyExc_RuntimeError, "unbound sky object");
            return nullptr;
        }

        ScriptObject memberObj;
        const auto   diag = ScriptReflectionBridge::GetMember(self->object, mc->memberName, memberObj);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }

        const auto *cInfo = memberObj.Info() != nullptr ? memberObj.Info()->containerInfo : nullptr;
        if (cInfo != nullptr) {
            if (cInfo->optionalView != nullptr) {
                Any        inner;
                const auto optDiag = ScriptReflectionBridge::OptionalGet(memberObj, inner);
                if (!optDiag) {
                    SetPythonError(optDiag);
                    return nullptr;
                }
                if (!inner) {
                    Py_RETURN_NONE;
                }
                return AnyToPython(inner);
            }
            if (cInfo->sequenceView != nullptr) {
                return MakeContainerProxy(g_sequenceType, selfObj, mc->memberName, memberObj);
            }
            if (cInfo->fixedArrayView != nullptr) {
                return MakeContainerProxy(g_fixedArrayType, selfObj, mc->memberName, memberObj);
            }
            if (cInfo->associativeView != nullptr) {
                return MakeContainerProxy(g_mapType, selfObj, mc->memberName, memberObj);
            }
        }
        return ScriptObjectToPython(memberObj);
    }

    int AssignContainerMember(PySkyObject *self, const std::string &memberName, const ContainerInfo *cInfo, PyObject *value)
    {
        ScriptObject containerObj;
        auto         diag = ScriptReflectionBridge::GetMember(self->object, memberName, containerObj);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }

        if (cInfo->optionalView != nullptr) {
            if (value == Py_None) {
                diag = ScriptReflectionBridge::OptionalReset(containerObj);
            } else {
                const auto *innerInfo = ResolveElementInfo(cInfo);
                Any         converted;
                if (!PythonToAny(value, innerInfo, converted)) {
                    return -1;
                }
                diag = ScriptReflectionBridge::OptionalSet(containerObj, converted);
            }
        } else if (cInfo->sequenceView != nullptr) {
            std::vector<Any> items;
            if (!CollectSequenceItems(value, ResolveElementInfo(cInfo), items)) {
                return -1;
            }
            diag = ScriptReflectionBridge::SequenceReplaceAll(containerObj, items);
        } else if (cInfo->fixedArrayView != nullptr) {
            std::vector<Any> items;
            if (!CollectSequenceItems(value, ResolveElementInfo(cInfo), items)) {
                return -1;
            }
            diag = ScriptReflectionBridge::FixedArrayReplaceAll(containerObj, items);
        } else if (cInfo->associativeView != nullptr) {
            std::vector<std::pair<Any, Any>> entries;
            const auto                      *keyInfo = ResolveKeyInfo(cInfo);
            if (cInfo->associativeView->IsMap()) {
                if (!ExtractMappingEntries(value, keyInfo, ResolveElementInfo(cInfo), entries)) {
                    return -1;
                }
            } else {
                std::vector<Any> keys;
                if (!CollectSequenceItems(value, keyInfo, keys)) {
                    return -1;
                }
                entries.reserve(keys.size());
                for (auto &k : keys) {
                    entries.emplace_back(std::move(k), Any());
                }
            }
            diag = ScriptReflectionBridge::AssociativeReplaceAll(containerObj, entries);
        }

        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        if (containerObj.Kind() == ScriptStorageKind::OWNED_VALUE) {
            diag = ScriptReflectionBridge::SetMember(self->object, memberName, containerObj.ToAny());
            if (!diag) {
                SetPythonError(diag);
                return -1;
            }
        }
        return 0;
    }

    int MemberSet(PyObject *selfObj, PyObject *value, void *closure)
    {
        if (value == nullptr) {
            PyErr_SetString(PyExc_AttributeError, "cannot delete reflected member");
            return -1;
        }
        auto       *self = reinterpret_cast<PySkyObject *>(selfObj);
        const auto *mc   = static_cast<const MemberClosure *>(closure);
        if (!self->object.IsValid()) {
            PyErr_SetString(PyExc_RuntimeError, "unbound sky object");
            return -1;
        }

        const auto *node = ScriptReflectionBridge::FindTypeNode(self->object.Info());
        if (node == nullptr) {
            PyErr_SetString(PyExc_RuntimeError, "owner type is no longer registered");
            return -1;
        }
        const auto iter = node->members.find(mc->memberName);
        if (iter == node->members.end()) {
            PyErr_Format(PyExc_AttributeError, "member '%s' not found", mc->memberName.c_str());
            return -1;
        }
        const auto &member = iter->second;
        const auto *cInfo  = member.info != nullptr ? member.info->containerInfo : nullptr;
        if (cInfo != nullptr) {
            return AssignContainerMember(self, mc->memberName, cInfo, value);
        }

        Any converted;
        if (!PythonToAny(value, member.info, converted)) {
            return -1;
        }
        const auto diag = ScriptReflectionBridge::SetMember(self->object, mc->memberName, converted);
        if (!diag) {
            SetPythonError(diag);
            return -1;
        }
        return 0;
    }

    PyObject *ObjectNew(PyTypeObject *type, PyObject *, PyObject *)
    {
        auto *self = reinterpret_cast<PySkyObject *>(type->tp_alloc(type, 0));
        if (self == nullptr) {
            return nullptr;
        }
        new (&self->object) ScriptObject();
        return reinterpret_cast<PyObject *>(self);
    }

    int ObjectInit(PyObject *selfObj, PyObject *args, PyObject *)
    {
        auto *self = reinterpret_cast<PySkyObject *>(selfObj);
        Uuid  typeId;
        if (!FindSkyTypeId(Py_TYPE(selfObj), typeId)) {
            PyErr_SetString(PyExc_TypeError, "unbound reflected type");
            return -1;
        }
        const auto *node = ScriptReflectionBridge::FindTypeNodeById(typeId);
        if (node == nullptr || node->info == nullptr) {
            PyErr_SetString(PyExc_TypeError, "reflected type is no longer registered");
            return -1;
        }

        const Py_ssize_t argc = PyTuple_Size(args);
        if (argc < 0) {
            return -1;
        }

        for (const auto &ctr : node->constructList) {
            if (static_cast<Py_ssize_t>(ctr.argsNum) != argc) {
                continue;
            }
            std::vector<Any> anyArgs;
            anyArgs.reserve(static_cast<size_t>(argc));
            bool ok = true;
            for (Py_ssize_t i = 0; i < argc; ++i) {
                const TypeInfoRT *argInfo =
                    i < static_cast<Py_ssize_t>(ctr.argTypes.size()) ? ctr.argTypes[static_cast<size_t>(i)] : nullptr;
                Any converted;
                if (!PythonToAny(PyTuple_GetItem(args, i), argInfo, converted)) {
                    ok = false;
                    break;
                }
                anyArgs.push_back(std::move(converted));
            }
            if (!ok) {
                PyErr_Clear();
                continue;
            }
            ScriptObject constructed;
            if (ScriptReflectionBridge::Construct(*node, anyArgs, constructed)) {
                self->object = std::move(constructed);
                return 0;
            }
        }

        PyErr_Format(PyExc_TypeError, "no matching constructor for '%s'", std::string(node->info->name).c_str());
        return -1;
    }

    void ObjectDealloc(PyObject *selfObj)
    {
        auto *type = Py_TYPE(selfObj);
        auto *self = reinterpret_cast<PySkyObject *>(selfObj);
        self->object.~ScriptObject();
        type->tp_free(selfObj);
        Py_DECREF(type);
    }

    PyObject *ObjectRepr(PyObject *selfObj)
    {
        const auto *self     = reinterpret_cast<const PySkyObject *>(selfObj);
        const char *typeName = Py_TYPE(selfObj)->tp_name;
        if (!self->object.IsValid()) {
            return PyUnicode_FromFormat("<%s (unbound)>", typeName);
        }
        const auto *node = ScriptReflectionBridge::FindTypeNode(self->object.Info());
        if (node == nullptr || node->members.empty()) {
            return PyUnicode_FromFormat("<%s>", typeName);
        }

        const int reprStatus = Py_ReprEnter(selfObj);
        if (reprStatus != 0) {
            return reprStatus > 0 ? PyUnicode_FromFormat("<%s (...)>", typeName) : nullptr;
        }

        std::string out(typeName);
        out.push_back('(');
        bool   first = true;
        size_t shown = 0;
        for (const auto &entry : node->members) {
            if (shown >= 8) {
                out.append(", ...");
                break;
            }
            if (!first) {
                out.append(", ");
            }
            first = false;
            out.append(entry.first);
            out.push_back('=');
            PyRef attr(PyObject_GetAttrString(selfObj, entry.first.data()));
            if (!attr) {
                PyErr_Clear();
                out.append("<?>");
            } else {
                PyRef reprObj(PyObject_Repr(attr.Get()));
                if (!reprObj) {
                    PyErr_Clear();
                    out.append("<?>");
                } else if (const char *reprText = PyUnicode_AsUTF8(reprObj.Get()); reprText != nullptr) {
                    out.append(reprText);
                }
            }
            ++shown;
        }
        out.push_back(')');
        Py_ReprLeave(selfObj);
        return PyUnicode_FromStringAndSize(out.data(), static_cast<Py_ssize_t>(out.size()));
    }

    PyObject *ObjectRichCompare(PyObject *lhsObj, PyObject *rhsObj, int op)
    {
        if (op != Py_EQ && op != Py_NE) {
            Py_RETURN_NOTIMPLEMENTED;
        }
        if (!IsSkyObjectType(Py_TYPE(lhsObj)) || !IsSkyObjectType(Py_TYPE(rhsObj))) {
            Py_RETURN_NOTIMPLEMENTED;
        }
        const auto *lhs = reinterpret_cast<const PySkyObject *>(lhsObj);
        const auto *rhs = reinterpret_cast<const PySkyObject *>(rhsObj);
        if (!lhs->object.IsValid() || !rhs->object.IsValid()) {
            const bool equal = (!lhs->object.IsValid() && !rhs->object.IsValid());
            return PyBool_FromLong((op == Py_EQ ? equal : !equal) ? 1 : 0);
        }
        bool       equal = false;
        const auto diag  = ScriptReflectionBridge::ObjectEquals(lhs->object, rhs->object, equal);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        return PyBool_FromLong((op == Py_EQ ? equal : !equal) ? 1 : 0);
    }

    PyObject *ObjectDir(PyObject *selfObj, PyObject *)
    {
        const auto *self = reinterpret_cast<const PySkyObject *>(selfObj);
        PyRef       list(PyList_New(0));
        if (!list) {
            return nullptr;
        }
        if (self->object.IsValid()) {
            if (const auto *node = ScriptReflectionBridge::FindTypeNode(self->object.Info()); node != nullptr) {
                for (const auto &entry : node->members) {
                    PyRef name(PyUnicode_FromStringAndSize(entry.first.data(), static_cast<Py_ssize_t>(entry.first.size())));
                    if (!name || PyList_Append(list.Get(), name.Get()) != 0) {
                        return nullptr;
                    }
                }
                for (const auto &entry : node->functions) {
                    PyRef name(PyUnicode_FromStringAndSize(entry.first.data(), static_cast<Py_ssize_t>(entry.first.size())));
                    if (!name || PyList_Append(list.Get(), name.Get()) != 0) {
                        return nullptr;
                    }
                }
                for (const auto &entry : node->enums) {
                    PyRef name(PyUnicode_FromStringAndSize(entry.second.data(), static_cast<Py_ssize_t>(entry.second.size())));
                    if (!name || PyList_Append(list.Get(), name.Get()) != 0) {
                        return nullptr;
                    }
                }
            }
        }
        return list.Release();
    }

    PyMethodDef g_objectMethods[] = {
        {"__dir__", ObjectDir, METH_NOARGS, "list reflected members, functions, and enum constants"},
        {nullptr, nullptr, 0, nullptr},
    };

    PyObject *FunctionCall(PyObject *selfObj, PyObject *args, PyObject *)
    {
        auto *self  = reinterpret_cast<PySkyFunction *>(selfObj);
        auto *owner = reinterpret_cast<PySkyObject *>(self->owner);
        if (!owner->object.IsValid()) {
            PyErr_SetString(PyExc_RuntimeError, "unbound object");
            return nullptr;
        }

        const auto *node = ScriptReflectionBridge::FindTypeNode(owner->object.Info());
        if (node == nullptr) {
            PyErr_SetString(PyExc_RuntimeError, "owner type is no longer registered");
            return nullptr;
        }
        const auto iter = node->functions.find(std::string_view(*self->name));
        if (iter == node->functions.end()) {
            PyErr_SetString(PyExc_AttributeError, "function not found");
            return nullptr;
        }
        const auto      &fn   = iter->second;
        const Py_ssize_t argc = PyTuple_Size(args);
        if (argc < 0) {
            return nullptr;
        }
        if (static_cast<uint32_t>(argc) != fn.argsNum) {
            PyErr_Format(PyExc_TypeError, "expected %u arguments", fn.argsNum);
            return nullptr;
        }

        std::vector<Any> anyArgs;
        anyArgs.reserve(static_cast<size_t>(argc));
        for (Py_ssize_t i = 0; i < argc; ++i) {
            const TypeInfoRT *argInfo =
                i < static_cast<Py_ssize_t>(fn.argTypes.size()) ? fn.argTypes[static_cast<size_t>(i)] : nullptr;
            Any converted;
            if (!PythonToAny(PyTuple_GetItem(args, i), argInfo, converted)) {
                return nullptr;
            }
            anyArgs.push_back(std::move(converted));
        }

        Any        result;
        const auto diag = ScriptReflectionBridge::InvokeFunction(owner->object, *self->name, anyArgs, result);
        if (!diag) {
            SetPythonError(diag);
            return nullptr;
        }
        return AnyToPython(result);
    }

    void FunctionDealloc(PyObject *selfObj)
    {
        auto *type = Py_TYPE(selfObj);
        auto *self = reinterpret_cast<PySkyFunction *>(selfObj);
        Py_XDECREF(self->owner);
        delete self->name;
        type->tp_free(selfObj);
        Py_DECREF(type);
    }

    PyObject *ObjectGetAttro(PyObject *selfObj, PyObject *nameObj)
    {
        PyObject *result = PyObject_GenericGetAttr(selfObj, nameObj);
        if (result != nullptr) {
            return result;
        }
        if (!PyErr_ExceptionMatches(PyExc_AttributeError)) {
            return nullptr;
        }
        PyErr_Clear();

        const auto *self = reinterpret_cast<const PySkyObject *>(selfObj);
        const char *name = PyUnicode_AsUTF8(nameObj);
        if (name == nullptr) {
            return nullptr;
        }

        if (self->object.IsValid()) {
            const auto *node = ScriptReflectionBridge::FindTypeNode(self->object.Info());
            if (node != nullptr && node->functions.find(std::string_view(name)) != node->functions.end()) {
                auto *fn = reinterpret_cast<PySkyFunction *>(g_functionType->tp_alloc(g_functionType, 0));
                if (fn == nullptr) {
                    return nullptr;
                }
                Py_INCREF(selfObj);
                fn->owner = selfObj;
                fn->name  = new std::string(name);
                return reinterpret_cast<PyObject *>(fn);
            }
        }

        PyErr_Format(PyExc_AttributeError, "'%s' object has no attribute '%s'", Py_TYPE(selfObj)->tp_name, name);
        return nullptr;
    }

    PyTypeObject *GetOrCreateType(const TypeNode *node)
    {
        if (node == nullptr || node->info == nullptr) {
            return nullptr;
        }

        {
            std::lock_guard<std::mutex> lock(g_bindingMutex);
            const auto                  cached = g_typeCache.find(node->info->registeredId);
            if (cached != g_typeCache.end()) {
                return cached->second;
            }
        }

        auto *name     = new std::string("sky." + std::string(node->info->name));
        auto *getset   = new std::vector<PyGetSetDef>();
        auto *closures = new std::vector<MemberClosure *>();

        for (const auto &entry : node->members) {
            const auto &member = entry.second;
            if (member.getterConstFn == nullptr && member.getterFn == nullptr && member.addressFn == nullptr) {
                continue;
            }
            auto *closure = new MemberClosure{std::string(entry.first)};
            closures->push_back(closure);

            PyGetSetDef def{};
            def.name    = const_cast<char *>(closure->memberName.c_str());
            def.get     = MemberGet;
            def.set     = (!member.isConst && (member.setterFn != nullptr || member.addressFn != nullptr)) ? MemberSet : nullptr;
            def.closure = closure;
            getset->push_back(def);
        }
        getset->push_back(PyGetSetDef{nullptr, nullptr, nullptr, nullptr, nullptr});

        PyType_Slot slots[9];
        slots[0] = {Py_tp_new, reinterpret_cast<void *>(ObjectNew)};
        slots[1] = {Py_tp_init, reinterpret_cast<void *>(ObjectInit)};
        slots[2] = {Py_tp_dealloc, reinterpret_cast<void *>(ObjectDealloc)};
        slots[3] = {Py_tp_repr, reinterpret_cast<void *>(ObjectRepr)};
        slots[4] = {Py_tp_richcompare, reinterpret_cast<void *>(ObjectRichCompare)};
        slots[5] = {Py_tp_getattro, reinterpret_cast<void *>(ObjectGetAttro)};
        slots[6] = {Py_tp_methods, reinterpret_cast<void *>(g_objectMethods)};
        slots[7] = {Py_tp_getset, getset->data()};
        slots[8] = {0, nullptr};

        PyType_Spec spec{};
        spec.name      = name->c_str();
        spec.basicsize = sizeof(PySkyObject);
        spec.itemsize  = 0;
        spec.flags     = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE;
        spec.slots     = slots;

        auto *type = reinterpret_cast<PyTypeObject *>(PyType_FromSpec(&spec));
        if (type == nullptr) {
            delete name;
            delete getset;
            for (auto *closure : *closures) {
                delete closure;
            }
            delete closures;
            return nullptr;
        }

        const bool isSignedEnum = node->info->staticInfo != nullptr && node->info->staticInfo->isSigned;
        for (const auto &entry : node->enums) {
            PyRef enumVal(isSignedEnum ? PyLong_FromLongLong(static_cast<long long>(entry.first))
                                       : PyLong_FromUnsignedLongLong(entry.first));
            if (enumVal) {
                PyObject_SetAttrString(reinterpret_cast<PyObject *>(type), entry.second.data(), enumVal.Get());
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_bindingMutex);
            g_specNames.push_back(name);
            g_getsetArrays.push_back(getset);
            g_closureArrays.push_back(closures);
            g_typeCache[node->info->registeredId] = type;
            g_typeIds[type]                       = node->info->registeredId;
        }

        return type;
    }

    PyObject *SkyTypes(PyObject *, PyObject *)
    {
        const auto names = ScriptReflectionBridge::GetAllTypeNames();
        PyRef      list(PyList_New(static_cast<Py_ssize_t>(names.size())));
        if (!list) {
            return nullptr;
        }
        for (size_t i = 0; i < names.size(); ++i) {
            PyObject *item = PyUnicode_FromStringAndSize(names[i].data(), static_cast<Py_ssize_t>(names[i].size()));
            if (item == nullptr) {
                return nullptr;
            }
            PyList_SetItem(list.Get(), static_cast<Py_ssize_t>(i), item);
        }
        return list.Release();
    }

    PyObject *SkyType(PyObject *, PyObject *args)
    {
        const char *name = nullptr;
        if (!PyArg_ParseTuple(args, "s", &name)) {
            return nullptr;
        }
        const auto *node = ScriptReflectionBridge::FindTypeNode(name);
        if (node == nullptr) {
            PyErr_Format(PyExc_KeyError, "type '%s' is not registered", name);
            return nullptr;
        }
        PyTypeObject *type = GetOrCreateType(node);
        if (type == nullptr) {
            return nullptr;
        }
        Py_INCREF(type);
        return reinterpret_cast<PyObject *>(type);
    }

    PyObject *SkyMake(PyObject *, PyObject *args)
    {
        const Py_ssize_t argc = PyTuple_Size(args);
        if (argc < 1) {
            PyErr_SetString(PyExc_TypeError, "make(name, *args)");
            return nullptr;
        }
        const char *name = PyUnicode_AsUTF8(PyTuple_GetItem(args, 0));
        if (name == nullptr) {
            return nullptr;
        }
        const auto *node = ScriptReflectionBridge::FindTypeNode(name);
        if (node == nullptr) {
            PyErr_Format(PyExc_KeyError, "type '%s' is not registered", name);
            return nullptr;
        }
        PyTypeObject *type = GetOrCreateType(node);
        if (type == nullptr) {
            return nullptr;
        }

        PyRef ctorArgs(PyTuple_New(argc - 1));
        if (!ctorArgs) {
            return nullptr;
        }
        for (Py_ssize_t i = 1; i < argc; ++i) {
            PyObject *item = PyTuple_GetItem(args, i);
            Py_INCREF(item);
            PyTuple_SetItem(ctorArgs.Get(), i - 1, item);
        }
        return PyObject_CallObject(reinterpret_cast<PyObject *>(type), ctorArgs.Get());
    }

    PyObject *SkyDescribe(PyObject *, PyObject *args)
    {
        const char *name = nullptr;
        if (!PyArg_ParseTuple(args, "s", &name)) {
            return nullptr;
        }
        const auto *node = ScriptReflectionBridge::FindTypeNode(name);
        if (node == nullptr || node->info == nullptr) {
            PyErr_Format(PyExc_KeyError, "type '%s' is not registered", name);
            return nullptr;
        }

        PyRef infoDict(PyDict_New());
        PyRef membersList(PyList_New(0));
        PyRef funcsList(PyList_New(0));
        PyRef enumsDict(PyDict_New());
        if (!infoDict || !membersList || !funcsList || !enumsDict) {
            return nullptr;
        }

        PyRef typeName(PyUnicode_FromStringAndSize(node->info->name.data(), static_cast<Py_ssize_t>(node->info->name.size())));
        if (!typeName || PyDict_SetItemString(infoDict.Get(), "name", typeName.Get()) != 0) {
            return nullptr;
        }

        for (const auto &entry : node->members) {
            PyRef mName(PyUnicode_FromStringAndSize(entry.first.data(), static_cast<Py_ssize_t>(entry.first.size())));
            if (!mName || PyList_Append(membersList.Get(), mName.Get()) != 0) {
                return nullptr;
            }
        }
        for (const auto &entry : node->functions) {
            PyRef fName(PyUnicode_FromStringAndSize(entry.first.data(), static_cast<Py_ssize_t>(entry.first.size())));
            if (!fName || PyList_Append(funcsList.Get(), fName.Get()) != 0) {
                return nullptr;
            }
        }
        const bool isSignedEnum = node->info->staticInfo != nullptr && node->info->staticInfo->isSigned;
        for (const auto &entry : node->enums) {
            PyRef eVal(isSignedEnum ? PyLong_FromLongLong(static_cast<long long>(entry.first))
                                    : PyLong_FromUnsignedLongLong(entry.first));
            if (!eVal || PyDict_SetItemString(enumsDict.Get(), entry.second.data(), eVal.Get()) != 0) {
                return nullptr;
            }
        }

        if (PyDict_SetItemString(infoDict.Get(), "members", membersList.Get()) != 0 ||
            PyDict_SetItemString(infoDict.Get(), "functions", funcsList.Get()) != 0 ||
            PyDict_SetItemString(infoDict.Get(), "enums", enumsDict.Get()) != 0) {
            return nullptr;
        }
        return infoDict.Release();
    }

    PyObject *SkyLogInfo(PyObject *, PyObject *args)
    {
        const char *msg = nullptr;
        if (!PyArg_ParseTuple(args, "s", &msg)) {
            return nullptr;
        }
        LOG_I("Python", "%s", msg);
        Py_RETURN_NONE;
    }

    PyObject *SkyLogWarn(PyObject *, PyObject *args)
    {
        const char *msg = nullptr;
        if (!PyArg_ParseTuple(args, "s", &msg)) {
            return nullptr;
        }
        LOG_W("Python", "%s", msg);
        Py_RETURN_NONE;
    }

    PyObject *SkyLogError(PyObject *, PyObject *args)
    {
        const char *msg = nullptr;
        if (!PyArg_ParseTuple(args, "s", &msg)) {
            return nullptr;
        }
        LOG_E("Python", "%s", msg);
        Py_RETURN_NONE;
    }

    PyMethodDef g_skyMethods[] = {
        {"types", SkyTypes, METH_NOARGS, "list registered type names"},
        {"type", SkyType, METH_VARARGS, "get a reflected type by name"},
        {"make", SkyMake, METH_VARARGS, "construct a reflected value by type name"},
        {"describe", SkyDescribe, METH_VARARGS, "inspect members, functions, and enums of a registered type"},
        {"log_info", SkyLogInfo, METH_VARARGS, "log an info message to the engine logger"},
        {"log_warn", SkyLogWarn, METH_VARARGS, "log a warning message to the engine logger"},
        {"log_error", SkyLogError, METH_VARARGS, "log an error message to the engine logger"},
        {nullptr, nullptr, 0, nullptr},
    };

    PyModuleDef g_skyModule = {
        PyModuleDef_HEAD_INIT,
        "sky",
        "SkyEngine reflection bindings",
        -1,
        g_skyMethods,
    };

    PyTypeObject *CreateHeapType(const char *name, int basicsize, PyType_Slot *slots)
    {
        PyType_Spec spec{};
        spec.name      = name;
        spec.basicsize = basicsize;
        spec.itemsize  = 0;
        spec.flags     = Py_TPFLAGS_DEFAULT;
        spec.slots     = slots;
        return reinterpret_cast<PyTypeObject *>(PyType_FromSpec(&spec));
    }

} // namespace

    PyObject *ScriptObjectToPython(const ScriptObject &value)
    {
        if (!value.IsValid()) {
            Py_RETURN_NONE;
        }
        const auto *info = value.Info();
        if (info->staticInfo == nullptr) {
            PyErr_SetString(PyExc_TypeError, "missing static type info");
            return nullptr;
        }

        if (ScriptReflectionBridge::IsStringType(info)) {
            std::string text;
            const auto  diag = ScriptReflectionBridge::ReadString(info, value.ConstData(), text);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
            return PyUnicode_FromStringAndSize(text.data(), static_cast<Py_ssize_t>(text.size()));
        }
        if (info->staticInfo->primitiveKind == PrimitiveKind::BOOL) {
            bool       flag = false;
            const auto diag = ScriptReflectionBridge::ReadBool(info, value.ConstData(), flag);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
            return PyBool_FromLong(flag ? 1 : 0);
        }
        if (ScriptReflectionBridge::IsFloatingPoint(info)) {
            double     number = 0.0;
            const auto diag   = ScriptReflectionBridge::ReadDouble(info, value.ConstData(), number);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
            return PyFloat_FromDouble(number);
        }
        if (info->staticInfo->isEnum) {
            if (info->staticInfo->isSigned) {
                int64_t    raw  = 0;
                const auto diag = ScriptReflectionBridge::ReadInt64(info, value.ConstData(), raw);
                if (!diag) {
                    SetPythonError(diag);
                    return nullptr;
                }
                return PyLong_FromLongLong(raw);
            }
            uint64_t   raw  = 0;
            const auto diag = ScriptReflectionBridge::ReadUint64(info, value.ConstData(), raw);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
            return PyLong_FromUnsignedLongLong(raw);
        }
        if (ScriptReflectionBridge::IsUnsignedInteger(info)) {
            uint64_t   raw  = 0;
            const auto diag = ScriptReflectionBridge::ReadUint64(info, value.ConstData(), raw);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
            return PyLong_FromUnsignedLongLong(raw);
        }
        if (ScriptReflectionBridge::IsSignedInteger(info)) {
            int64_t    raw  = 0;
            const auto diag = ScriptReflectionBridge::ReadInt64(info, value.ConstData(), raw);
            if (!diag) {
                SetPythonError(diag);
                return nullptr;
            }
            return PyLong_FromLongLong(raw);
        }

        if (const auto *cInfo = info->containerInfo; cInfo != nullptr) {
            if (cInfo->optionalView != nullptr) {
                Any        inner;
                const auto optDiag = ScriptReflectionBridge::OptionalGet(value, inner);
                if (!optDiag) {
                    SetPythonError(optDiag);
                    return nullptr;
                }
                return inner ? AnyToPython(inner) : (Py_INCREF(Py_None), Py_None);
            }
            if (cInfo->sequenceView != nullptr) {
                return MakeContainerProxy(g_sequenceType, nullptr, "", value);
            }
            if (cInfo->fixedArrayView != nullptr) {
                return MakeContainerProxy(g_fixedArrayType, nullptr, "", value);
            }
            if (cInfo->associativeView != nullptr) {
                return MakeContainerProxy(g_mapType, nullptr, "", value);
            }
        }

        if (const auto *node = ScriptReflectionBridge::FindTypeNode(info); node != nullptr) {
            return MakeSkyObject(node, value);
        }

        PyErr_Format(PyExc_TypeError, "cannot convert type '%s' to python", std::string(info->name).c_str());
        return nullptr;
    }

    PyObject *AnyToPython(const Any &value)
    {
        if (!value) {
            Py_RETURN_NONE;
        }
        return ScriptObjectToPython(ScriptObject::FromOwned(value));
    }

    bool PythonToAny(PyObject *obj, const TypeInfoRT *info, Any &out)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            PyErr_SetString(PyExc_TypeError, "unknown target type");
            return false;
        }

        if (info->staticInfo->primitiveKind == PrimitiveKind::BOOL) {
            const int truth = PyObject_IsTrue(obj);
            if (truth < 0) {
                return false;
            }
            const auto diag = ScriptReflectionBridge::MakeBool(info, truth == 1, out);
            if (!diag) {
                SetPythonError(diag);
                return false;
            }
            return true;
        }
        if (ScriptReflectionBridge::IsStringType(info)) {
            if (!PyUnicode_Check(obj)) {
                PyErr_SetString(PyExc_TypeError, "expected str");
                return false;
            }
            Py_ssize_t  length = 0;
            const char *text   = PyUnicode_AsUTF8AndSize(obj, &length);
            if (text == nullptr) {
                return false;
            }
            const auto diag = ScriptReflectionBridge::MakeString(info, std::string_view(text, static_cast<size_t>(length)), out);
            if (!diag) {
                SetPythonError(diag);
                return false;
            }
            return true;
        }
        if (ScriptReflectionBridge::IsFloatingPoint(info)) {
            const double number = PyFloat_AsDouble(obj);
            if (number == -1.0 && PyErr_Occurred() != nullptr) {
                return false;
            }
            const auto diag = ScriptReflectionBridge::MakeDouble(info, number, out);
            if (!diag) {
                SetPythonError(diag);
                return false;
            }
            return true;
        }
        if (info->staticInfo->isEnum || info->staticInfo->isInteger) {
            const bool isUnsigned = info->staticInfo->isEnum ? !info->staticInfo->isSigned
                                                             : ScriptReflectionBridge::IsUnsignedInteger(info);
            if (isUnsigned) {
                const unsigned long long raw = PyLong_AsUnsignedLongLong(obj);
                if (raw == static_cast<unsigned long long>(-1) && PyErr_Occurred() != nullptr) {
                    return false;
                }
                const auto diag = ScriptReflectionBridge::MakeUint64(info, static_cast<uint64_t>(raw), out);
                if (!diag) {
                    SetPythonError(diag);
                    return false;
                }
                return true;
            }
            const long long raw = PyLong_AsLongLong(obj);
            if (raw == -1 && PyErr_Occurred() != nullptr) {
                return false;
            }
            const auto diag = ScriptReflectionBridge::MakeInt64(info, static_cast<int64_t>(raw), out);
            if (!diag) {
                SetPythonError(diag);
                return false;
            }
            return true;
        }

        if (IsSkyObjectType(Py_TYPE(obj))) {
            const auto *src = reinterpret_cast<const PySkyObject *>(obj);
            if (src->object.IsValid() && detail::SameTypeInfo(src->object.Info(), info)) {
                out = src->object.ToAny();
                return static_cast<bool>(out);
            }
        }

        PyErr_Format(PyExc_TypeError, "cannot convert python object to '%s'", std::string(info->name).c_str());
        return false;
    }

    bool PythonToInferredAny(PyObject *obj, Any &out)
    {
        if (obj == nullptr || obj == Py_None) {
            out = Any();
            return true;
        }
        if (PyBool_Check(obj)) {
            out = Any(obj == Py_True);
            return true;
        }
        if (PyLong_Check(obj)) {
            const long long raw = PyLong_AsLongLong(obj);
            if (raw == -1 && PyErr_Occurred() != nullptr) {
                return false;
            }
            out = Any(static_cast<int64_t>(raw));
            return true;
        }
        if (PyFloat_Check(obj)) {
            out = Any(PyFloat_AsDouble(obj));
            return true;
        }
        if (PyUnicode_Check(obj)) {
            Py_ssize_t  length = 0;
            const char *text   = PyUnicode_AsUTF8AndSize(obj, &length);
            if (text == nullptr) {
                return false;
            }
            out = Any(std::string(text, static_cast<size_t>(length)));
            return true;
        }
        if (IsSkyObjectType(Py_TYPE(obj))) {
            const auto *src = reinterpret_cast<const PySkyObject *>(obj);
            if (!src->object.IsValid()) {
                PyErr_SetString(PyExc_RuntimeError, "unbound sky object");
                return false;
            }
            out = src->object.ToAny();
            return static_cast<bool>(out);
        }
        PyErr_Format(PyExc_TypeError, "cannot infer C++ type for python '%s'", Py_TYPE(obj)->tp_name);
        return false;
    }

    bool InitializeReflectionBindings()
    {
        SerializationContext::Get();
        SKY_ASSERT(TypeInfo<float>::RegisteredId() && TypeInfo<int32_t>::RegisteredId());

        PyType_Slot fnSlots[] = {
            {Py_tp_dealloc, reinterpret_cast<void *>(FunctionDealloc)},
            {Py_tp_call, reinterpret_cast<void *>(FunctionCall)},
            {0, nullptr},
        };
        g_functionType = CreateHeapType("sky.function", sizeof(PySkyFunction), fnSlots);
        if (g_functionType == nullptr) {
            LOG_E(TAG, "failed to create sky.function type");
            return false;
        }

        PyType_Slot seqSlots[] = {
            {Py_tp_dealloc, reinterpret_cast<void *>(ContainerDealloc)},
            {Py_tp_repr, reinterpret_cast<void *>(SequenceRepr)},
            {Py_tp_methods, reinterpret_cast<void *>(g_sequenceMethods)},
            {Py_tp_iter, reinterpret_cast<void *>(PySeqIter_New)},
            {Py_sq_length, reinterpret_cast<void *>(SequenceLength)},
            {Py_sq_item, reinterpret_cast<void *>(SequenceGetItem)},
            {Py_sq_ass_item, reinterpret_cast<void *>(SequenceAssItem)},
            {Py_sq_contains, reinterpret_cast<void *>(SequenceContains)},
            {Py_mp_length, reinterpret_cast<void *>(SequenceLength)},
            {Py_mp_subscript, reinterpret_cast<void *>(SequenceSubscript)},
            {Py_mp_ass_subscript, reinterpret_cast<void *>(SequenceAssSubscript)},
            {0, nullptr},
        };
        g_sequenceType = CreateHeapType("sky.sequence", sizeof(PySkyContainer), seqSlots);
        if (g_sequenceType == nullptr) {
            LOG_E(TAG, "failed to create sky.sequence type");
            return false;
        }

        PyType_Slot arrSlots[] = {
            {Py_tp_dealloc, reinterpret_cast<void *>(ContainerDealloc)},
            {Py_tp_repr, reinterpret_cast<void *>(FixedArrayRepr)},
            {Py_tp_iter, reinterpret_cast<void *>(PySeqIter_New)},
            {Py_sq_length, reinterpret_cast<void *>(FixedArrayLength)},
            {Py_sq_item, reinterpret_cast<void *>(FixedArrayGetItem)},
            {Py_sq_ass_item, reinterpret_cast<void *>(FixedArrayAssItem)},
            {Py_sq_contains, reinterpret_cast<void *>(FixedArrayContains)},
            {Py_mp_length, reinterpret_cast<void *>(FixedArrayLength)},
            {Py_mp_subscript, reinterpret_cast<void *>(FixedArraySubscript)},
            {Py_mp_ass_subscript, reinterpret_cast<void *>(FixedArrayAssSubscript)},
            {0, nullptr},
        };
        g_fixedArrayType = CreateHeapType("sky.fixed_array", sizeof(PySkyContainer), arrSlots);
        if (g_fixedArrayType == nullptr) {
            LOG_E(TAG, "failed to create sky.fixed_array type");
            return false;
        }

        PyType_Slot mapSlots[] = {
            {Py_tp_dealloc, reinterpret_cast<void *>(ContainerDealloc)},
            {Py_tp_repr, reinterpret_cast<void *>(MapRepr)},
            {Py_tp_iter, reinterpret_cast<void *>(MapIter)},
            {Py_tp_methods, reinterpret_cast<void *>(g_mapMethods)},
            {Py_sq_contains, reinterpret_cast<void *>(MapContains)},
            {Py_mp_length, reinterpret_cast<void *>(MapLength)},
            {Py_mp_subscript, reinterpret_cast<void *>(MapSubscript)},
            {Py_mp_ass_subscript, reinterpret_cast<void *>(MapAssSubscript)},
            {0, nullptr},
        };
        g_mapType = CreateHeapType("sky.map", sizeof(PySkyContainer), mapSlots);
        if (g_mapType == nullptr) {
            LOG_E(TAG, "failed to create sky.map type");
            return false;
        }

        PyObject *module = PyModule_Create(&g_skyModule);
        if (module == nullptr) {
            LOG_E(TAG, "failed to create sky module");
            return false;
        }
        if (PyDict_SetItemString(PyImport_GetModuleDict(), "sky", module) != 0) {
            Py_DECREF(module);
            LOG_E(TAG, "failed to register sky module");
            return false;
        }
        Py_DECREF(module);
        return true;
    }

    void DetachReflectionBindings()
    {
        std::lock_guard<std::mutex> lock(g_bindingMutex);
        for (const auto &entry : g_typeCache) {
            Py_XDECREF(entry.second);
        }
        g_typeCache.clear();
        g_typeIds.clear();

        Py_CLEAR(g_functionType);
        Py_CLEAR(g_sequenceType);
        Py_CLEAR(g_fixedArrayType);
        Py_CLEAR(g_mapType);
    }

    void ReleaseReflectionBindingStorage()
    {
        std::lock_guard<std::mutex> lock(g_bindingMutex);
        for (auto *name : g_specNames) {
            delete name;
        }
        g_specNames.clear();

        for (auto *getset : g_getsetArrays) {
            delete getset;
        }
        g_getsetArrays.clear();

        for (auto *closures : g_closureArrays) {
            for (auto *closure : *closures) {
                delete closure;
            }
            delete closures;
        }
        g_closureArrays.clear();
    }

} // namespace sky::py
