//
// Created by blues on 2024/6/2.
//

#include <python/PythonEngine.h>

#include <core/environment/Environment.h>
#include <core/logger/Logger.h>
#include <framework/platform/PlatformBase.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <python/PythonApi.h>
#include <python/PythonBinding.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>
#include <vector>

#define PY_SSIZE_T_CLEAN
#include <Python.h>

#if defined(SKY_PLATFORM_WINDOWS)
extern "C" {
PyObject *PyInit_unicodedata(void);
PyObject *PyInit__decimal(void);
PyObject *PyInit__uuid(void);
PyObject *PyInit__zoneinfo(void);
PyObject *PyInit__elementtree(void);
PyObject *PyInit_pyexpat(void);
PyObject *PyInit__bz2(void);
PyObject *PyInit__lzma(void);
PyObject *PyInit__socket(void);
PyObject *PyInit_select(void);
PyObject *PyInit__overlapped(void);
PyObject *PyInit__queue(void);
#if defined(SKY_PYTHON_SSL)
PyObject *PyInit__ssl(void);
PyObject *PyInit__hashlib(void);
#endif
}
#endif

static const char *TAG = "PythonEngine";

namespace sky::py {
namespace {

    class ScopedGil {
    public:
        ScopedGil() : state(PyGILState_Ensure())
        {
        }
        ~ScopedGil()
        {
            PyGILState_Release(state);
        }

        ScopedGil(const ScopedGil &)            = delete;
        ScopedGil &operator=(const ScopedGil &) = delete;

    private:
        PyGILState_STATE state;
    };

    void RegisterBuiltinModules()
    {
#if defined(SKY_PLATFORM_WINDOWS)
        static bool registered = false;
        if (registered) {
            return;
        }
        registered = true;

        PyImport_AppendInittab("unicodedata", PyInit_unicodedata);
        PyImport_AppendInittab("_decimal", PyInit__decimal);
        PyImport_AppendInittab("_uuid", PyInit__uuid);
        PyImport_AppendInittab("_zoneinfo", PyInit__zoneinfo);
        PyImport_AppendInittab("_elementtree", PyInit__elementtree);
        PyImport_AppendInittab("pyexpat", PyInit_pyexpat);
        PyImport_AppendInittab("_bz2", PyInit__bz2);
        PyImport_AppendInittab("_lzma", PyInit__lzma);
        PyImport_AppendInittab("_socket", PyInit__socket);
        PyImport_AppendInittab("select", PyInit_select);
        PyImport_AppendInittab("_overlapped", PyInit__overlapped);
        PyImport_AppendInittab("_queue", PyInit__queue);
#if defined(SKY_PYTHON_SSL)
        PyImport_AppendInittab("_ssl", PyInit__ssl);
        PyImport_AppendInittab("_hashlib", PyInit__hashlib);
#endif
#endif
    }

    bool HasStdLib(const std::string &home)
    {
        if (home.empty()) {
            return false;
        }

        std::error_code             ec;
        const std::filesystem::path root(home);
#if defined(SKY_PLATFORM_WINDOWS)
        return std::filesystem::is_directory(root / "Lib", ec);
#else
        const auto libDir = root / "lib";
        if (!std::filesystem::is_directory(libDir, ec)) {
            return false;
        }
        for (const auto &entry : std::filesystem::directory_iterator(libDir, ec)) {
            if (entry.path().filename().string().rfind("python3.", 0) == 0) {
                return true;
            }
        }
        return false;
#endif
    }

