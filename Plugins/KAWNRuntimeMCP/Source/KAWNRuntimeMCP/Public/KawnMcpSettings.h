// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "KawnMcpSettings.generated.h"

/**
 * Runtime configuration for KAWN Runtime MCP (Project Settings -> Plugins -> KAWN Runtime MCP).
 * Command-line overrides: -kawnmcpport=<N>, -mcpport=<N>, -kawnmcpreadonly, -kawnmcpdisable.
 */
UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "KAWN Runtime MCP"))
class KAWNRUNTIMEMCP_API UKawnMcpSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UKawnMcpSettings();

	/** Enable the in-game MCP HTTP server inside authoritative game worlds. */
	UPROPERTY(Config, EditAnywhere, Category = "MCP|Server")
	bool bEnabled = true;

	/** Default localhost TCP port (overridden by -kawnmcpport=<N> or -mcpport=<N>). */
	UPROPERTY(Config, EditAnywhere, Category = "MCP|Server", meta = (ClampMin = "1", ClampMax = "65535"))
	int32 Port = 47800;

	/** Require Unreal's HTTPServer listener configuration to bind loopback (127.0.0.1 / localhost) only. */
	UPROPERTY(Config, EditAnywhere, Category = "MCP|Security")
	bool bRequireLoopbackBind = true;

	/** Allow tools marked EKawnMcpToolKind::ChangesWorld to execute. Disable for read-only telemetry mode. */
	UPROPERTY(Config, EditAnywhere, Category = "MCP|Security")
	bool bAllowWriteTools = true;

	/**
	 * When false (default), destroy_actor refuses to destroy actors that were not spawned by MCP.
	 * Even when true, callers must also pass force=true explicitly.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "MCP|Security")
	bool bAllowDestroyNonSpawnedActors = false;

	/** Maximum number of live actors created via spawn_actor tracked per world. */
	UPROPERTY(Config, EditAnywhere, Category = "MCP|Limits", meta = (ClampMin = "1", ClampMax = "4096"))
	int32 MaxSpawnedActors = 256;
};
