#!/usr/bin/env python3
"""Unit and live-IPC reconnect tests for tools/sky_mcp/sky_mcp_bridge.py."""

from __future__ import annotations

import ctypes
import json
import os
import pathlib
import socket
import tempfile
import threading
import time
import unittest

import sky_mcp_bridge as bridge_mod


class MockEngineIpcHost:
    """Minimal real Named Pipe (Win32) / AF_UNIX (POSIX) host implementing the SkyEngine IPC wire protocol."""

    def __init__(self, endpoint_file: pathlib.Path, token: str, host_tag: str) -> None:
        self.endpoint_file = endpoint_file
        self.token = token
        self.host_tag = host_tag
        self.stop_event = threading.Event()
        self._thread: threading.Thread | None = None
        self._sock: socket.socket | None = None
        self._pipe_handle: int | None = None
        self._client_pipe: int | None = None
        self._client_sock: socket.socket | None = None
        self._seq = 0
        if os.name == "nt":
            self.transport = "named_pipe"
            self.endpoint = rf"\\.\pipe\skyengine-mcp-py-test-{os.getpid()}-{id(self)}"
        else:
            self.transport = "unix_socket"
            self.endpoint = str(endpoint_file.parent / f"mock-{id(self)}.sock")

    def start(self) -> None:
        self.endpoint_file.parent.mkdir(parents=True, exist_ok=True)
        if os.name == "nt":
            self._prepare_win32_pipe()
        else:
            if os.path.exists(self.endpoint):
                os.unlink(self.endpoint)
            self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self._sock.bind(self.endpoint)
            os.chmod(self.endpoint, 0o600)
            self._sock.listen(4)
            self._sock.settimeout(0.1)

        ep_doc = {
            "protocolVersion": 1,
            "transport": self.transport,
            "endpoint": self.endpoint,
            "token": self.token,
            "pid": os.getpid(),
            "hostApp": self.host_tag,
            "maxTier": "EDITOR_SAFE",
        }
        self.endpoint_file.write_text(json.dumps(ep_doc), encoding="utf-8")
        self._thread = threading.Thread(target=self._serve_loop, daemon=True)
        self._thread.start()

    def _prepare_win32_pipe(self) -> None:
        PIPE_ACCESS_DUPLEX = 0x00000003
        PIPE_TYPE_BYTE = 0x00000000
        PIPE_READMODE_BYTE = 0x00000000
        PIPE_WAIT = 0x00000000
        PIPE_REJECT_REMOTE_CLIENTS = 0x00000008
        INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

        kernel32 = ctypes.windll.kernel32
        kernel32.CreateNamedPipeW.restype = ctypes.c_void_p
        kernel32.CreateNamedPipeW.argtypes = [
            ctypes.c_wchar_p,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_void_p,
        ]
        handle = kernel32.CreateNamedPipeW(
            self.endpoint,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            4,
            65536,
            65536,
            0,
            None,
        )
        if handle is None or handle == INVALID_HANDLE_VALUE:
            raise OSError(f"CreateNamedPipeW failed: {kernel32.GetLastError()}")
        self._pipe_handle = int(handle)

    def stop(self) -> None:
        self.stop_event.set()
        if os.name == "nt":
            # Unblock synchronous ConnectNamedPipe if waiting by opening briefly.
            try:
                tmp = bridge_mod.IpcConnection("named_pipe", self.endpoint)
                tmp.connect(timeout_sec=0.1)
                tmp.close()
            except Exception:
                pass
            if self._client_pipe is not None:
                try:
                    ctypes.windll.kernel32.CancelIoEx(ctypes.c_void_p(self._client_pipe), None)
                    ctypes.windll.kernel32.DisconnectNamedPipe(ctypes.c_void_p(self._client_pipe))
                    ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(self._client_pipe))
                except OSError:
                    pass
                self._client_pipe = None
            if self._pipe_handle is not None:
                try:
                    ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(self._pipe_handle))
                except OSError:
                    pass
                self._pipe_handle = None
        else:
            if self._client_sock is not None:
                try:
                    self._client_sock.shutdown(socket.SHUT_RDWR)
                    self._client_sock.close()
                except OSError:
                    pass
                self._client_sock = None
            if self._sock is not None:
                try:
                    self._sock.close()
                except OSError:
                    pass
                self._sock = None
            if os.path.exists(self.endpoint):
                os.unlink(self.endpoint)
        if self._thread is not None:
            self._thread.join(timeout=2.0)
        if self.endpoint_file.exists():
            self.endpoint_file.unlink()

    def _serve_loop(self) -> None:
        if os.name == "nt":
            self._serve_win32()
        else:
            self._serve_posix()

    def _handle_request(self, msg: dict) -> dict:
        mtype = msg.get("type")
        req_id = msg.get("id", 0)
        if mtype == "hello":
            if msg.get("token") != self.token:
                return {"id": req_id, "type": "hello_ack", "ok": False, "error": {"code": "UNAUTHORIZED", "message": "bad token"}}
            return {"id": req_id, "type": "hello_ack", "ok": True, "protocolVersion": 1, "hostApp": self.host_tag}
        if mtype == "tools/list":
            return {
                "id": req_id,
                "ok": True,
                "result": {
                    "tools": [
                        {
                            "name": "host_tag",
                            "description": "Return current host tag",
                            "inputSchema": {"type": "object", "properties": {}},
                            "readOnlyHint": True,
                            "destructiveHint": False,
                            "idempotentHint": True,
                        }
                    ]
                },
            }
        if mtype == "tools/call":
            return {"id": req_id, "ok": True, "result": {"mimeType": "application/json", "data": {"hostTag": self.host_tag}}}
        if mtype == "resources/list":
            return {
                "id": req_id,
                "ok": True,
                "result": {
                    "resources": [{"uri": "sky://engine/info", "name": "Info", "mimeType": "application/json"}],
                    "resourceTemplates": [{"uriTemplate": "sky://reflection/type/{name}", "name": "Type", "mimeType": "application/json"}],
                },
            }
        if mtype == "resources/read":
            return {
                "id": req_id,
                "ok": True,
                "result": {"uri": msg.get("uri"), "mimeType": "application/json", "text": json.dumps({"hostTag": self.host_tag})},
            }
        return {"id": req_id, "ok": False, "error": {"code": "UNSUPPORTED", "message": f"unsupported {mtype}"}}

    def _serve_win32(self) -> None:
        kernel32 = ctypes.windll.kernel32
        kernel32.ConnectNamedPipe.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        kernel32.ReadFile.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_uint32,
            ctypes.POINTER(ctypes.c_uint32),
            ctypes.c_void_p,
        ]
        kernel32.WriteFile.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_uint32,
            ctypes.POINTER(ctypes.c_uint32),
            ctypes.c_void_p,
        ]
        handle = self._pipe_handle
        if handle is None:
            return
        kernel32.ConnectNamedPipe(ctypes.c_void_p(handle), None)
        if self.stop_event.is_set():
            return
        self._client_pipe = handle
        self._pipe_handle = None

        buf = bytearray()
        while not self.stop_event.is_set():
            chunk = ctypes.create_string_buffer(4096)
            got = ctypes.c_uint32(0)
            ok = kernel32.ReadFile(ctypes.c_void_p(handle), chunk, 4096, ctypes.byref(got), None)
            if ok == 0 or got.value == 0:
                break
            buf.extend(chunk.raw[: got.value])
            while (nl := buf.find(b"\n")) != -1:
                raw = bytes(buf[:nl]).rstrip(b"\r")
                del buf[: nl + 1]
                if not raw:
                    continue
                reply = self._handle_request(json.loads(raw.decode("utf-8")))
                out = (json.dumps(reply) + "\n").encode("utf-8")
                written = ctypes.c_uint32(0)
                kernel32.WriteFile(ctypes.c_void_p(handle), out, len(out), ctypes.byref(written), None)

    def _serve_posix(self) -> None:
        assert self._sock is not None
        while not self.stop_event.is_set():
            try:
                client, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self._client_sock = client
            buf = bytearray()
            while not self.stop_event.is_set():
                try:
                    data = client.recv(4096)
                except OSError:
                    break
                if not data:
                    break
                buf.extend(data)
                while (nl := buf.find(b"\n")) != -1:
                    raw = bytes(buf[:nl]).rstrip(b"\r")
                    del buf[: nl + 1]
                    if not raw:
                        continue
                    reply = self._handle_request(json.loads(raw.decode("utf-8")))
                    client.sendall((json.dumps(reply) + "\n").encode("utf-8"))
            client.close()
            self._client_sock = None