    script::ScriptDiagnostic CapturePythonError(const char              *context,
                                                std::string_view         fallbackSource,
                                                script::ScriptErrorCode  defaultCode)
    {
        if (PyErr_Occurred() == nullptr) {
            LOG_E(TAG, "%s failed", context);
            return script::ScriptDiagnostic::Error(defaultCode, std::string(context) + " failed", fallbackSource);
        }

        PyObject *type      = nullptr;
        PyObject *value     = nullptr;
        PyObject *traceback = nullptr;
        PyErr_Fetch(&type, &value, &traceback);
        PyErr_NormalizeException(&type, &value, &traceback);

        script::ScriptErrorCode code = defaultCode;
        if (type != nullptr && PyErr_GivenExceptionMatches(type, PyExc_SyntaxError) != 0) {
            code = script::ScriptErrorCode::COMPILE_ERROR;
        }

        std::string sourceName(fallbackSource);
        uint32_t    line = 0;

        if (code == script::ScriptErrorCode::COMPILE_ERROR && value != nullptr) {
            PyObject *fileAttr = PyObject_GetAttrString(value, "filename");
            if (fileAttr != nullptr && PyUnicode_Check(fileAttr)) {
                const char *fn = PyUnicode_AsUTF8(fileAttr);
                if (fn != nullptr) {
                    sourceName = fn;
                }
            }
            Py_XDECREF(fileAttr);
            PyErr_Clear();

            PyObject *lineAttr = PyObject_GetAttrString(value, "lineno");
            if (lineAttr != nullptr && PyLong_Check(lineAttr)) {
                const long parsed = PyLong_AsLong(lineAttr);
                if (parsed > 0) {
                    line = static_cast<uint32_t>(parsed);
                }
            }
            Py_XDECREF(lineAttr);
            PyErr_Clear();
        } else if (traceback != nullptr) {
            // Walk to the deepest traceback frame for the failure location.
            PyObject *cursor = traceback;
            Py_INCREF(cursor);
            while (cursor != nullptr) {
                PyObject *next = PyObject_GetAttrString(cursor, "tb_next");
                if (next == nullptr || next == Py_None) {
                    Py_XDECREF(next);
                    break;
                }
                Py_DECREF(cursor);
                cursor = next;
            }
            PyErr_Clear();
            if (cursor != nullptr) {
                PyObject *lineAttr = PyObject_GetAttrString(cursor, "tb_lineno");
                if (lineAttr != nullptr && PyLong_Check(lineAttr)) {
                    const long parsed = PyLong_AsLong(lineAttr);
                    if (parsed > 0) {
                        line = static_cast<uint32_t>(parsed);
                    }
                }
                Py_XDECREF(lineAttr);

                PyObject *frameAttr = PyObject_GetAttrString(cursor, "tb_frame");
                if (frameAttr != nullptr) {
                    PyObject *codeAttr = PyObject_GetAttrString(frameAttr, "f_code");
                    if (codeAttr != nullptr) {
                        PyObject *fileAttr = PyObject_GetAttrString(codeAttr, "co_filename");
                        if (fileAttr != nullptr && PyUnicode_Check(fileAttr)) {
                            const char *fn = PyUnicode_AsUTF8(fileAttr);
                            if (fn != nullptr) {
                                sourceName = fn;
                            }
                        }
                        Py_XDECREF(fileAttr);
                    }
                    Py_XDECREF(codeAttr);
                }
                Py_XDECREF(frameAttr);
                Py_DECREF(cursor);
            }
            PyErr_Clear();
        }

        PyObject   *valueStr = value != nullptr ? PyObject_Str(value) : nullptr;
        const char *message  = valueStr != nullptr ? PyUnicode_AsUTF8(valueStr) : nullptr;
        std::string msgText  = message != nullptr ? message : "<unknown>";

        std::string formattedTrace;
        PyObject   *tbMod = PyImport_ImportModule("traceback");
        if (tbMod != nullptr) {
            PyObject *fmtFn = PyObject_GetAttrString(tbMod, "format_exception");
            if (fmtFn != nullptr) {
                PyObject *tbArg = traceback != nullptr ? traceback : Py_None;
                PyObject *lines = PyObject_CallFunctionObjArgs(fmtFn, type, value, tbArg, nullptr);
                if (lines != nullptr && PyList_Check(lines)) {
                    const Py_ssize_t count = PyList_Size(lines);
                    for (Py_ssize_t i = 0; i < count; ++i) {
                        PyObject *item = PyList_GetItem(lines, i);
                        if (item != nullptr && PyUnicode_Check(item)) {
                            const char *piece = PyUnicode_AsUTF8(item);
                            if (piece != nullptr) {
                                formattedTrace.append(piece);
                            }
                        }
                    }
                }
                Py_XDECREF(lines);
            }
            Py_XDECREF(fmtFn);
            Py_DECREF(tbMod);
        }
        PyErr_Clear();

        if (!formattedTrace.empty()) {
            LOG_E(TAG, "%s failed: %s\n%s", context, msgText.c_str(), formattedTrace.c_str());
        } else {
            LOG_E(TAG, "%s failed: %s", context, msgText.c_str());
        }

        Py_XDECREF(valueStr);
        Py_XDECREF(type);
        Py_XDECREF(value);
        Py_XDECREF(traceback);

        return script::ScriptDiagnostic::Error(code, msgText, sourceName, line, formattedTrace);
    }

    std::string GetEnvVar(const char *name)
    {
        if (name == nullptr) {
            return {};
        }
#if defined(_MSC_VER)
        char  *raw = nullptr;
        size_t len = 0;
        if (_dupenv_s(&raw, &len, name) != 0 || raw == nullptr) {
            return {};
        }
        std::string result(raw);
        std::free(raw);
        return result;
#else
        const char *raw = std::getenv(name);
        return raw != nullptr ? std::string(raw) : std::string();
#endif
    }

