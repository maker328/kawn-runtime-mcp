// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "KawnMcpToolRegistry.h"
#include "KawnMcpTypes.h"
#include "KawnMcpSubsystem.generated.h"

class AActor;
class UWorld;
class FKawnMcpServer;

/**
 * GameInstanceSubsystem hosting the KAWN Runtime MCP server and extensible tool registry.
 *
 * Register custom runtime tools from any game module in 5 lines:
 *
 *   if (UKawnMcpSubsystem* Mcp = GetGameInstance()->GetSubsystem<UKawnMcpSubsystem>())
 *   {
 *       Mcp->RegisterTool(TEXT("my_tool"), TEXT("Describe my tool"), KawnMcpSchema::EmptyObject(),
 *           EKawnMcpToolKind::ReadOnly, [](const TSharedPtr<FJsonObject>& Args) {
 *               return FKawnMcpResult::TextResult(TEXT("hello from runtime"));
 *           });
 *   }
 */
UCLASS()
class KAWNRUNTIMEMCP_API UKawnMcpSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/** Direct access to the underlying tool registry and async job manager. */
	FKawnMcpToolRegistry& GetRegistry() { return Registry; }
	const FKawnMcpToolRegistry& GetRegistry() const { return Registry; }

	/** Register an asynchronous MCP tool handler on this running game instance. */
	bool RegisterTool(
		const FString& Name,
		const FString& Description,
		const TSharedPtr<FJsonObject>& InputSchema,
		EKawnMcpToolKind Kind,
		FKawnMcpToolHandler Handler,
		const FKawnMcpToolOptions& Options = FKawnMcpToolOptions());

	/** Convenience overload for synchronous custom game tools. */
	bool RegisterTool(
		const FString& Name,
		const FString& Description,
		const TSharedPtr<FJsonObject>& InputSchema,
		EKawnMcpToolKind Kind,
		FKawnMcpSyncHandler Handler,
		const FKawnMcpToolOptions& Options = FKawnMcpToolOptions());

	bool UnregisterTool(const FString& Name);

	int32 GetPort() const { return Port; }
	bool IsServerRunning() const;
	bool AllowsWriteTools() const { return bAllowWriteTools; }
	FString GetDiscoveryPath() const { return DiscoveryPath; }

	/** Track actors spawned through MCP so destroy_actor can enforce ownership safety. */
	void TrackSpawnedActor(AActor* Actor);
	bool IsMcpSpawnedActor(const AActor* Actor) const;
	int32 GetTrackedSpawnedActorCount() const;
	void PruneTrackedSpawnedActors();

	/** Rolling frame-time telemetry sampled by the subsystem ticker for get_perf_stats. */
	struct KAWNRUNTIMEMCP_API FPerfSnapshot
	{
		int32 SampleCount = 0;
		double LastFrameMs = 0.0;
		double MeanFrameMs = 0.0;
		double P95FrameMs = 0.0;
		double MaxFrameMs = 0.0;
		double EstimatedFps = 0.0;
	};
	FPerfSnapshot GetPerfSnapshot() const;

	static FString GetPluginVersion();

private:
	void StartForWorld(UWorld* World);
	void StopForWorld();
	void RecordFrameDelta(float DeltaSeconds);

	static constexpr int32 PerfWindowSize = 120;

	FTSTicker::FDelegateHandle LifecycleTicker;
	TWeakObjectPtr<UWorld> ActiveWorld;
	FKawnMcpToolRegistry Registry;
	TSharedPtr<FKawnMcpServer, ESPMode::ThreadSafe> Server;

	TArray<TWeakObjectPtr<AActor>> SpawnedActors;
	TArray<float> FrameTimeSamplesMs;
	int32 PerfWriteIndex = 0;

	int32 Port = 47800;
	bool bAllowWriteTools = true;
	bool bRequireLoopback = true;
	FString DiscoveryPath;
};

/** One-line convenience macro to register a synchronous runtime MCP tool on a UGameInstance*. */
#define KAWN_MCP_REGISTER_TOOL(GameInstancePtr, ToolName, ToolDesc, SchemaObj, ToolKind, LambdaBody) \
	do \
	{ \
		if (UGameInstance* _KawnGi = (GameInstancePtr)) \
		{ \
			if (UKawnMcpSubsystem* _KawnMcp = _KawnGi->GetSubsystem<UKawnMcpSubsystem>()) \
			{ \
				_KawnMcp->RegisterTool((ToolName), (ToolDesc), (SchemaObj), (ToolKind), (LambdaBody)); \
			} \
		} \
	} while (0)