class SkyMcpBridgeTest(unittest.TestCase):
    def test_initialize_offline_and_reconnect_across_host_restart(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            ep_file = pathlib.Path(tmp) / ".sky" / "mcp-endpoint.json"
            emitted: list[str] = []
            bridge = bridge_mod.SkyMcpStdioBridge(ep_file, write_line=emitted.append)

            # 1. initialize and ping succeed even when engine host is offline.
            init_resp = bridge.handle_message({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2024-11-05"}})
            self.assertIsNotNone(init_resp)
            self.assertEqual(init_resp["result"]["serverInfo"]["name"], bridge_mod.BRIDGE_NAME)

            ping_resp = bridge.handle_message({"jsonrpc": "2.0", "id": 2, "method": "ping"})
            self.assertEqual(ping_resp["result"], {})

            # 2. Tool call while host offline returns JSONRPC_HOST_OFFLINE without crashing bridge.
            offline_resp = bridge.handle_message({"jsonrpc": "2.0", "id": 3, "method": "tools/list"})
            self.assertEqual(offline_resp["error"]["code"], bridge_mod.JSONRPC_HOST_OFFLINE)

            # 3. Start host instance #1 and verify tools/list, tools/call, resources/list, resources/templates/list, resources/read.
            host1 = MockEngineIpcHost(ep_file, token="tok-session-1", host_tag="EditorSession1")
            host1.start()
            try:
                list_resp = bridge.handle_message({"jsonrpc": "2.0", "id": 4, "method": "tools/list"})
                self.assertEqual(list_resp["result"]["tools"][0]["name"], "host_tag")

                call_resp = bridge.handle_message({"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "host_tag", "arguments": {}}})
                self.assertFalse(call_resp["result"]["isError"])
                self.assertEqual(json.loads(call_resp["result"]["content"][0]["text"])["hostTag"], "EditorSession1")

                res_list = bridge.handle_message({"jsonrpc": "2.0", "id": 6, "method": "resources/list"})
                self.assertEqual(res_list["result"]["resources"][0]["uri"], "sky://engine/info")

                tpl_list = bridge.handle_message({"jsonrpc": "2.0", "id": 7, "method": "resources/templates/list"})
                self.assertEqual(tpl_list["result"]["resourceTemplates"][0]["uriTemplate"], "sky://reflection/type/{name}")

                read_resp = bridge.handle_message({"jsonrpc": "2.0", "id": 8, "method": "resources/read", "params": {"uri": "sky://engine/info"}})
                self.assertEqual(json.loads(read_resp["result"]["contents"][0]["text"])["hostTag"], "EditorSession1")
            finally:
                host1.stop()

            # 4. Restart host instance #2 with a new token & endpoint; bridge reconnects automatically on next call!
            host2 = MockEngineIpcHost(ep_file, token="tok-session-2", host_tag="EditorSession2")
            host2.start()
            try:
                call_resp2 = bridge.handle_message({"jsonrpc": "2.0", "id": 9, "method": "tools/call", "params": {"name": "host_tag", "arguments": {}}})
                self.assertFalse(call_resp2["result"]["isError"])
                self.assertEqual(json.loads(call_resp2["result"]["content"][0]["text"])["hostTag"], "EditorSession2")
            finally:
                bridge.session.disconnect()
                host2.stop()


if __name__ == "__main__":
    unittest.main()
