#!/usr/bin/env python3
"""SkyEngine2 out-of-process thin MCP bridge (JSON-RPC 2.0 stdio <-> local IPC).

Connects an MCP client (e.g. Claude Code, Cursor, IDE agents) to a running
SkyEngine2 host (SandboxEditor or headless tool) over an authenticated
local-only Named Pipe (Windows) or Unix Domain Socket (POSIX), discovered via
`<project>/.sky/mcp-endpoint.json`.

Zero third-party Python dependencies (pure stdlib Python 3.10+).
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import pathlib
import queue
import socket
import sys
import threading
import time
from typing import Any, Callable, Optional

MCP_PROTOCOL_VERSION = "2024-11-05"
BRIDGE_NAME = "sky-engine-mcp"
BRIDGE_VERSION = "0.1.0"

JSONRPC_PARSE_ERROR = -32700
JSONRPC_INVALID_REQUEST = -32600
JSONRPC_METHOD_NOT_FOUND = -32601
JSONRPC_INVALID_PARAMS = -32602
JSONRPC_INTERNAL_ERROR = -32603
JSONRPC_HOST_OFFLINE = -32001


def is_pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if os.name == "nt":
        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        STILL_ACTIVE = 259
        kernel32 = ctypes.windll.kernel32
        handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
        if not handle:
            return False
        try:
            exit_code = ctypes.c_ulong(0)
            if kernel32.GetExitCodeProcess(handle, ctypes.byref(exit_code)) == 0:
                return False
            return exit_code.value == STILL_ACTIVE
        finally:
            kernel32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
        return True
    except PermissionError:
        return True
    except OSError:
        return False


class _Win32Overlapped(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_size_t),
        ("InternalHigh", ctypes.c_size_t),
        ("Offset", ctypes.c_uint32),
        ("OffsetHigh", ctypes.c_uint32),
        ("hEvent", ctypes.c_void_p),
    ]


class IpcConnection:
    """Line-delimited JSON transport over Win32 Named Pipe (overlapped) or POSIX AF_UNIX."""

    def __init__(self, transport: str, endpoint: str) -> None:
        self.transport = transport
        self.endpoint = endpoint
        self._sock: Optional[socket.socket] = None
        self._pipe_handle: Optional[int] = None
        self._read_evt: Optional[int] = None
        self._write_evt: Optional[int] = None
        self._stop_evt: Optional[int] = None
        self._read_buf = bytearray()
        self._write_lock = threading.Lock()
        self._closed = False

    def connect(self, timeout_sec: float = 2.0) -> None:
        deadline = time.monotonic() + timeout_sec
        if self.transport == "named_pipe" or os.name == "nt":
            self._connect_win32_pipe(deadline)
        else:
            self._connect_unix_socket(deadline)

    def _connect_win32_pipe(self, deadline: float) -> None:
        GENERIC_READ = 0x80000000
        GENERIC_WRITE = 0x40000000
        OPEN_EXISTING = 3
        FILE_FLAG_OVERLAPPED = 0x40000000
        INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
        ERROR_PIPE_BUSY = 231

        kernel32 = ctypes.windll.kernel32
        kernel32.CreateFileW.restype = ctypes.c_void_p
        kernel32.CreateFileW.argtypes = [
            ctypes.c_wchar_p,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_void_p,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_void_p,
        ]
        kernel32.WaitNamedPipeW.restype = ctypes.c_int
        kernel32.WaitNamedPipeW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32]
        kernel32.CreateEventW.restype = ctypes.c_void_p
        kernel32.CreateEventW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_wchar_p]

        while True:
            handle = kernel32.CreateFileW(
                self.endpoint,
                GENERIC_READ | GENERIC_WRITE,
                0,
                None,
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                None,
            )
            if handle is not None and handle != INVALID_HANDLE_VALUE:
                self._pipe_handle = int(handle)
                self._read_evt = int(kernel32.CreateEventW(None, 1, 0, None))
                self._write_evt = int(kernel32.CreateEventW(None, 1, 0, None))
                self._stop_evt = int(kernel32.CreateEventW(None, 1, 0, None))
                return
            err = kernel32.GetLastError()
            if time.monotonic() >= deadline:
                raise ConnectionError(f"failed to open named pipe {self.endpoint} (win32 error {err})")
            if err == ERROR_PIPE_BUSY:
                kernel32.WaitNamedPipeW(self.endpoint, 100)
            else:
                time.sleep(0.02)

    def _connect_unix_socket(self, deadline: float) -> None:
        while True:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                sock.connect(self.endpoint)
                self._sock = sock
                return
            except OSError as exc:
                sock.close()
                if time.monotonic() >= deadline:
                    raise ConnectionError(f"failed to connect unix socket {self.endpoint}: {exc}") from exc
                time.sleep(0.02)

    def _win32_wait_overlapped(self, handle: int, ov: _Win32Overlapped, evt: int, timeout_ms: int) -> int:
        WAIT_OBJECT_0 = 0
        kernel32 = ctypes.windll.kernel32
        kernel32.WaitForMultipleObjects.restype = ctypes.c_uint32
        kernel32.WaitForMultipleObjects.argtypes = [
            ctypes.c_uint32,
            ctypes.POINTER(ctypes.c_void_p),
            ctypes.c_int,
            ctypes.c_uint32,
        ]
        kernel32.GetOverlappedResult.restype = ctypes.c_int
        kernel32.GetOverlappedResult.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(_Win32Overlapped),
            ctypes.POINTER(ctypes.c_uint32),
            ctypes.c_int,
        ]
        kernel32.CancelIoEx.argtypes = [ctypes.c_void_p, ctypes.POINTER(_Win32Overlapped)]

        handles = (ctypes.c_void_p * 2)(ctypes.c_void_p(evt), ctypes.c_void_p(self._stop_evt))
        wait_res = kernel32.WaitForMultipleObjects(2, handles, 0, timeout_ms)
        if wait_res != WAIT_OBJECT_0:
            kernel32.CancelIoEx(ctypes.c_void_p(handle), ctypes.byref(ov))
            return 0
        transferred = ctypes.c_uint32(0)
        if kernel32.GetOverlappedResult(ctypes.c_void_p(handle), ctypes.byref(ov), ctypes.byref(transferred), 0) == 0:
            return 0
        return int(transferred.value)

    def send_json(self, obj: dict[str, Any]) -> None:
        payload = (json.dumps(obj, separators=(",", ":")) + "\n").encode("utf-8")
        with self._write_lock:
            if self._closed:
                raise ConnectionError("IPC connection closed")
            if self._pipe_handle is not None:
                ERROR_IO_PENDING = 997
                kernel32 = ctypes.windll.kernel32
                kernel32.ResetEvent.argtypes = [ctypes.c_void_p]
                kernel32.WriteFile.restype = ctypes.c_int
                kernel32.WriteFile.argtypes = [
                    ctypes.c_void_p,
                    ctypes.c_char_p,
                    ctypes.c_uint32,
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(_Win32Overlapped),
                ]
                view = memoryview(payload)
                offset = 0
                while offset < len(payload):
                    kernel32.ResetEvent(ctypes.c_void_p(self._write_evt))
                    ov = _Win32Overlapped()
                    ov.hEvent = ctypes.c_void_p(self._write_evt)
                    written = ctypes.c_uint32(0)
                    chunk = bytes(view[offset:])
                    ok = kernel32.WriteFile(
                        ctypes.c_void_p(self._pipe_handle),
                        chunk,
                        len(chunk),
                        ctypes.byref(written),
                        ctypes.byref(ov),
                    )
                    if ok == 0:
                        if kernel32.GetLastError() != ERROR_IO_PENDING:
                            raise ConnectionError("WriteFile to named pipe failed")
                        got_written = self._win32_wait_overlapped(self._pipe_handle, ov, self._write_evt, 5000)
                        if got_written == 0:
                            raise ConnectionError("Overlapped WriteFile to named pipe failed")
                        offset += got_written
                    else:
                        if written.value == 0:
                            raise ConnectionError("WriteFile wrote 0 bytes")
                        offset += written.value
            elif self._sock is not None:
                self._sock.sendall(payload)
            else:
                raise ConnectionError("IPC connection not open")

    def read_json(self) -> Optional[dict[str, Any]]:
        while True:
            nl = self._read_buf.find(b"\n")
            if nl != -1:
                raw = bytes(self._read_buf[:nl]).rstrip(b"\r")
                del self._read_buf[: nl + 1]
                if not raw:
                    continue
                return json.loads(raw.decode("utf-8"))

            if self._pipe_handle is not None:
                ERROR_IO_PENDING = 997
                INFINITE = 0xFFFFFFFF
                kernel32 = ctypes.windll.kernel32
                kernel32.ResetEvent.argtypes = [ctypes.c_void_p]
                kernel32.ReadFile.restype = ctypes.c_int
                kernel32.ReadFile.argtypes = [
                    ctypes.c_void_p,
                    ctypes.c_char_p,
                    ctypes.c_uint32,
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(_Win32Overlapped),
                ]
                kernel32.ResetEvent(ctypes.c_void_p(self._read_evt))
                ov = _Win32Overlapped()
                ov.hEvent = ctypes.c_void_p(self._read_evt)
                buf = ctypes.create_string_buffer(8192)
                got = ctypes.c_uint32(0)
                ok = kernel32.ReadFile(
                    ctypes.c_void_p(self._pipe_handle),
                    buf,
                    8192,
                    ctypes.byref(got),
                    ctypes.byref(ov),
                )
                if ok == 0:
                    if kernel32.GetLastError() != ERROR_IO_PENDING:
                        return None
                    got_bytes = self._win32_wait_overlapped(self._pipe_handle, ov, self._read_evt, INFINITE)
                    if got_bytes == 0:
                        return None
                    self._read_buf.extend(buf.raw[:got_bytes])
                else:
                    if got.value == 0:
                        return None
                    self._read_buf.extend(buf.raw[: got.value])
            elif self._sock is not None:
                chunk = self._sock.recv(8192)
                if not chunk:
                    return None
                self._read_buf.extend(chunk)
            else:
                return None

    def cancel(self) -> None:
        self._closed = True
        if os.name == "nt":
            kernel32 = ctypes.windll.kernel32
            kernel32.SetEvent.argtypes = [ctypes.c_void_p]
            kernel32.CancelIoEx.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
            if self._stop_evt is not None:
                try:
                    kernel32.SetEvent(ctypes.c_void_p(self._stop_evt))
                except OSError:
                    pass
            if self._pipe_handle is not None:
                try:
                    kernel32.CancelIoEx(ctypes.c_void_p(self._pipe_handle), None)
                except OSError:
                    pass
        if self._sock is not None:
            try:
                self._sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def close(self) -> None:
        self.cancel()
        if os.name == "nt":
            kernel32 = ctypes.windll.kernel32
            kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
            if self._pipe_handle is not None:
                try:
                    kernel32.CloseHandle(ctypes.c_void_p(self._pipe_handle))
                except OSError:
                    pass
                self._pipe_handle = None
            for attr in ("_read_evt", "_write_evt", "_stop_evt"):
                evt = getattr(self, attr)
                if evt is not None:
                    try:
                        kernel32.CloseHandle(ctypes.c_void_p(evt))
                    except OSError:
                        pass
                    setattr(self, attr, None)
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None


class EngineIpcSession:
    """Manages endpoint discovery, authentication, request/response correlation, and reconnect."""

    def __init__(
        self,
        endpoint_file: pathlib.Path,
        on_notification: Optional[Callable[[str, dict[str, Any]], None]] = None,
    ) -> None:
        self.endpoint_file = endpoint_file
        self.on_notification = on_notification
        self._lock = threading.Lock()
        self._conn: Optional[IpcConnection] = None
        self._reader_thread: Optional[threading.Thread] = None
        self._next_id = 1
        self._pending: dict[int, queue.Queue[Optional[dict[str, Any]]]] = {}
        self._endpoint_key: Optional[tuple[str, str, int]] = None

    def _load_endpoint(self) -> Optional[dict[str, Any]]:
        if not self.endpoint_file.is_file():
            return None
        try:
            data = json.loads(self.endpoint_file.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return None
        if not isinstance(data, dict):
            return None
        if data.get("protocolVersion") != 1:
            return None
        endpoint = data.get("endpoint")
        token = data.get("token")
        pid = data.get("pid", 0)
        if not isinstance(endpoint, str) or not isinstance(token, str):
            return None
        if isinstance(pid, int) and pid > 0 and not is_pid_alive(pid):
            return None
        return data

    def ensure_connected(self, timeout_sec: float = 2.0) -> None:
        ep = self._load_endpoint()
        if ep is None:
            self.disconnect()
            raise ConnectionError(f"SkyEngine MCP endpoint not available at {self.endpoint_file}")

        key = (str(ep["endpoint"]), str(ep["token"]), int(ep.get("pid", 0)))
        with self._lock:
            if self._conn is not None and self._endpoint_key == key:
                return

        self.disconnect()
        conn = IpcConnection(str(ep.get("transport", "named_pipe" if os.name == "nt" else "unix_socket")), str(ep["endpoint"]))
        conn.connect(timeout_sec=timeout_sec)

        # Authenticate synchronously before starting the background reader thread.
        hello_id = self._alloc_id()
        conn.send_json(
            {
                "id": hello_id,
                "type": "hello",
                "protocolVersion": 1,
                "token": str(ep["token"]),
                "clientName": BRIDGE_NAME,
            }
        )
        ack = conn.read_json()
        if not isinstance(ack, dict) or not ack.get("ok"):
            conn.close()
            err_msg = ack.get("error", {}).get("message", "handshake rejected") if isinstance(ack, dict) else "EOF"
            raise ConnectionError(f"SkyEngine MCP handshake failed: {err_msg}")

        with self._lock:
            self._conn = conn
            self._endpoint_key = key
            self._reader_thread = threading.Thread(target=self._reader_loop, args=(conn,), daemon=True)
            self._reader_thread.start()

    def disconnect(self) -> None:
        with self._lock:
            conn = self._conn
            reader = self._reader_thread
            self._conn = None
            self._reader_thread = None
            self._endpoint_key = None
            pending = list(self._pending.values())
            self._pending.clear()
        if conn is not None:
            # Signal cancellation and join reader thread before closing Win32 handles.
            conn.cancel()
        if reader is not None and reader is not threading.current_thread():
            reader.join(timeout=2.0)
        if conn is not None:
            conn.close()
        for q in pending:
            q.put(None)

    def request(self, msg_type: str, extra: Optional[dict[str, Any]] = None, timeout_sec: float = 30.0) -> dict[str, Any]:
        last_err: Optional[Exception] = None
        can_retry_after_send = msg_type != "tools/call"
        for attempt in range(2):
            sent = False
            try:
                self.ensure_connected(timeout_sec=2.0)
                req_id = self._alloc_id()
                payload: dict[str, Any] = {"id": req_id, "type": msg_type}
                if extra:
                    payload.update(extra)

                waiter: queue.Queue[Optional[dict[str, Any]]] = queue.Queue(maxsize=1)
                with self._lock:
                    conn = self._conn
                    if conn is None:
                        raise ConnectionError("IPC connection dropped")
                    self._pending[req_id] = waiter

                try:
                    conn.send_json(payload)
                    sent = True
                    resp = waiter.get(timeout=timeout_sec)
                finally:
                    with self._lock:
                        self._pending.pop(req_id, None)

                if resp is None:
                    self.disconnect()
                    raise ConnectionError("SkyEngine MCP host disconnected while handling request")
                return resp
            except (ConnectionError, OSError, queue.Empty) as exc:
                last_err = exc
                self.disconnect()
                if attempt == 0 and isinstance(exc, (ConnectionError, OSError)) and (not sent or can_retry_after_send):
                    continue
                break
        raise ConnectionError(str(last_err) if last_err else "SkyEngine MCP host offline")

    def _alloc_id(self) -> int:
        with self._lock:
            val = self._next_id
            self._next_id += 1
            return val

    def _reader_loop(self, conn: IpcConnection) -> None:
        try:
            while True:
                msg = conn.read_json()
                if msg is None:
                    break
                if msg.get("type") == "notification":
                    method = msg.get("method")
                    params = msg.get("params", {})
                    if self.on_notification and isinstance(method, str) and isinstance(params, dict):
                        self.on_notification(method, params)
                    continue
                req_id = msg.get("id")
                if isinstance(req_id, int):
                    with self._lock:
                        waiter = self._pending.get(req_id)
                    if waiter is not None:
                        waiter.put(msg)
        except Exception:
            pass
        finally:
            with self._lock:
                if self._conn is conn:
                    self._conn = None
                    self._endpoint_key = None
                pending = list(self._pending.values())
                self._pending.clear()
            for q in pending:
                q.put(None)


class SkyMcpStdioBridge:
    """Standard MCP JSON-RPC 2.0 server over stdio backed by EngineIpcSession."""

    def __init__(
        self,
        endpoint_file: pathlib.Path,
        write_line: Optional[Callable[[str], None]] = None,
    ) -> None:
        self._write_lock = threading.Lock()
        self._write_line = write_line or self._default_write_line
        self.session = EngineIpcSession(endpoint_file, on_notification=self._on_engine_notification)

    @staticmethod
    def _default_write_line(line: str) -> None:
        sys.stdout.write(line + "\n")
        sys.stdout.flush()

    def _emit(self, obj: dict[str, Any]) -> None:
        encoded = json.dumps(obj, separators=(",", ":"), ensure_ascii=False)
        with self._write_lock:
            self._write_line(encoded)

    def _on_engine_notification(self, method: str, params: dict[str, Any]) -> None:
        if method == "resources/updated":
            self._emit({"jsonrpc": "2.0", "method": "notifications/resources/updated", "params": params})

    def handle_message(self, msg: dict[str, Any]) -> Optional[dict[str, Any]]:
        if not isinstance(msg, dict) or msg.get("jsonrpc") != "2.0":
            return self._jsonrpc_error(None, JSONRPC_INVALID_REQUEST, "invalid JSON-RPC 2.0 message")

        req_id = msg.get("id")
        method = msg.get("method")
        params = msg.get("params") if isinstance(msg.get("params"), dict) else {}

        if not isinstance(method, str):
            return self._jsonrpc_error(req_id, JSONRPC_INVALID_REQUEST, "missing method")

        # Notifications have no id and expect no reply.
        if req_id is None:
            return None

        if method == "initialize":
            client_proto = params.get("protocolVersion")
            chosen_proto = client_proto if isinstance(client_proto, str) and client_proto else MCP_PROTOCOL_VERSION
            return self._jsonrpc_result(
                req_id,
                {
                    "protocolVersion": chosen_proto,
                    "capabilities": {
                        "tools": {"listChanged": False},
                        "resources": {"subscribe": False, "listChanged": False},
                    },
                    "serverInfo": {"name": BRIDGE_NAME, "version": BRIDGE_VERSION},
                },
            )

        if method == "ping":
            return self._jsonrpc_result(req_id, {})

        if method == "tools/list":
            try:
                ipc_resp = self.session.request("tools/list")
            except ConnectionError as exc:
                return self._jsonrpc_error(req_id, JSONRPC_HOST_OFFLINE, str(exc))
            if not ipc_resp.get("ok"):
                err = ipc_resp.get("error", {})
                return self._jsonrpc_error(req_id, JSONRPC_INTERNAL_ERROR, err.get("message", "tools/list failed"), err)
            raw_tools = ipc_resp.get("result", {}).get("tools", [])
            mcp_tools = []
            for t in raw_tools:
                mcp_tools.append(
                    {
                        "name": t["name"],
                        "description": t.get("description", ""),
                        "inputSchema": t.get("inputSchema", {"type": "object", "properties": {}}),
                        "annotations": {
                            "readOnlyHint": bool(t.get("readOnlyHint", True)),
                            "destructiveHint": bool(t.get("destructiveHint", False)),
                            "idempotentHint": bool(t.get("idempotentHint", True)),
                        },
                    }
                )
            return self._jsonrpc_result(req_id, {"tools": mcp_tools})

        if method == "tools/call":
            name = params.get("name")
            arguments = params.get("arguments", {})
            if not isinstance(name, str) or not name:
                return self._jsonrpc_error(req_id, JSONRPC_INVALID_PARAMS, "tools/call requires string 'name'")
            if not isinstance(arguments, dict):
                return self._jsonrpc_error(req_id, JSONRPC_INVALID_PARAMS, "'arguments' must be an object")
            try:
                ipc_resp = self.session.request("tools/call", {"name": name, "arguments": arguments})
            except ConnectionError as exc:
                return self._jsonrpc_error(req_id, JSONRPC_HOST_OFFLINE, str(exc))

            if not ipc_resp.get("ok"):
                err = ipc_resp.get("error", {})
                text = json.dumps({"error": err}, ensure_ascii=False)
                return self._jsonrpc_result(
                    req_id,
                    {"content": [{"type": "text", "text": text}], "isError": True},
                )

            res = ipc_resp.get("result", {})
            if "data" in res:
                text = json.dumps(res["data"], ensure_ascii=False)
            else:
                text = str(res.get("text", ""))
            return self._jsonrpc_result(
                req_id,
                {"content": [{"type": "text", "text": text}], "isError": False},
            )

        if method == "resources/list":
            try:
                ipc_resp = self.session.request("resources/list")
            except ConnectionError as exc:
                return self._jsonrpc_error(req_id, JSONRPC_HOST_OFFLINE, str(exc))
            if not ipc_resp.get("ok"):
                err = ipc_resp.get("error", {})
                return self._jsonrpc_error(req_id, JSONRPC_INTERNAL_ERROR, err.get("message", "resources/list failed"), err)
            return self._jsonrpc_result(req_id, {"resources": ipc_resp.get("result", {}).get("resources", [])})

        if method == "resources/templates/list":
            try:
                ipc_resp = self.session.request("resources/list")
            except ConnectionError as exc:
                return self._jsonrpc_error(req_id, JSONRPC_HOST_OFFLINE, str(exc))
            if not ipc_resp.get("ok"):
                err = ipc_resp.get("error", {})
                return self._jsonrpc_error(
                    req_id, JSONRPC_INTERNAL_ERROR, err.get("message", "resources/templates/list failed"), err
                )
            return self._jsonrpc_result(
                req_id,
                {"resourceTemplates": ipc_resp.get("result", {}).get("resourceTemplates", [])},
            )

        if method == "resources/read":
            uri = params.get("uri")
            if not isinstance(uri, str) or not uri:
                return self._jsonrpc_error(req_id, JSONRPC_INVALID_PARAMS, "resources/read requires string 'uri'")
            try:
                ipc_resp = self.session.request("resources/read", {"uri": uri})
            except ConnectionError as exc:
                return self._jsonrpc_error(req_id, JSONRPC_HOST_OFFLINE, str(exc))
            if not ipc_resp.get("ok"):
                err = ipc_resp.get("error", {})
                return self._jsonrpc_error(req_id, JSONRPC_INTERNAL_ERROR, err.get("message", "resources/read failed"), err)
            res = ipc_resp.get("result", {})
            entry: dict[str, Any] = {"uri": res.get("uri", uri), "mimeType": res.get("mimeType", "application/json")}
            if "blob" in res:
                entry["blob"] = res["blob"]
            else:
                entry["text"] = res.get("text", "")
            return self._jsonrpc_result(req_id, {"contents": [entry]})

        return self._jsonrpc_error(req_id, JSONRPC_METHOD_NOT_FOUND, f"unsupported MCP method: {method}")

    def run_stdio(self) -> int:
        try:
            for raw_line in sys.stdin:
                line = raw_line.strip()
                if not line:
                    continue
                try:
                    msg = json.loads(line)
                except ValueError as exc:
                    self._emit(self._jsonrpc_error(None, JSONRPC_PARSE_ERROR, f"parse error: {exc}"))
                    continue
                reply = self.handle_message(msg)
                if reply is not None:
                    self._emit(reply)
        finally:
            self.session.disconnect()
        return 0

    @staticmethod
    def _jsonrpc_result(req_id: Any, result: dict[str, Any]) -> dict[str, Any]:
        return {"jsonrpc": "2.0", "id": req_id, "result": result}

    @staticmethod
    def _jsonrpc_error(req_id: Any, code: int, message: str, data: Any = None) -> dict[str, Any]:
        err: dict[str, Any] = {"code": code, "message": message}
        if data is not None:
            err["data"] = data
        return {"jsonrpc": "2.0", "id": req_id, "error": err}


def resolve_endpoint_file(project_dir: Optional[str], endpoint_file: Optional[str]) -> pathlib.Path:
    if endpoint_file:
        return pathlib.Path(endpoint_file).resolve()
    base = pathlib.Path(project_dir) if project_dir else pathlib.Path.cwd()
    return (base / ".sky" / "mcp-endpoint.json").resolve()


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="SkyEngine2 thin MCP stdio bridge")
    parser.add_argument("--project", help="Project root containing .sky/mcp-endpoint.json")
    parser.add_argument("--endpoint-file", help="Explicit path to mcp-endpoint.json")
    args = parser.parse_args(argv)

    ep_path = resolve_endpoint_file(args.project, args.endpoint_file)
    bridge = SkyMcpStdioBridge(ep_path)
    return bridge.run_stdio()


if __name__ == "__main__":
    raise SystemExit(main())