    bool ReadUtf8File(std::string_view path, std::string &outContent)
    {
        const std::u8string         u8(reinterpret_cast<const char8_t *>(path.data()), path.size());
        const std::filesystem::path fsPath(u8);
        std::error_code             ec;
        if (!std::filesystem::is_regular_file(fsPath, ec)) {
            return false;
        }
        std::ifstream file(fsPath, std::ios::binary);
        if (!file.is_open()) {
            return false;
        }
        std::ostringstream buffer;
        buffer << file.rdbuf();
        outContent = buffer.str();
        // Strip UTF-8 BOM if present so CPython compiles scripts saved by Windows editors cleanly.
        if (outContent.size() >= 3 &&
            static_cast<unsigned char>(outContent[0]) == 0xEF &&
            static_cast<unsigned char>(outContent[1]) == 0xBB &&
            static_cast<unsigned char>(outContent[2]) == 0xBF) {
            outContent.erase(0, 3);
        }
        return true;
    }

#if defined(SKY_PYTHON_SSL)
    void SetProcessEnv(const char *name, const std::string &value)
    {
#if defined(SKY_PLATFORM_WINDOWS)
        _putenv_s(name, value.c_str());
#else
        setenv(name, value.c_str(), 0);
#endif
    }

    void ConfigureSslCertificate(const std::string &home)
    {
        if (!GetEnvVar("SSL_CERT_FILE").empty()) {
            return;
        }

        std::vector<std::filesystem::path> candidates;
        if (const std::string overrideCert = GetEnvVar("SKY_PYTHON_SSL_CERT"); !overrideCert.empty()) {
            candidates.emplace_back(overrideCert);
        }
        if (!home.empty()) {
            const std::filesystem::path root(home);
            candidates.push_back(root / "ssl" / "cert.pem");
            candidates.push_back(root / ".." / "openssl" / "ssl" / "cert.pem");
        }

        for (const auto &candidate : candidates) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(candidate, ec)) {
                SetProcessEnv("SSL_CERT_FILE", candidate.string());
                LOG_I(TAG, "ssl ca bundle: %s", candidate.string().c_str());
                return;
            }
        }
        LOG_W(TAG, "ssl ca bundle not found; set SKY_PYTHON_SSL_CERT or SSL_CERT_FILE");
    }
#endif

} // namespace

    void PythonAttachEnvironment(void *environment)
    {
        Environment::Attach(static_cast<Environment *>(environment));
    }

    void PythonDetachEnvironment()
    {
        Environment::Detach();
    }

    bool PythonInit()
    {
        return PythonEngine::Get()->Init();
    }

    void PythonShutdown()
    {
        PythonEngine::Get()->Shutdown();
    }

    bool PythonRunString(const char *source)
    {
        return source != nullptr && PythonEngine::Get()->RunString(source);
    }

    bool PythonRunFile(const char *path)
    {
        return path != nullptr && PythonEngine::Get()->RunFile(std::string_view(path)).Ok();
    }

    PythonEngine::PythonEngine()
    {
        desc.languageId     = "python";
        desc.displayName    = "CPython";
        desc.executionModel = script::ScriptExecutionModel::INTERPRETED;
        desc.capabilities   = script::ScriptCapabilities::EVAL_STRING | script::ScriptCapabilities::RUN_FILE |
                              script::ScriptCapabilities::LOAD_MODULE | script::ScriptCapabilities::REFLECTION_BRIDGE;
        desc.fileExtensions = {".py"};
    }

    const script::ScriptBackendDesc &PythonEngine::GetDesc() const
    {
        return desc;
    }

    std::string PythonEngine::ResolveHome(std::string_view configHome)
    {
        std::vector<std::string> candidates;
        if (!configHome.empty()) {
            candidates.emplace_back(configHome);
        }

        for (const char *name : {"SKY_PYTHON_HOME", "PYTHONHOME"}) {
            if (const std::string value = GetEnvVar(name); !value.empty()) {
                candidates.push_back(value);
            }
        }

        if (auto *platform = Platform::Get(); platform != nullptr && platform->GetImpl() != nullptr) {
            for (const std::string &base : {platform->GetInternalPath(), platform->GetBundlePath()}) {
                if (base.empty()) {
                    continue;
                }
                const std::filesystem::path root(base);
                candidates.push_back((root / "cpython").string());
                candidates.push_back((root / ".." / "cpython").string());
            }
        }

        for (const auto &candidate : candidates) {
            if (HasStdLib(candidate)) {
                return candidate;
            }
        }
        return {};
    }

    script::ScriptDiagnostic PythonEngine::Init(const script::ScriptRuntimeConfig &config)
    {
        if (isInited.load(std::memory_order_acquire)) {
            return script::ScriptDiagnostic::Success();
        }

        if (!Environment::IsAttached()) {
            LOG_E(TAG, "environment is not attached; attach the host Environment before PythonInit");
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "host Environment is not attached");
        }

        const std::string home = ResolveHome(config.runtimeHome);
        if (home.empty()) {
            LOG_W(TAG, "python home not found; using interpreter defaults");
        } else {
            LOG_I(TAG, "python home: %s", home.c_str());
        }

