// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#include "KawnMcpSubsystem.h"
#include "KawnMcpBuiltinTools.h"
#include "KawnMcpServer.h"
#include "KawnMcpSettings.h"
#include "KawnRuntimeMcpModule.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreMisc.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	bool ParsePortOverride(const TCHAR* CommandLine, int32& OutPort)
	{
		FString PortArg;
		const bool bFound = FParse::Value(CommandLine, TEXT("kawnmcpport="), PortArg)
			|| FParse::Value(CommandLine, TEXT("mcpport="), PortArg);
		if (!bFound)
		{
			return false;
		}
		if (PortArg.IsEmpty() || PortArg.Len() > 5)
		{
			UE_LOG(LogKawnMcp, Error, TEXT("Invalid -kawnmcpport / -mcpport value '%s'."), *PortArg);
			OutPort = -1;
			return true;
		}
		for (const TCHAR Ch : PortArg)
		{
			if (Ch < TEXT('0') || Ch > TEXT('9'))
			{
				UE_LOG(LogKawnMcp, Error, TEXT("Non-numeric -kawnmcpport / -mcpport value '%s'."), *PortArg);
				OutPort = -1;
				return true;
			}
		}
		OutPort = FCString::Atoi(*PortArg);
		return true;
	}
}

bool UKawnMcpSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	if (IsRunningCommandlet() || Cast<UGameInstance>(Outer) == nullptr)
	{
		return false;
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("kawnmcpdisable")))
	{
		return false;
	}
	const UKawnMcpSettings* Settings = GetDefault<UKawnMcpSettings>();
	return Settings && Settings->bEnabled && Super::ShouldCreateSubsystem(Outer);
}

void UKawnMcpSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	if (IsRunningCommandlet() || !GetGameInstance())
	{
		return;
	}

	const UKawnMcpSettings* Settings = GetDefault<UKawnMcpSettings>();
	Port = Settings ? Settings->Port : 47800;
	bAllowWriteTools = Settings ? Settings->bAllowWriteTools : true;
	bRequireLoopback = Settings ? Settings->bRequireLoopbackBind : true;

	if (FParse::Param(FCommandLine::Get(), TEXT("kawnmcpreadonly")))
	{
		bAllowWriteTools = false;
	}

	int32 OverridePort = 0;
	if (ParsePortOverride(FCommandLine::Get(), OverridePort))
	{
		Port = OverridePort;
	}

	// Register built-in generic UE 5.9 runtime tools.
	KawnMcpBuiltinTools::RegisterAll(*this, Registry);

	if (Port < 1 || Port > 65535)
	{
		UE_LOG(LogKawnMcp, Error, TEXT("KAWNRuntimeMCP disabled: invalid port %d."), Port);
		return;
	}

	LifecycleTicker = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateWeakLambda(this, [this](float DeltaSeconds)
		{
			RecordFrameDelta(DeltaSeconds);
			UWorld* CurrentWorld = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
			if (ActiveWorld.Get() != CurrentWorld || !FKawnMcpServer::IsAuthoritativeGameWorld(CurrentWorld))
			{
				StopForWorld();
			}
			if (CurrentWorld && CurrentWorld->HasBegunPlay()
				&& FKawnMcpServer::IsAuthoritativeGameWorld(CurrentWorld) && !IsServerRunning())
			{
				StartForWorld(CurrentWorld);
			}
			return true;
		}));
}

void UKawnMcpSubsystem::Deinitialize()
{
	FTSTicker::RemoveTicker(LifecycleTicker);
	LifecycleTicker.Reset();
	StopForWorld();
	Registry.Reset();
	SpawnedActors.Empty();
	FrameTimeSamplesMs.Empty();
	Super::Deinitialize();
}

bool UKawnMcpSubsystem::RegisterTool(
	const FString& Name,
	const FString& Description,
	const TSharedPtr<FJsonObject>& InputSchema,
	EKawnMcpToolKind Kind,
	FKawnMcpToolHandler Handler,
	const FKawnMcpToolOptions& Options)
{
	return Registry.RegisterTool(Name, Description, InputSchema, Kind, MoveTemp(Handler), Options);
}

bool UKawnMcpSubsystem::RegisterTool(
	const FString& Name,
	const FString& Description,
	const TSharedPtr<FJsonObject>& InputSchema,
	EKawnMcpToolKind Kind,
	FKawnMcpSyncHandler Handler,
	const FKawnMcpToolOptions& Options)
{
	if (!Handler)
	{
		return false;
	}
	return Registry.RegisterTool(
		Name,
		Description,
		InputSchema,
		Kind,
		[SyncHandler = MoveTemp(Handler)](const TSharedPtr<FJsonObject>& Args, FKawnMcpRespond Respond)
		{
			Respond(SyncHandler(Args));
		},
		Options);
}

bool UKawnMcpSubsystem::UnregisterTool(const FString& Name)
{
	return Registry.UnregisterTool(Name);
}

bool UKawnMcpSubsystem::IsServerRunning() const
{
	return Server.IsValid() && Server->IsRunning();
}

