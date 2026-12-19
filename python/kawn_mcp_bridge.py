#!/usr/bin/env python3
"""Stdlib-only stdio-to-HTTP MCP bridge for KAWNRuntimeMCP (Unreal Engine 5.9).

Auto-discovers Saved/kawn-mcp-<pid>.json written by a running Unreal Engine process,
attaches the per-process Bearer token via Authorization header (never passed on CLI or echoed),
and bridges newline-delimited JSON-RPC 2.0 over stdio for Claude Code, Codex, and Cursor.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
from pathlib import Path
import sys
import urllib.error
import urllib.request
from typing import Any


DEFAULT_PROTOCOL = "2025-11-25"


def _pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if os.name == "nt":
        k32 = ctypes.windll.kernel32
        handle = k32.OpenProcess(0x1000, False, int(pid))  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return ctypes.get_last_error() == 5  # Access denied means process exists
        try:
            exit_code = ctypes.c_ulong()
            if k32.GetExitCodeProcess(handle, ctypes.byref(exit_code)):
                return exit_code.value == 259  # STILL_ACTIVE
            return True
        finally:
            k32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
        return True
    except PermissionError:
        return True
    except OSError:
        return False


def _load_discovery_file(path: Path) -> dict[str, Any] | None:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    if not isinstance(data, dict):
        return None
    if not isinstance(data.get("url"), str) or not isinstance(data.get("token"), str):
        return None
    if not data["url"].startswith(("http://127.0.0.1:", "http://localhost:")):
        return None
    return data


def discover_server(
    discovery_file: Path | None = None,
    saved_dir: Path | None = None,
    port: int | None = None,
) -> dict[str, Any]:
    """Locate a live KAWNRuntimeMCP discovery file (Saved/kawn-mcp-<pid>.json)."""
    if discovery_file is None:
        env_disc = os.environ.get("KAWN_MCP_DISCOVERY")
        if env_disc:
            discovery_file = Path(env_disc)

    if discovery_file is not None:
        data = _load_discovery_file(discovery_file)
        if data is None:
            raise FileNotFoundError(f"Invalid or missing discovery file: {discovery_file}")
        return data

    search_dirs: list[Path] = []
    if saved_dir is not None:
        search_dirs.append(saved_dir)
    env_saved = os.environ.get("KAWN_MCP_SAVED_DIR")
    if env_saved:
        search_dirs.append(Path(env_saved))
    cwd = Path.cwd()
    search_dirs.extend([cwd / "Saved", cwd])

    candidates: list[tuple[bool, float, dict[str, Any]]] = []
    seen_paths: set[Path] = set()
    for directory in search_dirs:
        if not directory.is_dir():
            continue
        for candidate in directory.glob("kawn-mcp-*.json"):
            resolved = candidate.resolve()
            if resolved in seen_paths:
                continue
            seen_paths.add(resolved)
            data = _load_discovery_file(candidate)
            if not data:
                continue
            if port is not None and int(data.get("port", 0)) != port:
                continue
            pid = int(data.get("pid", 0))
            alive = _pid_alive(pid)
            try:
                mtime = candidate.stat().st_mtime
            except OSError:
                mtime = 0.0
            candidates.append((alive, mtime, data))

    if not candidates:
        raise FileNotFoundError(
            "No KAWNRuntimeMCP discovery file (Saved/kawn-mcp-*.json) found. "
            "Launch your Unreal Engine 5.9 game with KAWNRuntimeMCP enabled, or pass --saved-dir / --discovery."
        )

    # Prefer live processes, then most recently written discovery file.
    candidates.sort(key=lambda item: (item[0], item[1]), reverse=True)
    alive, _, best = candidates[0]
    if not alive:
        raise FileNotFoundError(
            "Found only stale KAWNRuntimeMCP discovery file(s) for exited process(es). "
            "Start the Unreal Engine game and retry."
        )
    return best


class KawnMcpHttpClient:
    """Minimal stdlib HTTP JSON-RPC 2.0 client for KAWNRuntimeMCP."""

    def __init__(
        self,
        discovery_file: Path | None = None,
        saved_dir: Path | None = None,
        port: int | None = None,
        timeout: float = 65.0,
    ) -> None:
        self.discovery_file = discovery_file
        self.saved_dir = saved_dir
        self.port = port
        self.timeout = timeout
        self.url: str | None = None
        self._token: str | None = None
        self.session_id: str | None = None
        self.protocol: str = DEFAULT_PROTOCOL

    def refresh_discovery(self) -> None:
        info = discover_server(
            discovery_file=self.discovery_file,
            saved_dir=self.saved_dir,
            port=self.port,
        )
        new_url = str(info["url"])
        new_token = str(info["token"])
        if new_url != self.url or new_token != self._token:
            self.session_id = None
        self.url = new_url
        self._token = new_token

    def post(self, message: dict[str, Any]) -> tuple[int, dict[str, Any] | None]:
        if not self.url or not self._token:
            self.refresh_discovery()

        assert self.url is not None and self._token is not None
        payload = json.dumps(message, ensure_ascii=False).encode("utf-8")
        headers = {
            "Content-Type": "application/json",
            "Accept": "application/json",
            "Authorization": f"Bearer {self._token}",
            "MCP-Protocol-Version": self.protocol,
        }
        if self.session_id and message.get("method") != "initialize":
            headers["Mcp-Session-Id"] = self.session_id

        req = urllib.request.Request(self.url, data=payload, headers=headers, method="POST")
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as resp:
                status = resp.status
                sid = resp.headers.get("Mcp-Session-Id")
                if sid:
                    self.session_id = sid
                raw = resp.read().decode("utf-8", errors="replace").strip()
                body = json.loads(raw) if raw else None
                return status, body
        except urllib.error.HTTPError as err:
            raw = err.read().decode("utf-8", errors="replace").strip()
            try:
                body = json.loads(raw) if raw else None
            except ValueError:
                body = None
            return err.code, body

    def close_session(self) -> None:
        if not self.url or not self._token or not self.session_id:
            return
        headers = {
            "Authorization": f"Bearer {self._token}",
            "Mcp-Session-Id": self.session_id,
            "MCP-Protocol-Version": self.protocol,
        }
        req = urllib.request.Request(self.url, headers=headers, method="DELETE")
        try:
            with urllib.request.urlopen(req, timeout=5.0):
                pass
        except Exception:
            pass
        self.session_id = None


def serve_stdio(client: KawnMcpHttpClient, source, destination) -> None:
    """Relay newline-delimited JSON-RPC messages between stdio and KAWNRuntimeMCP HTTP."""
    for raw_line in source:
        line = raw_line.strip()
        if not line:
            continue
        message: Any = None
        try:
            message = json.loads(line)
            if not isinstance(message, dict):
                raise ValueError("JSON-RPC message must be an object.")

            if message.get("method") == "initialize":
                # Re-discover in case the game restarted since the bridge launched.
                client.refresh_discovery()

            status, reply = client.post(message)
            if message.get("method") == "initialize" and isinstance(reply, dict) and "result" in reply:
                negotiated = reply["result"].get("protocolVersion")
                if isinstance(negotiated, str) and negotiated:
                    client.protocol = negotiated

            if "id" not in message:
                continue
            if status != 200 or not isinstance(reply, dict):
                raise RuntimeError(f"HTTP status {status}")
        except Exception:
            # Never leak discovery tokens or raw HTTP headers in error replies.
            if not isinstance(message, dict) or "id" not in message:
                continue
            reply = {
                "jsonrpc": "2.0",
                "id": message["id"],
                "error": {
                    "code": -32000,
                    "message": "KAWNRuntimeMCP server unavailable. Verify the Unreal Engine game is running and Saved/kawn-mcp-*.json is readable.",
                },
            }

        destination.write(json.dumps(reply, ensure_ascii=False) + "\n")
        destination.flush()


def main(argv: list[str] | None = None) -> int:
    if hasattr(sys.stdin, "reconfigure"):
        sys.stdin.reconfigure(encoding="utf-8")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")

    parser = argparse.ArgumentParser(description="Stdio-to-HTTP MCP bridge for KAWNRuntimeMCP (UE 5.9).")
    parser.add_argument("--saved-dir", type=Path, help="Path to your UE project's Saved/ directory.")
    parser.add_argument("--discovery", type=Path, help="Explicit path to Saved/kawn-mcp-<pid>.json.")
    parser.add_argument("--port", type=int, help="Optional port filter when multiple UE instances run.")
    parser.add_argument("--timeout", type=float, default=65.0, help="HTTP request timeout in seconds.")
    args = parser.parse_args(argv)

    client = KawnMcpHttpClient(
        discovery_file=args.discovery,
        saved_dir=args.saved_dir,
        port=args.port,
        timeout=args.timeout,
    )
    try:
        serve_stdio(client, sys.stdin, sys.stdout)
    finally:
        client.close_session()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