#if defined(SKY_PYTHON_SSL)
        ConfigureSslCertificate(home);
#endif

        PyConfig pyConfig;
        PyConfig_InitPythonConfig(&pyConfig);
        pyConfig.install_signal_handlers = 0;
        pyConfig.site_import             = 0;

        RegisterBuiltinModules();

        // Android ships the standard library as a zip (SKY_PYTHON_ZIP); add it to the module search path.
        if (const std::string zipEnv = GetEnvVar("SKY_PYTHON_ZIP"); !zipEnv.empty()) {
            wchar_t *zipPath = Py_DecodeLocale(zipEnv.c_str(), nullptr);
            if (zipPath != nullptr) {
                const PyStatus zipStatus = PyWideStringList_Append(&pyConfig.module_search_paths, zipPath);
                PyMem_RawFree(zipPath);
                if (PyStatus_Exception(zipStatus) != 0) {
                    const std::string err = zipStatus.err_msg != nullptr ? zipStatus.err_msg : "set python zip path failed";
                    LOG_E(TAG, "set python zip path failed: %s", err.c_str());
                    PyConfig_Clear(&pyConfig);
                    return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INTERNAL_ERROR, err);
                }
                pyConfig.module_search_paths_set = 1;
            }
        }

        if (!home.empty()) {
            const PyStatus homeStatus = PyConfig_SetBytesString(&pyConfig, &pyConfig.home, home.c_str());
            if (PyStatus_Exception(homeStatus) != 0) {
                const std::string err = homeStatus.err_msg != nullptr ? homeStatus.err_msg : "set python home failed";
                LOG_E(TAG, "set python home failed: %s", err.c_str());
                PyConfig_Clear(&pyConfig);
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INTERNAL_ERROR, err);
            }
        }

        const PyStatus status = Py_InitializeFromConfig(&pyConfig);
        PyConfig_Clear(&pyConfig);
        if (PyStatus_Exception(status) != 0) {
            const std::string err = status.err_msg != nullptr ? status.err_msg : "Py_InitializeFromConfig failed";
            LOG_E(TAG, "Python init failed: %s", err.c_str());
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INTERNAL_ERROR, err);
        }

        const bool initialized = (Py_IsInitialized() != 0);
        if (!initialized) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INTERNAL_ERROR, "Python failed to initialize");
        }

        if (!config.searchPaths.empty()) {
            PyObject *sysPath = PySys_GetObject("path");
            if (sysPath != nullptr && PyList_Check(sysPath)) {
                for (const auto &dir : config.searchPaths) {
                    PyObject *item = PyUnicode_FromStringAndSize(dir.data(), static_cast<Py_ssize_t>(dir.size()));
                    if (item != nullptr) {
                        if (PyList_Append(sysPath, item) != 0) {
                            PyErr_Clear();
                        }
                        Py_DECREF(item);
                    } else {
                        PyErr_Clear();
                    }
                }
            }
        }

        if (!InitializeReflectionBindings()) {
            LOG_E(TAG, "reflection bindings failed to initialize");
            DetachReflectionBindings();
            (void)Py_FinalizeEx();
            isInited.store(false, std::memory_order_release);
            ReleaseReflectionBindingStorage();
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INTERNAL_ERROR,
                                                   "reflection bindings failed to initialize");
        }

        // Release main-thread GIL so worker threads calling PyGILState_Ensure never deadlock.
        savedThreadState = PyEval_SaveThread();
        sessionGeneration.fetch_add(1, std::memory_order_acq_rel);
        isInited.store(true, std::memory_order_release);
        return script::ScriptDiagnostic::Success();
    }

    bool PythonEngine::Init()
    {
        return Init(script::ScriptRuntimeConfig{}).Ok();
    }

    void PythonEngine::Shutdown()
    {
        if (!isInited.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        sessionGeneration.fetch_add(1, std::memory_order_acq_rel);

        if (savedThreadState != nullptr) {
            PyEval_RestoreThread(savedThreadState);
            savedThreadState = nullptr;
        }

        DetachReflectionBindings();
        (void)Py_FinalizeEx();
        ReleaseReflectionBindingStorage();
    }

    script::ScriptDiagnostic PythonEngine::EvalString(std::string_view source, std::string_view sourceName)
    {
        if (!isInited.load(std::memory_order_acquire)) {
            LOG_E(TAG, "interpreter is not initialized");
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "interpreter is not initialized", sourceName);
        }

        const std::string sourceOwned(source);
        const std::string nameOwned(sourceName.empty() ? "<string>" : sourceName);

        ScopedGil gil;
        PyObject *main    = PyImport_AddModule("__main__");
        PyObject *globals = main != nullptr ? PyModule_GetDict(main) : nullptr;
        if (globals == nullptr) {
            return CapturePythonError("eval string", nameOwned, script::ScriptErrorCode::RUNTIME_ERROR);
        }

        PyObject *code = Py_CompileStringExFlags(sourceOwned.c_str(), nameOwned.c_str(), Py_file_input, nullptr, -1);
        if (code == nullptr) {
            return CapturePythonError("compile string", nameOwned, script::ScriptErrorCode::COMPILE_ERROR);
        }

        PyObject *result = PyEval_EvalCode(code, globals, globals);
        Py_DECREF(code);
        if (result == nullptr) {
            return CapturePythonError("eval string", nameOwned, script::ScriptErrorCode::RUNTIME_ERROR);
        }
        Py_DECREF(result);
        return script::ScriptDiagnostic::Success();
    }

    script::ScriptDiagnostic PythonEngine::RunFile(std::string_view path)
    {
        if (!isInited.load(std::memory_order_acquire)) {
            LOG_E(TAG, "interpreter is not initialized");
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "interpreter is not initialized", path);
        }

        std::string content;
        if (!ReadUtf8File(path, content)) {
            const std::string pathOwned(path);
            LOG_E(TAG, "cannot open script: %s", pathOwned.c_str());
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::IO_ERROR,
                                                   "cannot open script: " + pathOwned, path);
        }
        return EvalString(content, path);
    }

    script::ScriptDiagnostic PythonEngine::LoadModule(std::string_view moduleName)
    {
        if (!isInited.load(std::memory_order_acquire)) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "interpreter is not initialized");
        }
        if (moduleName.empty()) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INVALID_ARGUMENT, "module name is empty");
        }

        const std::string nameOwned(moduleName);
        ScopedGil         gil;
        PyObject         *mod = PyImport_ImportModule(nameOwned.c_str());
        if (mod == nullptr) {
            return CapturePythonError("load module", nameOwned, script::ScriptErrorCode::RUNTIME_ERROR);
        }
        Py_DECREF(mod);
        return script::ScriptDiagnostic::Success();
    }

    script::ScriptDiagnostic PythonEngine::InvokeGlobal(std::string_view     entryPoint,
                                                        std::span<const Any> args,
                                                        Any                 *outResult)
    {
        if (!isInited.load(std::memory_order_acquire)) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "interpreter is not initialized");
        }
        if (entryPoint.empty()) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INVALID_ARGUMENT, "entryPoint is empty");
        }

        ScopedGil gil;
        PyObject *targetMod = nullptr;
        std::string funcName;
        const size_t dotPos = entryPoint.rfind('.');
        if (dotPos != std::string_view::npos) {
            const std::string modName(entryPoint.substr(0, dotPos));
            funcName  = std::string(entryPoint.substr(dotPos + 1));
            targetMod = PyImport_ImportModule(modName.c_str());
            if (targetMod == nullptr) {
                return CapturePythonError("invoke import", modName, script::ScriptErrorCode::RUNTIME_ERROR);
            }
        } else {
            funcName  = std::string(entryPoint);
            targetMod = PyImport_AddModule("__main__");
            Py_XINCREF(targetMod);
        }

        if (targetMod == nullptr) {
            return CapturePythonError("invoke module", entryPoint, script::ScriptErrorCode::RUNTIME_ERROR);
        }

        PyObject *callable = PyObject_GetAttrString(targetMod, funcName.c_str());
        Py_DECREF(targetMod);
        if (callable == nullptr) {
            return CapturePythonError("invoke lookup", entryPoint, script::ScriptErrorCode::FUNCTION_NOT_FOUND);
        }

        PyObject *pyArgs = PyTuple_New(static_cast<Py_ssize_t>(args.size()));
        if (pyArgs == nullptr) {
            Py_DECREF(callable);
            return CapturePythonError("invoke args", entryPoint, script::ScriptErrorCode::INTERNAL_ERROR);
        }
        for (size_t i = 0; i < args.size(); ++i) {
            PyObject *converted = AnyToPython(args[i]);
            if (converted == nullptr) {
                Py_DECREF(pyArgs);
                Py_DECREF(callable);
                return CapturePythonError("invoke arg convert", entryPoint, script::ScriptErrorCode::TYPE_MISMATCH);
            }
            PyTuple_SetItem(pyArgs, static_cast<Py_ssize_t>(i), converted);
        }

        PyObject *ret = PyObject_CallObject(callable, pyArgs);
        Py_DECREF(pyArgs);
        Py_DECREF(callable);
        if (ret == nullptr) {
            return CapturePythonError("invoke call", entryPoint, script::ScriptErrorCode::RUNTIME_ERROR);
        }

        if (outResult != nullptr && ret != Py_None) {
            if (outResult->Info() != nullptr) {
                Any converted;
                if (!PythonToAny(ret, outResult->Info(), converted)) {
                    Py_DECREF(ret);
                    return CapturePythonError("invoke return convert", entryPoint, script::ScriptErrorCode::TYPE_MISMATCH);
                }
                *outResult = std::move(converted);
            } else if (!PythonToInferredAny(ret, *outResult)) {
                Py_DECREF(ret);
                return CapturePythonError("invoke return infer", entryPoint, script::ScriptErrorCode::TYPE_MISMATCH);
            }
        }

        Py_DECREF(ret);
        return script::ScriptDiagnostic::Success();
    }

    script::ScriptDiagnostic PythonEngine::SetGlobal(std::string_view name, const script::ScriptObject &value)
    {
        if (!isInited.load(std::memory_order_acquire)) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "interpreter is not initialized");
        }
        if (name.empty()) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INVALID_ARGUMENT, "global name is empty");
        }

        const std::string nameOwned(name);
        ScopedGil         gil;
        PyObject         *main    = PyImport_AddModule("__main__");
        PyObject         *globals = main != nullptr ? PyModule_GetDict(main) : nullptr;
        if (globals == nullptr) {
            return CapturePythonError("set global", nameOwned, script::ScriptErrorCode::RUNTIME_ERROR);
        }

        PyObject *pyValue = ScriptObjectToPython(value);
        if (pyValue == nullptr) {
            return CapturePythonError("set global convert", nameOwned, script::ScriptErrorCode::TYPE_MISMATCH);
        }
        const int rc = PyDict_SetItemString(globals, nameOwned.c_str(), pyValue);
        Py_DECREF(pyValue);
        if (rc != 0) {
            return CapturePythonError("set global store", nameOwned, script::ScriptErrorCode::RUNTIME_ERROR);
        }
        return script::ScriptDiagnostic::Success();
    }

    script::ScriptDiagnostic PythonEngine::GetGlobal(std::string_view name, Any &outValue)
    {
        if (!isInited.load(std::memory_order_acquire)) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "interpreter is not initialized");
        }
        if (name.empty()) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INVALID_ARGUMENT, "global name is empty");
        }

        const std::string nameOwned(name);
        ScopedGil         gil;
        PyObject         *main    = PyImport_AddModule("__main__");
        PyObject         *globals = main != nullptr ? PyModule_GetDict(main) : nullptr;
        if (globals == nullptr) {
            return CapturePythonError("get global", nameOwned, script::ScriptErrorCode::RUNTIME_ERROR);
        }

        PyObject *borrowedItem = PyDict_GetItemString(globals, nameOwned.c_str());
        if (borrowedItem == nullptr) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::MEMBER_NOT_FOUND,
                                                   "global '" + nameOwned + "' not found");
        }
        // Hold a strong reference so Python conversion hooks cannot free the dict entry mid-call.
        Py_INCREF(borrowedItem);
        struct RefGuard {
            PyObject *ptr;
            ~RefGuard() { Py_DECREF(ptr); }
        } itemGuard{borrowedItem};

        if (borrowedItem == Py_None) {
            outValue = Any();
            return script::ScriptDiagnostic::Success();
        }
        if (outValue.Info() != nullptr) {
            Any converted;
            if (!PythonToAny(borrowedItem, outValue.Info(), converted)) {
                return CapturePythonError("get global convert", nameOwned, script::ScriptErrorCode::TYPE_MISMATCH);
            }
            outValue = std::move(converted);
            return script::ScriptDiagnostic::Success();
        }
        if (!PythonToInferredAny(borrowedItem, outValue)) {
            return CapturePythonError("get global infer", nameOwned, script::ScriptErrorCode::TYPE_MISMATCH);
        }
        return script::ScriptDiagnostic::Success();
    }

    class PythonScriptInstance final : public script::IScriptInstance {
    public:
        PythonScriptInstance(PythonEngine *inEngine, uint64_t inGeneration, PyObject *inInstance, std::string inClassName)
            : engine(inEngine), generation(inGeneration), instance(inInstance), className(std::move(inClassName))
        {
        }

        ~PythonScriptInstance() override
        {
            OnDestroy();
        }

        std::string_view GetLanguageId() const override
        {
            return "python";
        }

        bool IsValid() const override
        {
            return IsSessionAlive() && instance != nullptr && !destroyed;
        }

        script::ScriptDiagnostic OnCreate(World *, Actor *actor) override
        {
            if (!IsValid()) {
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                       "python script instance is not valid");
            }
            ScopedGil gil;
            if (actor != nullptr) {
                const std::string uuidStr = actor->GetUuid().ToString();
                PyObject         *pyUuid  = PyUnicode_FromStringAndSize(uuidStr.data(), static_cast<Py_ssize_t>(uuidStr.size()));
                if (pyUuid != nullptr) {
                    PyObject_SetAttrString(instance, "actor_uuid", pyUuid);
                    Py_DECREF(pyUuid);
                }
                const auto &actorName = actor->GetName();
                PyObject   *pyName    = PyUnicode_FromStringAndSize(actorName.data(), static_cast<Py_ssize_t>(actorName.size()));
                if (pyName != nullptr) {
                    PyObject_SetAttrString(instance, "actor_name", pyName);
                    Py_DECREF(pyName);
                }
                if (auto *trans = actor->GetComponent<TransformComponent>(); trans != nullptr) {
                    PyObject *pyTrans = ScriptObjectToPython(script::ScriptObject::Borrow(*trans));
                    if (pyTrans != nullptr) {
                        PyObject_SetAttrString(instance, "transform", pyTrans);
                        Py_DECREF(pyTrans);
                    }
                }
                // Tolerate classes with __slots__ that omit optional host attributes.
                PyErr_Clear();
            }
            return InvokeOptionalNoArgs("on_create");
        }

        script::ScriptDiagnostic OnStart() override
        {
            if (!IsValid()) {
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                       "python script instance is not valid");
            }
            ScopedGil gil;
            return InvokeOptionalNoArgs("on_start");
        }

        script::ScriptDiagnostic OnTick(float deltaTime) override
        {
            if (!IsValid()) {
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                       "python script instance is not valid");
            }
            ScopedGil gil;
            PyObject *method = PyObject_GetAttrString(instance, "on_tick");
            if (method == nullptr) {
                if (PyErr_ExceptionMatches(PyExc_AttributeError) != 0) {
                    PyErr_Clear();
                    return script::ScriptDiagnostic::Success();
                }
                return CapturePythonError("python on_tick lookup", className, script::ScriptErrorCode::RUNTIME_ERROR);
            }
            PyObject *pyDt = PyFloat_FromDouble(static_cast<double>(deltaTime));
            if (pyDt == nullptr) {
                Py_DECREF(method);
                return CapturePythonError("python on_tick arg", className, script::ScriptErrorCode::INTERNAL_ERROR);
            }
            PyObject *ret = PyObject_CallOneArg(method, pyDt);
            Py_DECREF(pyDt);
            Py_DECREF(method);
            if (ret == nullptr) {
                return CapturePythonError("python on_tick", className, script::ScriptErrorCode::RUNTIME_ERROR);
            }
            Py_DECREF(ret);
            return script::ScriptDiagnostic::Success();
        }

        void OnDestroy() override
        {
            if (destroyed) {
                return;
            }
            destroyed = true;
            if (instance == nullptr) {
                return;
            }
            if (!IsSessionAlive()) {
                // Interpreter was already finalized; do not call CPython C-API on stale PyObject pointers.
                instance = nullptr;
                return;
            }
            ScopedGil gil;
            (void)InvokeOptionalNoArgs("on_destroy");
            // Clear borrowed engine component references before releasing the Python instance.
            if (PyObject_HasAttrString(instance, "transform") != 0) {
                PyObject_SetAttrString(instance, "transform", Py_None);
            }
            PyErr_Clear();
            Py_CLEAR(instance);
        }

        script::ScriptDiagnostic SetProperty(std::string_view name, const Any &value) override
        {
            if (!IsValid()) {
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                       "python script instance is not valid");
            }
            if (name.empty()) {
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INVALID_ARGUMENT, "property name is empty");
            }
            const std::string nameOwned(name);
            ScopedGil         gil;
            PyObject         *pyVal = AnyToPython(value);
            if (pyVal == nullptr) {
                return CapturePythonError("python set property convert", className, script::ScriptErrorCode::TYPE_MISMATCH);
            }
            const int rc = PyObject_SetAttrString(instance, nameOwned.c_str(), pyVal);
            Py_DECREF(pyVal);
            if (rc != 0) {
                return CapturePythonError("python set property", className, script::ScriptErrorCode::RUNTIME_ERROR);
            }
            return script::ScriptDiagnostic::Success();
        }

        script::ScriptDiagnostic GetProperty(std::string_view name, Any &outValue) const override
        {
            if (!IsValid()) {
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                       "python script instance is not valid");
            }
            if (name.empty()) {
                return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INVALID_ARGUMENT, "property name is empty");
            }
            const std::string nameOwned(name);
            ScopedGil         gil;
            PyObject         *attr = PyObject_GetAttrString(instance, nameOwned.c_str());
            if (attr == nullptr) {
                return CapturePythonError("python get property", className, script::ScriptErrorCode::MEMBER_NOT_FOUND);
            }
            if (attr == Py_None) {
                Py_DECREF(attr);
                outValue = Any();
                return script::ScriptDiagnostic::Success();
            }
            if (outValue.Info() != nullptr) {
                Any converted;
                if (!PythonToAny(attr, outValue.Info(), converted)) {
                    Py_DECREF(attr);
                    return CapturePythonError("python get property convert", className, script::ScriptErrorCode::TYPE_MISMATCH);
                }
                Py_DECREF(attr);
                outValue = std::move(converted);
                return script::ScriptDiagnostic::Success();
            }
            if (!PythonToInferredAny(attr, outValue)) {
                Py_DECREF(attr);
                return CapturePythonError("python get property infer", className, script::ScriptErrorCode::TYPE_MISMATCH);
            }
            Py_DECREF(attr);
            return script::ScriptDiagnostic::Success();
        }

    private:
        bool IsSessionAlive() const
        {
            return engine != nullptr && engine->IsInited() && engine->GetSessionGeneration() == generation;
        }

        script::ScriptDiagnostic InvokeOptionalNoArgs(const char *methodName)
        {
            PyObject *method = PyObject_GetAttrString(instance, methodName);
            if (method == nullptr) {
                if (PyErr_ExceptionMatches(PyExc_AttributeError) != 0) {
                    PyErr_Clear();
                    return script::ScriptDiagnostic::Success();
                }
                return CapturePythonError(methodName, className, script::ScriptErrorCode::RUNTIME_ERROR);
            }
            PyObject *ret = PyObject_CallNoArgs(method);
            Py_DECREF(method);
            if (ret == nullptr) {
                return CapturePythonError(methodName, className, script::ScriptErrorCode::RUNTIME_ERROR);
            }
            Py_DECREF(ret);
            return script::ScriptDiagnostic::Success();
        }

        PythonEngine *engine     = nullptr;
        uint64_t      generation = 0;
        PyObject     *instance   = nullptr;
        std::string   className;
        bool          destroyed  = false;
    };

    script::ScriptDiagnostic PythonEngine::CreateInstance(const script::ScriptInstanceDesc         &desc,
                                                          std::unique_ptr<script::IScriptInstance> &outInstance)
    {
        if (!isInited.load(std::memory_order_acquire)) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::NOT_INITIALIZED,
                                                   "interpreter is not initialized");
        }
        if (desc.className.empty()) {
            return script::ScriptDiagnostic::Error(script::ScriptErrorCode::INVALID_ARGUMENT, "className is empty");
        }

        if (!desc.scriptPath.empty()) {
            const auto runDiag = RunFile(desc.scriptPath);
            if (!runDiag) {
                return runDiag;
            }
        }

        ScopedGil gil;
        PyObject *targetMod = nullptr;
        if (!desc.moduleName.empty()) {
            targetMod = PyImport_ImportModule(desc.moduleName.c_str());
            if (targetMod == nullptr) {
                return CapturePythonError("create instance import", desc.moduleName, script::ScriptErrorCode::RUNTIME_ERROR);
            }
        } else {
            targetMod = PyImport_AddModule("__main__");
            Py_XINCREF(targetMod);
        }

        if (targetMod == nullptr) {
            return CapturePythonError("create instance module", desc.className, script::ScriptErrorCode::RUNTIME_ERROR);
        }

        PyObject *cls = PyObject_GetAttrString(targetMod, desc.className.c_str());
        Py_DECREF(targetMod);
        if (cls == nullptr) {
            return CapturePythonError("create instance lookup", desc.className, script::ScriptErrorCode::TYPE_NOT_FOUND);
        }

        PyObject *created = PyObject_CallNoArgs(cls);
        Py_DECREF(cls);
        if (created == nullptr) {
            return CapturePythonError("create instance call", desc.className, script::ScriptErrorCode::RUNTIME_ERROR);
        }

        outInstance = std::make_unique<PythonScriptInstance>(
            this, sessionGeneration.load(std::memory_order_acquire), created, desc.className);
        return script::ScriptDiagnostic::Success();
    }

    void PythonEngine::CollectGarbage()
    {
        if (!isInited.load(std::memory_order_acquire)) {
            return;
        }
        ScopedGil gil;
        PyObject *gcMod = PyImport_ImportModule("gc");
        if (gcMod != nullptr) {
            PyObject *res = PyObject_CallMethod(gcMod, "collect", nullptr);
            Py_XDECREF(res);
            Py_DECREF(gcMod);
        }
        PyErr_Clear();
    }

    bool PythonEngine::RunString(std::string_view source)
    {
        return EvalString(source).Ok();
    }

    const script::ScriptBackendDesc &PythonBackend::GetDesc() const
    {
        return PythonEngine::Get()->GetDesc();
    }

    script::IScriptRuntime *PythonBackend::GetDefaultRuntime()
    {
        return PythonEngine::Get();
    }

} // namespace sky::py
