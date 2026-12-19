# KAWNRuntimeMCP

**Open-Source Runtime Model Context Protocol (MCP) Server Plugin for Unreal Engine 5.9**

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-E4A853.svg)](LICENSE)
[![Unreal Engine 5.9](https://img.shields.io/badge/Unreal_Engine-5.9-0E1128.svg)](Plugins/KAWNRuntimeMCP/KAWNRuntimeMCP.uplugin)
[![MCP Protocol](https://img.shields.io/badge/MCP-2025--11--25-2563EB.svg)](Plugins/KAWNRuntimeMCP/Source/KAWNRuntimeMCP/Private/KawnMcpServer.cpp)
[![Zero Editor Deps](https://img.shields.io/badge/Module_Type-Runtime_Only-10B981.svg)](Plugins/KAWNRuntimeMCP/Source/KAWNRuntimeMCP/KAWNRuntimeMCP.Build.cs)
[![Smoke Verified](https://img.shields.io/badge/UE_5.9_Smoke-20_of_20_PASS-16A34A.svg)](python/test_mcp_client.py)

![Before and After: Live Runtime MCP lighting and prop hot-reload in Unreal Engine 5.9](docs/media/hero_before_after.jpg)

*Live unedited UE 5.9 showcase frames from **Hegra 106** (an independent Nabataean trading-town showcase in AlUla testing KAWN Engine): afternoon lighting transformed to golden hour with 16 validated props hot-reloaded in-process over local Runtime MCP (`16/16` JSON-RPC calls, `0` errors).*

---

**Unlike Editor-only MCP tools, `KAWNRuntimeMCP` runs INSIDE your running `-game`, PIE, Standalone, or packaged `Shipping` Unreal Engine 5.9 game.**

Drop `Plugins/KAWNRuntimeMCP/` into any UE 5.9 C++ project, connect **Claude Code**, **Codex**, or **Cursor** in 5 minutes with a zero-dependency Python stdlib bridge, and inspect or manipulate your live running world — or register your own game-specific runtime tools in 5 lines of C++.

---

## Why Runtime MCP? (vs. Editor-Only MCP)

Unreal Engine 5.8/5.9 includes Epic's Editor-side MCP tooling for Unreal Editor workflows. **`KAWNRuntimeMCP` solves a different problem:**

| | Editor-Side MCP | `KAWNRuntimeMCP` |
|---|---|---|
| **Where it runs** | Unreal Editor (`Type: Editor`) | **Inside your running `-game`, PIE, Standalone, or packaged `Shipping` build (`Type: Runtime`)** |
| **Editor dependencies** | Editor modules (`UnrealEd` / Editor UI) | **Zero Editor dependencies** — strictly Runtime UE modules only |
| **Primary use case** | Editor asset & level workflows | **Live gameplay inspection, runtime lighting & actor control, performance telemetry, packaged playtesting, and custom in-game tools** |
| **Extensibility** | Editor toolset registration | **5-line C++ `UKawnMcpSubsystem::RegisterTool(...)` + async job tickets** |
| **Client setup** | Editor session | **Zero-dependency Python 3.10+ stdio bridge (`kawn_mcp_bridge.py`) with auto-discovery** |

---

## 5-Minute Quickstart (Unreal Engine 5.9)

### 1. Copy the plugin into your UE 5.9 C++ project
Copy `Plugins/KAWNRuntimeMCP/` into `<YOUR_UE_PROJECT>/Plugins/KAWNRuntimeMCP/`, then enable it in `<YOUR_UE_PROJECT>/<YourProject>.uproject`:

```json
{
  "Plugins": [
    {
      "Name": "KAWNRuntimeMCP",
      "Enabled": true
    }
  ]
}
```

### 2. Build and launch in Runtime mode
Build with Unreal Build Tool (or your IDE), then launch your project in `-game` mode, PIE, Standalone, or a packaged Win64 build:

```powershell
# Standalone game launch (works windowed or headless with -nullrhi):
"<UE_5.9_ROOT>/Engine/Binaries/Win64/UnrealEditor.exe" "<YOUR_UE_PROJECT>/<YourProject>.uproject" -game -kawnmcpport=47800
```

When the world begins play, the plugin binds `http://127.0.0.1:47800/mcp` and writes a local per-process discovery file containing the ephemeral Bearer token:

```text
<YOUR_UE_PROJECT>/Saved/kawn-mcp-<pid>.json
```

*(In packaged Windows `Shipping` builds, Unreal writes `Saved/` under `%LOCALAPPDATA%\<ProjectName>\Saved\kawn-mcp-<pid>.json`.)*

### 3. Connect Claude Code, Codex, or Cursor

The included Python bridge (`python/kawn_mcp_bridge.py`) uses **Python 3.10+ stdlib only** (`0` `pip install` packages). It auto-discovers `kawn-mcp-<pid>.json`, checks process liveness, and injects the Bearer token automatically so secrets never enter config files or command-line arguments.

<details open>
<summary><strong>Claude Code</strong> (<code>.mcp.json</code> — see <code>examples/claude_code_mcp.json</code>)</summary>

```json
{
  "mcpServers": {
    "kawn-runtime-mcp": {
      "command": "python",
      "args": [
        "-B",
        "<PATH_TO_REPO>/python/kawn_mcp_bridge.py",
        "--saved-dir",
        "<YOUR_UE_PROJECT>/Saved"
      ]
    }
  }
}
```

</details>

<details>
<summary><strong>Codex</strong> (<code>~/.codex/config.toml</code> — see <code>examples/codex_config.toml</code>)</summary>

```toml
[mcp_servers.kawn_runtime_mcp]
command = "python"
args = [
  "-B",
  "<PATH_TO_REPO>/python/kawn_mcp_bridge.py",
  "--saved-dir",
  "<YOUR_UE_PROJECT>/Saved"
]
```

</details>

<details>
<summary><strong>Cursor</strong> (<code>.cursor/mcp.json</code>)</summary>

```json
{
  "mcpServers": {
    "kawn-runtime-mcp": {
      "command": "python",
      "args": [
        "-B",
        "<PATH_TO_REPO>/python/kawn_mcp_bridge.py",
        "--saved-dir",
        "<YOUR_UE_PROJECT>/Saved"
      ]
    }
  }
}
```

</details>

### 4. Verify with the built-in 20-test live smoke suite

```powershell
python -B python/test_mcp_client.py --saved-dir "<YOUR_UE_PROJECT>/Saved" --test-bridge
```

Expected output: **`20 / 20` PASS** (verifying `401` auth rejection, `403` foreign Origin rejection, `MCP 2025-11-25` lifecycle, paginated `tools/list`, actor spawn/transform/visibility/safe-destroy, lighting, player teleport, performance stats, async job checks, `DELETE /mcp`, and the stdio bridge round-trip).

---

## Register Your Own Runtime Tool in 5 Lines of C++

Add `"KAWNRuntimeMCP"` to your game module's `Build.cs`, include `"KawnMcpSubsystem.h"`, and expose any gameplay, telemetry, or authoring action to MCP clients:

```cpp
#include "KawnMcpSubsystem.h"

if (UKawnMcpSubsystem* Mcp = GetGameInstance()->GetSubsystem<UKawnMcpSubsystem>())
{
    Mcp->RegisterTool(TEXT("give_gold"), TEXT("Grant gold to the local player."),
        KawnMcpSchema::FromPropertiesJson(TEXT(R"({"amount":{"type":"integer","minimum":1}})"), TEXT(R"(["amount"])")),
        EKawnMcpToolKind::ChangesWorld,
        [this](const TSharedPtr<FJsonObject>& Args) {
            return FKawnMcpResult::TextResult(FString::Printf(TEXT("Granted %d gold."), static_cast<int32>(Args->GetNumberField(TEXT("amount")))));
        });
}
```

For long-running work (procedural rebuilds, navmesh updates, multi-step captures), set `FKawnMcpToolOptions::bSlow = true`. The server returns a `job_id` ticket immediately and clients poll or await completion via `job_status` / `list_jobs` without blocking HTTP sockets or the game thread.

---

## 18 Built-In Tools vs. 301 Showcase Tools in Hegra 106

Why does `KAWNRuntimeMCP` ship **18** built-in tools while our **Hegra 106** showcase displays **301** live runtime tools?

- **`KAWNRuntimeMCP` (18 tools, Apache-2.0 — this repository):** The clean, zero-asset generic UE 5.9 runtime core. Every built-in tool works out of the box in any UE 5.9 C++ project with no proprietary content or schemas.
- **Hegra 106 Showcase (301 tools, Closed Internal World):** Our independent AlUla showcase testing **KAWN Engine** (currently in development) registers 301 project-specific runtime tools (mod hot-reload, schema validation, look presets, spatial layout, camera framing, input playback, and world inspection) on top of the exact same Runtime MCP architecture via `RegisterTool`.

### Built-In Generic UE 5.9 Runtime Tools (18 Tools Across 8 Toolsets)

| Toolset | Tool | Kind | Summary |
|---|---|---|---|
| `core` | `ping` | `read_only` | Game-thread dispatcher liveness check (`pong`) |
| `world` | `world_info` | `read_only` | Active map, world time, actor count, player location, UE & plugin version |
| `world` | `list_levels` | `read_only` | Persistent level and streaming level load/visibility state |
| `actors` | `list_actors` | `read_only` | Paginated actor listing filtered by class, name, tag, or `mcp_spawned_only` |
| `actors` | `get_actor` | `read_only` | Full actor inspection: transform, bounds, tags, visibility, components |
| `actors` | `spawn_actor` | `changes_world` | Spawn `StaticMeshActor`, lights, `CameraActor`, `Actor`, or Blueprint path with mesh/light options |
| `actors` | `set_actor_transform` | `changes_world` | Live runtime update of actor location, rotation, and scale |
| `actors` | `set_actor_visibility` | `changes_world` | Show or hide actors at runtime (`SetActorHiddenInGame`) |
| `actors` | `destroy_actor` | `changes_world` | Destroy MCP-spawned actors (refuses non-MCP actors by default) |
| `player` | `get_player_state` | `read_only` | First local player controller & pawn transform, control rotation, velocity |
| `player` | `teleport_player` | `changes_world` | Safely teleport local player pawn to target world coordinates |
| `lighting` | `set_sun_angle` | `changes_world` | Rotate the active `DirectionalLight` (pitch/yaw/intensity/color) in real time |
| `lighting` | `set_time_of_day` | `changes_world` | Map solar hours (`0..24`) to live `DirectionalLight` elevation, azimuth, and tint |
| `performance` | `get_perf_stats` | `read_only` | Rolling FPS, mean/p95/max frame ms, actor counts, physical/virtual memory |
| `jobs` | `job_status` | `read_only` | Poll or non-blocking await (`timeout_s`) an async slow-job result |
| `jobs` | `list_jobs` | `read_only` | List active and recently retained async jobs |
| `discovery` | `list_toolsets` | `read_only` | Compact grouped directory of toolsets, tools, and `tools_version` |
| `discovery` | `search_tools` | `read_only` | Search registered tools by keyword, toolset, or read/write kind |

---

## Security Model

`KAWNRuntimeMCP` is designed for **local developer workflows only** and fails closed on unsafe configurations:

1. **Loopback-only binding (`127.0.0.1` / `localhost`):** Refuses to start if Unreal's `HTTPServer.Listeners` config binds a non-loopback address (`bRequireLoopbackBind = true` by default).
2. **Host & Origin validation:** Rejects non-loopback `Host` headers (DNS rebinding guard) and non-loopback `Origin` headers (CSRF guard) with `HTTP 403`.
3. **Per-process 256-bit Bearer token:** Generated fresh on every launch, written only to `Saved/kawn-mcp-<pid>.json`, checked in constant time via `Authorization: Bearer <token>`, never logged, and never echoed in errors (`HTTP 401` on missing/invalid token).
4. **Explicit read/write gating:** Every tool declares `ReadOnly` or `ChangesWorld`. Disable all world mutations via Project Settings (`bAllowWriteTools = false`) or `-kawnmcpreadonly`.
5. **Safe actor destruction guard:** `destroy_actor` refuses to destroy actors not spawned through MCP unless both `bAllowDestroyNonSpawnedActors = true` in settings **and** `force: true` are passed explicitly.
6. **Runtime-only module boundary:** Links strictly standard Unreal Engine Runtime modules (`Core`, `CoreUObject`, `Engine`, `HTTPServer`, `Json`, `JsonUtilities`, `Projects`, `RenderCore`, `RHI`, `ImageWrapper`, `DeveloperSettings`). Zero Editor modules.

---

## Command-Line Flags

| Flag | Description |
|---|---|
| `-kawnmcpport=<N>` or `-mcpport=<N>` | Override default TCP port (`47800`) |
| `-kawnmcpreadonly` | Force read-only mode (refuses all `ChangesWorld` tools) |
| `-kawnmcpdisable` | Disable the MCP subsystem completely for this process |

---

## Release Scope (`v0.1.0` — Pure Apache-2.0 Source Release)

- **Included in this repository (`Apache-2.0`):** Complete `Plugins/KAWNRuntimeMCP/` UE 5.9 C++ Runtime plugin source (`18` files, `0` Editor dependencies), zero-dependency Python 3.10+ stdio bridge (`python/kawn_mcp_bridge.py`), `20`-test live smoke suite (`python/test_mcp_client.py`), and ready-to-use client configs for Claude Code, Codex, and Cursor.
- **Not included in `v0.1.0`:** **KAWN Engine** itself is currently in active development, and **Hegra 106** is our closed internal showcase world testing it. This initial open-source release ships strictly the clean, standalone `KAWNRuntimeMCP` plugin source so UE 5.9 developers can drop it directly into any project with zero proprietary dependencies or unsigned binaries.

---

## بالعربية (نظرة سريعة)

**إضافة `KAWNRuntimeMCP`** مشروع مفتوح المصدر (برخصة `Apache-2.0`) لـ **Unreal Engine 5.9** يتيح تشغيل خادم **Model Context Protocol (MCP)** **داخل اللعبة نفسها أثناء التشغيل (`-game` أو PIE أو النسخ النهائية `Shipping`)** — وليس داخل محرر Unreal فقط.

- **بدون أي اعتماد على المحرر:** إضافة من نوع `Runtime` بالكامل ولا تعتمد على `UnrealEd`، وتسمح لوكلاء الذكاء الاصطناعي مثل **Claude Code** و**Codex** و**Cursor** بفحص العالم الحي وتعديل الإضاءة والعناصر وقراءة الأداء أثناء التشغيل.
- **إعداد خلال 5 دقائق:** انسخ مجلد `Plugins/KAWNRuntimeMCP` إلى مشروعك في UE 5.9، فعّله في ملف `.uproject`، شغّل اللعبة بـ `-game -kawnmcpport=47800`، واربط العميل عبر جسر بايثون جاهز بدون مكتبات خارجية (`python/kawn_mcp_bridge.py`).
- **18 أداة جاهزة + توسعة بـ 5 أسطر C++:** تضم الإضافة 18 أداة عامة تعمل في أي مشروع UE 5.9 مباشرة، ويمكنك تسجيل أدوات لعبتك الخاصة عبر `UKawnMcpSubsystem::RegisterTool` (وهو الأسلوب نفسه الذي بُنيت عليه 301 أداة داخل عرضنا التجريبي «الحجر 106» في العلا لاختبار محرك **KAWN Engine** قيد التطوير).
- **أمان محلي مغلق افتراضياً:** يعمل على `127.0.0.1` فقط، مع تحقق `Host`/`Origin` (`HTTP 403`)، ورمز `Bearer` عشوائي (256-bit) لكل عملية في `Saved/kawn-mcp-<pid>.json` (`HTTP 401`)، ووضع قراءة فقط (`-kawnmcpreadonly`)، ومنع حذف العناصر الأصلية افتراضياً.
- **إصدار `v0.1.0` مفتوح المصدر بالكامل (كود نظيف بدون ملفات تنفيذية غير موقّعة):** يضم هذا المستودع كود إضافة `KAWNRuntimeMCP` بالكامل برخصة `Apache-2.0` وجسر بايثون ومجموعة اختبارات التحقق (`20/20`) لتشغيله مباشرة في أي مشروع UE 5.9 — بينما يظل محرك **KAWN Engine** نفسه قيد التطوير وعالم «الحجر 106» عرضاً داخلياً مغلقاً.

---

## Links & License

- **Website:** [playkawn.com](https://playkawn.com) *(KAWN — Saudi Arabia)*
- **Plugin License:** Licensed under the **Apache License, Version 2.0**. See [LICENSE](LICENSE).
