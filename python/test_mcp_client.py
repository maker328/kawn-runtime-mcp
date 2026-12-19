#!/usr/bin/env python3
"""Automated protocol, security, and live UE 5.9 runtime smoke-test suite for KAWNRuntimeMCP.

Stdlib-only Python 3.10+. Run against a live Unreal Engine 5.9 process with KAWNRuntimeMCP enabled.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import urllib.error
import urllib.request
from typing import Any

from kawn_mcp_bridge import discover_server


EXPECTED_BUILTIN_TOOLS = {
    "ping",
    "world_info",
    "list_levels",
    "list_actors",
    "get_actor",
    "set_actor_transform",
    "set_actor_visibility",
    "spawn_actor",
    "destroy_actor",
    "get_player_state",
    "teleport_player",
    "set_sun_angle",
    "set_time_of_day",
    "get_perf_stats",
    "job_status",
    "list_jobs",
    "list_toolsets",
    "search_tools",
}


class SmokeRunner:
    def __init__(self, url: str, token: str, discovery_path: Path | None = None, saved_dir: Path | None = None) -> None:
        self.url = url
        self.token = token
        self.discovery_path = discovery_path
        self.saved_dir = saved_dir
        self.session_id: str | None = None
        self.protocol = "2025-11-25"
        self.rpc_id = 0
        self.results: list[dict[str, Any]] = []

    def _raw_http(
        self,
        method: str,
        body: dict[str, Any] | None = None,
        extra_headers: dict[str, str] | None = None,
        include_auth: bool = True,
        include_session: bool = True,
    ) -> tuple[int, dict[str, str], dict[str, Any] | None]:
        headers: dict[str, str] = {
            "Accept": "application/json",
            "MCP-Protocol-Version": self.protocol,
        }
        if body is not None:
            headers["Content-Type"] = "application/json"
        if include_auth:
            headers["Authorization"] = f"Bearer {self.token}"
        if include_session and self.session_id:
            headers["Mcp-Session-Id"] = self.session_id
        if extra_headers:
            headers.update(extra_headers)

        data = json.dumps(body).encode("utf-8") if body is not None else None
        req = urllib.request.Request(self.url, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=30.0) as resp:
                resp_headers = {k.lower(): v for k, v in resp.headers.items()}
                raw = resp.read().decode("utf-8", errors="replace").strip()
                parsed = json.loads(raw) if raw else None
                return resp.status, resp_headers, parsed
        except urllib.error.HTTPError as err:
            resp_headers = {k.lower(): v for k, v in err.headers.items()}
            raw = err.read().decode("utf-8", errors="replace").strip()
            try:
                parsed = json.loads(raw) if raw else None
            except ValueError:
                parsed = None
            return err.code, resp_headers, parsed

    def rpc(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        self.rpc_id += 1
        msg: dict[str, Any] = {"jsonrpc": "2.0", "id": self.rpc_id, "method": method}
        if params is not None:
            msg["params"] = params
        status, headers, body = self._raw_http("POST", msg, include_session=(method != "initialize"))
        assert status == 200, f"{method}: expected HTTP 200, got {status} ({body})"
        assert isinstance(body, dict), f"{method}: expected JSON object response"
        if method == "initialize" and "mcp-session-id" in headers:
            self.session_id = headers["mcp-session-id"]
        return body

    def call_tool(self, name: str, arguments: dict[str, Any] | None = None, expect_error: bool = False) -> dict[str, Any]:
        reply = self.rpc("tools/call", {"name": name, "arguments": arguments or {}})
        assert "result" in reply, f"tools/call({name}) returned JSON-RPC error: {reply}"
        result = reply["result"]
        is_err = bool(result.get("isError", False))
        content = result.get("content") or []
        text = content[0].get("text", "") if content and isinstance(content[0], dict) else ""
        if expect_error:
            assert is_err, f"tools/call({name}) expected isError=true, got ok: {text}"
            return {"isError": True, "text": text}
        assert not is_err, f"tools/call({name}) returned tool error: {text}"
        return json.loads(text)

    def check(self, name: str, fn) -> None:
        try:
            detail = fn()
            self.results.append({"test": name, "passed": True, "detail": detail})
            print(f"[PASS] {name}" + (f" — {detail}" if detail else ""))
        except Exception as exc:
            self.results.append({"test": name, "passed": False, "error": str(exc)})
            print(f"[FAIL] {name} — {exc}")

    def run_all(self, include_bridge: bool = False) -> int:
        # 1. Security checks
        def test_no_auth() -> str:
            status, headers, _ = self._raw_http(
                "POST",
                {"jsonrpc": "2.0", "id": 1, "method": "ping"},
                include_auth=False,
                include_session=False,
            )
            assert status == 401, f"expected 401 without token, got {status}"
            assert "bearer" in headers.get("www-authenticate", "").lower(), "missing WWW-Authenticate Bearer header"
            return "HTTP 401 + WWW-Authenticate: Bearer"

        def test_wrong_token() -> str:
            status, _, _ = self._raw_http(
                "POST",
                {"jsonrpc": "2.0", "id": 1, "method": "ping"},
                extra_headers={"Authorization": "Bearer deadbeef00000000"},
                include_auth=False,
                include_session=False,
            )
            assert status == 401, f"expected 401 for wrong token, got {status}"
            return "HTTP 401"

        def test_foreign_origin() -> str:
            status, _, _ = self._raw_http(
                "POST",
                {"jsonrpc": "2.0", "id": 1, "method": "ping"},
                extra_headers={"Origin": "https://evil.example.com"},
                include_session=False,
            )
            assert status == 403, f"expected 403 for foreign Origin, got {status}"
            return "HTTP 403"

        self.check("auth_missing_token_rejected_401", test_no_auth)
        self.check("auth_invalid_token_rejected_401", test_wrong_token)
        self.check("security_foreign_origin_rejected_403", test_foreign_origin)

        # 2. Protocol lifecycle
        def test_initialize() -> str:
            reply = self.rpc(
                "initialize",
                {
                    "protocolVersion": "2025-11-25",
                    "capabilities": {},
                    "clientInfo": {"name": "kawn-smoke-test", "version": "0.1.0"},
                },
            )
            res = reply["result"]
            assert res["protocolVersion"] == "2025-11-25"
            assert res["serverInfo"]["name"] == "kawn-runtime-mcp"
            assert self.session_id, "missing Mcp-Session-Id response header"
            return f"session={self.session_id[:8]}..., version={res['serverInfo']['version']}"

        def test_pre_init_guard() -> str:
            reply = self.rpc("tools/list", {})
            assert "error" in reply and reply["error"]["code"] == -32000, f"expected -32000 before initialized: {reply}"
            return "refused before notifications/initialized (-32000)"

        def test_initialized_notification() -> str:
            status, _, _ = self._raw_http("POST", {"jsonrpc": "2.0", "method": "notifications/initialized"})
            assert status == 202, f"expected HTTP 202 for notification, got {status}"
            return "HTTP 202"

        self.check("mcp_initialize", test_initialize)
        self.check("mcp_pre_initialized_guard", test_pre_init_guard)
        self.check("mcp_notifications_initialized", test_initialized_notification)

        # 3. tools/list + pagination + discovery tools
        def test_tools_list_and_pagination() -> str:
            full = self.rpc("tools/list", {})["result"]
            names = {t["name"] for t in full["tools"]}
            missing = EXPECTED_BUILTIN_TOOLS - names
            assert not missing, f"missing expected tools: {sorted(missing)}"

            # Verify cursor pagination with limit=5
            paged_names: list[str] = []
            cursor: str | None = None
            pages = 0
            while True:
                params: dict[str, Any] = {"limit": 5}
                if cursor is not None:
                    params["cursor"] = cursor
                page = self.rpc("tools/list", params)["result"]
                pages += 1
                paged_names.extend(t["name"] for t in page["tools"])
                cursor = page.get("nextCursor")
                if not cursor:
                    break
                assert pages <= 20, "pagination did not terminate"
            assert set(paged_names) == names, "paginated union did not match full list"
            return f"{len(names)} tools, {pages} pages verified"

        def test_discovery_tools() -> str:
            ts = self.call_tool("list_toolsets")
            assert ts["total_tools"] >= len(EXPECTED_BUILTIN_TOOLS)
            found = self.call_tool("search_tools", {"query": "actor", "kind": "changes_world"})
            found_names = {t["name"] for t in found["tools"]}
            assert {"spawn_actor", "destroy_actor", "set_actor_transform"} <= found_names
            return f"{len(ts['toolsets'])} toolsets, search matched {found['count']} actor write tools"

        self.check("mcp_tools_list_and_pagination", test_tools_list_and_pagination)
        self.check("tool_list_toolsets_and_search", test_discovery_tools)

        # 4. World, levels, perf, player inspection
        def test_ping_and_world_info() -> str:
            pong = self.call_tool("ping")
            assert pong["reply"] == "pong"
            info = self.call_tool("world_info")
            assert info["map_name"], "empty map_name"
            assert info["actor_count"] > 0, "expected >0 actors"
            assert info["engine_version"].startswith("5."), f"unexpected engine_version: {info['engine_version']}"
            return f"map={info['map_name']}, actors={info['actor_count']}, UE={info['engine_version']}"

        def test_list_levels() -> str:
            lv = self.call_tool("list_levels")
            assert lv["persistent_level"]
            return f"persistent={lv['persistent_level']}, streaming={lv['streaming_count']}"

        def test_perf_stats() -> str:
            perf = self.call_tool("get_perf_stats")
            assert perf["actor_count"] > 0
            assert perf["memory_used_physical_mb"] > 0
            return f"fps~{perf['estimated_fps']:.1f}, actors={perf['actor_count']}, phys_mem={perf['memory_used_physical_mb']:.1f} MiB"

        self.check("tool_ping_and_world_info", test_ping_and_world_info)
        self.check("tool_list_levels", test_list_levels)
        self.check("tool_get_perf_stats", test_perf_stats)

        # 5. Live actor CRUD + safety guard
        spawned_name: dict[str, str] = {}

        def test_spawn_and_inspect() -> str:
            actor = self.call_tool(
                "spawn_actor",
                {
                    "class": "StaticMeshActor",
                    "location": [120.0, 240.0, 80.0],
                    "rotation": [0.0, 45.0, 0.0],
                    "scale": [1.5, 1.5, 1.5],
                    "static_mesh": "/Engine/BasicShapes/Cube.Cube",
                    "tag": "smoke_test_cube",
                },
            )
            assert actor["mcp_spawned"] is True
            assert "smoke_test_cube" in actor["tags"]
            spawned_name["cube"] = actor["name"]

            got = self.call_tool("get_actor", {"name": actor["name"]})
            assert abs(got["location"][0] - 120.0) < 0.5
            assert len(got["components"]) >= 1
            return f"spawned {actor['name']} with StaticMesh Cube"

        def test_transform_and_visibility() -> str:
            name = spawned_name["cube"]
            moved = self.call_tool(
                "set_actor_transform",
                {"name": name, "location": [500.0, -300.0, 150.0], "rotation": [10.0, 90.0, 0.0], "scale": [2.0, 2.0, 2.0]},
            )
            assert abs(moved["location"][0] - 500.0) < 0.5
            assert abs(moved["location"][1] + 300.0) < 0.5
            assert abs(moved["scale"][0] - 2.0) < 0.05

            hidden = self.call_tool("set_actor_visibility", {"name": name, "visible": False})
            assert hidden["visible"] is False and hidden["hidden"] is True
            shown = self.call_tool("set_actor_visibility", {"name": name, "visible": True})
            assert shown["visible"] is True and shown["hidden"] is False
            return f"moved to {moved['location']}, toggled visibility"

        def test_list_actors_filtered() -> str:
            res = self.call_tool("list_actors", {"tag": "smoke_test_cube", "mcp_spawned_only": True})
            names = [a["name"] for a in res["actors"]]
            assert spawned_name["cube"] in names, f"spawned actor missing from filtered list: {names}"
            return f"filtered list returned {res['total']} matching actor(s)"

        def test_destroy_safety_and_cleanup() -> str:
            # Verify non-MCP-spawned actor destruction is refused by default
            all_actors = self.call_tool("list_actors", {"limit": 50})["actors"]
            non_mcp = next((a["name"] for a in all_actors if not a["mcp_spawned"]), None)
            if non_mcp:
                err = self.call_tool("destroy_actor", {"name": non_mcp}, expect_error=True)
                assert "refused" in err["text"].lower() or "non-mcp" in err["text"].lower()

            # Destroy our MCP-spawned actor cleanly
            destroyed = self.call_tool("destroy_actor", {"name": spawned_name["cube"]})
            assert destroyed["destroyed"] is True and destroyed["was_mcp_spawned"] is True
            return f"refused non-MCP '{non_mcp}', cleanly destroyed '{spawned_name['cube']}'"

        self.check("tool_spawn_and_get_actor", test_spawn_and_inspect)
        self.check("tool_set_actor_transform_and_visibility", test_transform_and_visibility)
        self.check("tool_list_actors_filtered", test_list_actors_filtered)
        self.check("tool_destroy_actor_safety_and_cleanup", test_destroy_safety_and_cleanup)

        # 6. Lighting & Player & Jobs
        def test_sun_and_time_of_day() -> str:
            temp_sun = None
            existing = self.call_tool("list_actors", {"class": "DirectionalLight"})
            if existing["total"] == 0:
                temp_sun = self.call_tool("spawn_actor", {"class": "DirectionalLight", "location": [0, 0, 500]})["name"]
            try:
                sun = self.call_tool("set_sun_angle", {"pitch": -35.0, "yaw": 120.0, "intensity": 8.0})
                assert abs(sun["rotation"][0] + 35.0) < 0.5
                tod = self.call_tool("set_time_of_day", {"hours": 16.5, "azimuth_yaw": 140.0})
                assert tod["is_daylight"] is True
                return f"actor={sun['actor']}, sunset_elev={tod['solar_elevation_deg']:.1f} deg"
            finally:
                if temp_sun:
                    self.call_tool("destroy_actor", {"name": temp_sun})

        def test_player_state() -> str:
            ps = self.call_tool("get_player_state")
            if ps.get("has_pawn"):
                tp = self.call_tool("teleport_player", {"location": [0.0, 0.0, 200.0], "rotation": [0.0, 90.0, 0.0]})
                assert tp["teleported"] is True
                return f"pawn={ps['pawn_name']}, teleported to {tp['location']}"
            return f"has_player={ps['has_player']} (headless without pawn)"

        def test_jobs_api() -> str:
            lj = self.call_tool("list_jobs")
            assert isinstance(lj["jobs"], list)
            err = self.call_tool("job_status", {"job_id": "nonexistent-job-id"}, expect_error=True)
            assert "job_not_found" in err["text"]
            return f"active/retained jobs={lj['count']}, unknown job rejected cleanly"

        def test_session_delete() -> str:
            status, _, _ = self._raw_http("DELETE")
            assert status == 204, f"expected HTTP 204 on DELETE /mcp, got {status}"
            return "HTTP 204 session closed"

        self.check("tool_set_sun_angle_and_time_of_day", test_sun_and_time_of_day)
        self.check("tool_player_state_and_teleport", test_player_state)
        self.check("tool_list_jobs_and_job_status", test_jobs_api)
        self.check("mcp_session_delete_204", test_session_delete)

        # 7. Optional end-to-end stdio bridge test
        if include_bridge:
            def test_stdio_bridge() -> str:
                bridge_script = Path(__file__).resolve().parent / "kawn_mcp_bridge.py"
                cmd = [sys.executable, "-B", str(bridge_script)]
                if self.discovery_path:
                    cmd.extend(["--discovery", str(self.discovery_path)])
                elif self.saved_dir:
                    cmd.extend(["--saved-dir", str(self.saved_dir)])

                requests = [
                    {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
                        "protocolVersion": "2025-11-25",
                        "capabilities": {},
                        "clientInfo": {"name": "stdio-bridge-smoke", "version": "0.1.0"},
                    }},
                    {"jsonrpc": "2.0", "method": "notifications/initialized"},
                    {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}},
                    {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "world_info", "arguments": {}}},
                    {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "get_perf_stats", "arguments": {}}},
                ]
                stdin_payload = "\n".join(json.dumps(m) for m in requests) + "\n"
                proc = subprocess.run(cmd, input=stdin_payload, text=True, capture_output=True, timeout=30)
                assert proc.returncode == 0, f"bridge exited {proc.returncode}: {proc.stderr}"
                lines = [ln for ln in proc.stdout.splitlines() if ln.strip()]
                assert len(lines) == 4, f"expected 4 JSON-RPC replies (1 notification silent), got {len(lines)}: {lines}"
                replies = [json.loads(ln) for ln in lines]
                assert replies[0]["id"] == 1 and "result" in replies[0]
                assert replies[1]["id"] == 2 and len(replies[1]["result"]["tools"]) >= len(EXPECTED_BUILTIN_TOOLS)
                wi = json.loads(replies[2]["result"]["content"][0]["text"])
                ps = json.loads(replies[3]["result"]["content"][0]["text"])
                assert wi["map_name"] and ps["actor_count"] > 0
                return f"4/4 stdio JSON-RPC round-trips ok (map={wi['map_name']}, tools={len(replies[1]['result']['tools'])})"

            self.check("stdio_bridge_end_to_end", test_stdio_bridge)

        passed = sum(1 for r in self.results if r["passed"])
        total = len(self.results)
        print(f"\nSUMMARY: {passed}/{total} tests passed.")
        return 0 if passed == total else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Smoke-test suite for KAWNRuntimeMCP.")
    parser.add_argument("--discovery", type=Path, help="Explicit Saved/kawn-mcp-<pid>.json file.")
    parser.add_argument("--saved-dir", type=Path, help="UE project Saved/ directory.")
    parser.add_argument("--port", type=int, help="Optional port filter.")
    parser.add_argument("--test-bridge", action="store_true", help="Also run end-to-end stdio bridge test.")
    parser.add_argument("--json-out", type=Path, help="Optional path to write JSON test report.")
    args = parser.parse_args(argv)

    info = discover_server(discovery_file=args.discovery, saved_dir=args.saved_dir, port=args.port)
    runner = SmokeRunner(
        url=str(info["url"]),
        token=str(info["token"]),
        discovery_path=args.discovery,
        saved_dir=args.saved_dir,
    )
    rc = runner.run_all(include_bridge=args.test_bridge)
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        report = {
            "url": info["url"],
            "port": info["port"],
            "plugin": info.get("plugin"),
            "plugin_version": info.get("plugin_version"),
            "passed": sum(1 for r in runner.results if r["passed"]),
            "total": len(runner.results),
            "all_passed": rc == 0,
            "tests": runner.results,
        }
        args.json_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