void UKawnMcpSubsystem::StartForWorld(UWorld* World)
{
	if (!FKawnMcpServer::IsAuthoritativeGameWorld(World) || !World->HasBegunPlay() || IsServerRunning())
	{
		return;
	}

	ActiveWorld = World;
	SpawnedActors.Empty();
	Server = MakeShared<FKawnMcpServer, ESPMode::ThreadSafe>(Registry, GetGameInstance(), bAllowWriteTools, bRequireLoopback);
	if (!Server->Start(Port))
	{
		Server.Reset();
		ActiveWorld.Reset();
		return;
	}

	const FString SavedDir = FPaths::ProjectSavedDir();
	IFileManager::Get().MakeDirectory(*SavedDir, true);
	DiscoveryPath = FPaths::Combine(
		SavedDir,
		FString::Printf(TEXT("kawn-mcp-%u.json"), FPlatformProcess::GetCurrentProcessId()));

	if (!Server->WriteDiscoveryFile(DiscoveryPath))
	{
		UE_LOG(LogKawnMcp, Error, TEXT("MCP: failed to write discovery file %s."), *DiscoveryPath);
		Server->Stop();
		Server.Reset();
		ActiveWorld.Reset();
		return;
	}

	UE_LOG(LogKawnMcp, Log, TEXT("KAWNRuntimeMCP listening on http://127.0.0.1:%d/mcp (write_tools=%s, discovery=%s)"),
		Port, bAllowWriteTools ? TEXT("enabled") : TEXT("read-only"), *DiscoveryPath);
}

void UKawnMcpSubsystem::StopForWorld()
{
	ActiveWorld.Reset();
	if (Server.IsValid())
	{
		Server->Stop();
		Server.Reset();
	}

	if (!DiscoveryPath.IsEmpty())
	{
		FString FileText;
		TSharedPtr<FJsonObject> DiscoveryObj;
		if (FFileHelper::LoadFileToString(FileText, *DiscoveryPath)
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(FileText), DiscoveryObj)
			&& DiscoveryObj.IsValid())
		{
			double FilePid = 0.0;
			double FilePort = 0.0;
			if (DiscoveryObj->TryGetNumberField(TEXT("pid"), FilePid)
				&& DiscoveryObj->TryGetNumberField(TEXT("port"), FilePort)
				&& static_cast<uint32>(FilePid) == FPlatformProcess::GetCurrentProcessId()
				&& static_cast<int32>(FilePort) == Port)
			{
				IFileManager::Get().Delete(*DiscoveryPath, false, false, true);
			}
		}
		DiscoveryPath.Reset();
	}
}

void UKawnMcpSubsystem::TrackSpawnedActor(AActor* Actor)
{
	if (!Actor)
	{
		return;
	}
	PruneTrackedSpawnedActors();
	SpawnedActors.AddUnique(Actor);
}

bool UKawnMcpSubsystem::IsMcpSpawnedActor(const AActor* Actor) const
{
	if (!Actor)
	{
		return false;
	}
	for (const TWeakObjectPtr<AActor>& Weak : SpawnedActors)
	{
		if (Weak.Get() == Actor)
		{
			return true;
		}
	}
	return Actor->ActorHasTag(FName(TEXT("KAWN_MCP_SPAWNED")));
}

int32 UKawnMcpSubsystem::GetTrackedSpawnedActorCount() const
{
	int32 Count = 0;
	for (const TWeakObjectPtr<AActor>& Weak : SpawnedActors)
	{
		if (Weak.IsValid())
		{
			++Count;
		}
	}
	return Count;
}

void UKawnMcpSubsystem::PruneTrackedSpawnedActors()
{
	SpawnedActors.RemoveAll([](const TWeakObjectPtr<AActor>& Weak)
	{
		return !Weak.IsValid();
	});
}

void UKawnMcpSubsystem::RecordFrameDelta(float DeltaSeconds)
{
	if (!FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.0f)
	{
		return;
	}
	const float Ms = DeltaSeconds * 1000.0f;
	if (FrameTimeSamplesMs.Num() < PerfWindowSize)
	{
		FrameTimeSamplesMs.Add(Ms);
	}
	else
	{
		FrameTimeSamplesMs[PerfWriteIndex % PerfWindowSize] = Ms;
	}
	PerfWriteIndex = (PerfWriteIndex + 1) % PerfWindowSize;
}

UKawnMcpSubsystem::FPerfSnapshot UKawnMcpSubsystem::GetPerfSnapshot() const
{
	FPerfSnapshot Out;
	Out.SampleCount = FrameTimeSamplesMs.Num();
	if (Out.SampleCount == 0)
	{
		return Out;
	}

	const int32 LastIdx = (PerfWriteIndex + Out.SampleCount - 1) % Out.SampleCount;
	Out.LastFrameMs = FrameTimeSamplesMs[LastIdx];

	TArray<float> Sorted = FrameTimeSamplesMs;
	Sorted.Sort();

	double Sum = 0.0;
	for (const float Sample : Sorted)
	{
		Sum += Sample;
	}
	Out.MeanFrameMs = Sum / static_cast<double>(Out.SampleCount);
	const int32 P95Idx = FMath::Clamp(FMath::FloorToInt(0.95f * static_cast<float>(Out.SampleCount - 1)), 0, Out.SampleCount - 1);
	Out.P95FrameMs = Sorted[P95Idx];
	Out.MaxFrameMs = Sorted.Last();
	Out.EstimatedFps = Out.MeanFrameMs > 0.001 ? (1000.0 / Out.MeanFrameMs) : 0.0;
	return Out;
}

FString UKawnMcpSubsystem::GetPluginVersion()
{
	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("KAWNRuntimeMCP")))
	{
		return Plugin->GetDescriptor().VersionName;
	}
	return TEXT("0.1.0");
}
