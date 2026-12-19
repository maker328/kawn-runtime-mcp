// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#include "KawnMcpBuiltinTools.h"
#include "KawnMcpJobManager.h"
#include "KawnMcpSettings.h"
#include "KawnMcpSubsystem.h"
#include "KawnMcpToolRegistry.h"
#include "KawnMcpTypes.h"

#include "Camera/CameraActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/LightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/Ticker.h"
#include "Engine/DirectionalLight.h"
#include "Engine/GameInstance.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/PointLight.h"
#include "Engine/SpotLight.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/EngineVersion.h"

namespace
{
	constexpr double MaxCoordCm = 1000000.0;
	constexpr double MinScaleAxis = 0.001;
	constexpr double MaxScaleAxis = 1000.0;

	FString GetStringArg(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, const FString& Default = FString())
	{
		FString Value;
		if (Args.IsValid() && Args->TryGetStringField(Key, Value))
		{
			return Value;
		}
		return Default;
	}

	bool GetBoolArg(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, bool Default)
	{
		bool Value = Default;
		if (Args.IsValid())
		{
			Args->TryGetBoolField(Key, Value);
		}
		return Value;
	}

	int32 GetIntArg(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, int32 Default)
	{
		double Num = 0.0;
		if (Args.IsValid() && Args->TryGetNumberField(Key, Num) && FMath::IsFinite(Num))
		{
			return static_cast<int32>(FMath::RoundToInt(Num));
		}
		return Default;
	}

	bool TryParseVector3(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, FVector& OutVec, FString& OutError)
	{
		if (!Args.IsValid() || !Args->HasField(Key))
		{
			return false;
		}

		const TSharedPtr<FJsonValue> Field = Args->TryGetField(Key);
		double X = 0.0, Y = 0.0, Z = 0.0;
		if (Field.IsValid() && Field->Type == EJson::Array)
		{
			const TArray<TSharedPtr<FJsonValue>>& Arr = Field->AsArray();
			if (Arr.Num() != 3 || !Arr[0]->TryGetNumber(X) || !Arr[1]->TryGetNumber(Y) || !Arr[2]->TryGetNumber(Z))
			{
				OutError = FString::Printf(TEXT("Field '%s' must be an array of 3 numbers [x, y, z] or object {x, y, z}."), Key);
				return false;
			}
		}
		else if (Field.IsValid() && Field->Type == EJson::Object)
		{
			const TSharedPtr<FJsonObject> Obj = Field->AsObject();
			if (!Obj->TryGetNumberField(TEXT("x"), X)
				|| !Obj->TryGetNumberField(TEXT("y"), Y)
				|| !Obj->TryGetNumberField(TEXT("z"), Z))
			{
				OutError = FString::Printf(TEXT("Field '%s' object requires numeric x, y, z."), Key);
				return false;
			}
		}
		else
		{
			OutError = FString::Printf(TEXT("Field '%s' must be [x, y, z] or {x, y, z}."), Key);
			return false;
		}

		if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z))
		{
			OutError = FString::Printf(TEXT("Field '%s' contains non-finite values."), Key);
			return false;
		}
		OutVec = FVector(X, Y, Z);
		return true;
	}

	bool TryParseRotator(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, FRotator& OutRot, FString& OutError)
	{
		if (!Args.IsValid() || !Args->HasField(Key))
		{
			return false;
		}

		const TSharedPtr<FJsonValue> Field = Args->TryGetField(Key);
		double Pitch = 0.0, Yaw = 0.0, Roll = 0.0;
		if (Field.IsValid() && Field->Type == EJson::Array)
		{
			const TArray<TSharedPtr<FJsonValue>>& Arr = Field->AsArray();
			if (Arr.Num() != 3 || !Arr[0]->TryGetNumber(Pitch) || !Arr[1]->TryGetNumber(Yaw) || !Arr[2]->TryGetNumber(Roll))
			{
				OutError = FString::Printf(TEXT("Field '%s' must be [pitch, yaw, roll] or {pitch, yaw, roll}."), Key);
				return false;
			}
		}
		else if (Field.IsValid() && Field->Type == EJson::Object)
		{
			const TSharedPtr<FJsonObject> Obj = Field->AsObject();
			Obj->TryGetNumberField(TEXT("pitch"), Pitch);
			Obj->TryGetNumberField(TEXT("yaw"), Yaw);
			Obj->TryGetNumberField(TEXT("roll"), Roll);
		}
		else
		{
			OutError = FString::Printf(TEXT("Field '%s' must be [pitch, yaw, roll] or {pitch, yaw, roll}."), Key);
			return false;
		}

		if (!FMath::IsFinite(Pitch) || !FMath::IsFinite(Yaw) || !FMath::IsFinite(Roll))
		{
			OutError = FString::Printf(TEXT("Field '%s' contains non-finite values."), Key);
			return false;
		}
		OutRot = FRotator(Pitch, Yaw, Roll);
		return true;
	}

	bool IsLocationWithinBounds(const FVector& Loc)
	{
		return FMath::Abs(Loc.X) <= MaxCoordCm && FMath::Abs(Loc.Y) <= MaxCoordCm && FMath::Abs(Loc.Z) <= MaxCoordCm;
	}

	bool IsScaleWithinBounds(const FVector& Scale)
	{
		return FMath::Abs(Scale.X) >= MinScaleAxis && FMath::Abs(Scale.X) <= MaxScaleAxis
			&& FMath::Abs(Scale.Y) >= MinScaleAxis && FMath::Abs(Scale.Y) <= MaxScaleAxis
			&& FMath::Abs(Scale.Z) >= MinScaleAxis && FMath::Abs(Scale.Z) <= MaxScaleAxis;
	}

	TArray<TSharedPtr<FJsonValue>> VecToJsonArray(const FVector& Vec)
	{
		return {
			MakeShared<FJsonValueNumber>(Vec.X),
			MakeShared<FJsonValueNumber>(Vec.Y),
			MakeShared<FJsonValueNumber>(Vec.Z)
		};
	}

	TArray<TSharedPtr<FJsonValue>> RotToJsonArray(const FRotator& Rot)
	{
		return {
			MakeShared<FJsonValueNumber>(Rot.Pitch),
			MakeShared<FJsonValueNumber>(Rot.Yaw),
			MakeShared<FJsonValueNumber>(Rot.Roll)
		};
	}

	FString NetModeToString(ENetMode Mode)
	{
		switch (Mode)
		{
		case NM_Standalone: return TEXT("standalone");
		case NM_DedicatedServer: return TEXT("dedicated_server");
		case NM_ListenServer: return TEXT("listen_server");
		case NM_Client: return TEXT("client");
		default: return TEXT("unknown");
		}
	}

	FString MobilityToString(EComponentMobility::Type Mobility)
	{
		switch (Mobility)
		{
		case EComponentMobility::Static: return TEXT("Static");
		case EComponentMobility::Stationary: return TEXT("Stationary");
		case EComponentMobility::Movable: return TEXT("Movable");
		default: return TEXT("Unknown");
		}
	}

	AActor* FindActorByName(UWorld* World, const FString& Name)
	{
		if (!World || Name.IsEmpty())
		{
			return nullptr;
		}
		AActor* CaseInsensitiveMatch = nullptr;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			if (!IsValid(Actor))
			{
				continue;
			}
			const FString ActorName = Actor->GetName();
			if (ActorName == Name)
			{
				return Actor;
			}
			if (!CaseInsensitiveMatch && ActorName.Equals(Name, ESearchCase::IgnoreCase))
			{
				CaseInsensitiveMatch = Actor;
			}
		}
		return CaseInsensitiveMatch;
	}

	TSharedPtr<FJsonObject> MakeActorSummary(const AActor* Actor, const UKawnMcpSubsystem* Subsystem, bool bDetailed)
	{
		TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("name"), Actor->GetName());
		Json->SetStringField(TEXT("class"), Actor->GetClass()->GetName());
		Json->SetArrayField(TEXT("location"), VecToJsonArray(Actor->GetActorLocation()));
		Json->SetArrayField(TEXT("rotation"), RotToJsonArray(Actor->GetActorRotation()));
		Json->SetArrayField(TEXT("scale"), VecToJsonArray(Actor->GetActorScale3D()));
		Json->SetBoolField(TEXT("hidden"), Actor->IsHidden());
		Json->SetBoolField(TEXT("mcp_spawned"), Subsystem ? Subsystem->IsMcpSpawnedActor(Actor) : false);

		TArray<TSharedPtr<FJsonValue>> Tags;
		for (const FName& Tag : Actor->Tags)
		{
			Tags.Add(MakeShared<FJsonValueString>(Tag.ToString()));
		}
		Json->SetArrayField(TEXT("tags"), Tags);

		if (bDetailed)
		{
			Json->SetStringField(TEXT("class_path"), Actor->GetClass()->GetPathName());
			FVector BoundsOrigin = FVector::ZeroVector;
			FVector BoundsExtent = FVector::ZeroVector;
			Actor->GetActorBounds(false, BoundsOrigin, BoundsExtent);
			Json->SetArrayField(TEXT("bounds_origin"), VecToJsonArray(BoundsOrigin));
			Json->SetArrayField(TEXT("bounds_extent"), VecToJsonArray(BoundsExtent));

			TArray<TSharedPtr<FJsonValue>> CompArr;
			for (const UActorComponent* Comp : Actor->GetComponents())
			{
				if (!IsValid(Comp))
				{
					continue;
				}
				TSharedPtr<FJsonObject> CompObj = MakeShared<FJsonObject>();
				CompObj->SetStringField(TEXT("name"), Comp->GetName());
				CompObj->SetStringField(TEXT("class"), Comp->GetClass()->GetName());
				if (const USceneComponent* SceneComp = Cast<USceneComponent>(Comp))
				{
					CompObj->SetStringField(TEXT("mobility"), MobilityToString(SceneComp->Mobility));
				}
				CompArr.Add(MakeShared<FJsonValueObject>(CompObj));
			}
			Json->SetArrayField(TEXT("components"), CompArr);
		}
		return Json;
	}

	UClass* ResolveSpawnableClass(const FString& ClassSpec, FString& OutError)
	{
		if (ClassSpec.Equals(TEXT("StaticMeshActor"), ESearchCase::IgnoreCase))
		{
			return AStaticMeshActor::StaticClass();
		}
		if (ClassSpec.Equals(TEXT("PointLight"), ESearchCase::IgnoreCase))
		{
			return APointLight::StaticClass();
		}
		if (ClassSpec.Equals(TEXT("SpotLight"), ESearchCase::IgnoreCase))
		{
			return ASpotLight::StaticClass();
		}
		if (ClassSpec.Equals(TEXT("DirectionalLight"), ESearchCase::IgnoreCase))
		{
			return ADirectionalLight::StaticClass();
		}
		if (ClassSpec.Equals(TEXT("CameraActor"), ESearchCase::IgnoreCase))
		{
			return ACameraActor::StaticClass();
		}
		if (ClassSpec.Equals(TEXT("Actor"), ESearchCase::IgnoreCase))
		{
			return AActor::StaticClass();
		}

		// Allow explicit Unreal class paths (e.g. /Script/Engine.StaticMeshActor or /Game/BP_Foo.BP_Foo_C)
		if (ClassSpec.StartsWith(TEXT("/Script/")) || ClassSpec.StartsWith(TEXT("/Game/")) || ClassSpec.StartsWith(TEXT("/Engine/")))
		{
			UClass* Loaded = LoadClass<AActor>(nullptr, *ClassSpec);
			if (!Loaded)
			{
				OutError = FString::Printf(TEXT("Could not load AActor class from path '%s'."), *ClassSpec);
				return nullptr;
			}
			if (Loaded->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated))
			{
				OutError = FString::Printf(TEXT("Class '%s' is abstract or deprecated and cannot be spawned."), *ClassSpec);
				return nullptr;
			}
			return Loaded;
		}

		OutError = FString::Printf(
			TEXT("Unsupported actor class '%s'. Use StaticMeshActor, PointLight, SpotLight, DirectionalLight, CameraActor, Actor, or an explicit /Script/ or /Game/ class path."),
			*ClassSpec);
		return nullptr;
	}

	ADirectionalLight* FindDirectionalLight(UWorld* World, const FString& OptionalActorName)
	{
		if (!World)
		{
			return nullptr;
		}
		if (!OptionalActorName.IsEmpty())
		{
			return Cast<ADirectionalLight>(FindActorByName(World, OptionalActorName));
		}
		for (TActorIterator<ADirectionalLight> It(World); It; ++It)
		{
			if (IsValid(*It))
			{
				return *It;
			}
		}
		return nullptr;
	}

	bool TryParseColorRgb(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, FLinearColor& OutColor, FString& OutError)
	{
		if (!Args.IsValid() || !Args->HasField(Key))
		{
			return false;
		}
		const TSharedPtr<FJsonValue> Field = Args->TryGetField(Key);
		if (!Field.IsValid() || Field->Type != EJson::Array)
		{
			OutError = FString::Printf(TEXT("Field '%s' must be an array of 3 numbers [r, g, b] in 0..1."), Key);
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>& Arr = Field->AsArray();
		double R = 1.0, G = 1.0, B = 1.0;
		if (Arr.Num() != 3 || !Arr[0]->TryGetNumber(R) || !Arr[1]->TryGetNumber(G) || !Arr[2]->TryGetNumber(B)
			|| !FMath::IsFinite(R) || !FMath::IsFinite(G) || !FMath::IsFinite(B))
		{
			OutError = FString::Printf(TEXT("Field '%s' must contain 3 finite RGB numbers in 0..1."), Key);
			return false;
		}
		OutColor = FLinearColor(
			FMath::Clamp(static_cast<float>(R), 0.0f, 1.0f),
			FMath::Clamp(static_cast<float>(G), 0.0f, 1.0f),
			FMath::Clamp(static_cast<float>(B), 0.0f, 1.0f),
			1.0f);
		return true;
	}
}

namespace KawnMcpBuiltinTools
{
	void RegisterAll(UKawnMcpSubsystem& Subsystem, FKawnMcpToolRegistry& Registry)
	{
		const TWeakObjectPtr<UKawnMcpSubsystem> WeakSub(&Subsystem);

		// 1. ping (core)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("core");
			Subsystem.RegisterTool(
				TEXT("ping"),
				TEXT("Verify the KAWN Runtime MCP game-thread dispatcher is alive."),
				KawnMcpSchema::EmptyObject(),
				EKawnMcpToolKind::ReadOnly,
				[](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("reply"), TEXT("pong"));
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 2. world_info (world)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("world");
			Subsystem.RegisterTool(
				TEXT("world_info"),
				TEXT("Return active map name, world time, actor count, player location, engine version, plugin version, and MCP server state."),
				KawnMcpSchema::EmptyObject(),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UGameInstance* GI = Sub ? Sub->GetGameInstance() : nullptr;
					UWorld* World = GI ? GI->GetWorld() : nullptr;
					if (!Sub || !GI || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					int32 ActorCount = 0;
					for (TActorIterator<AActor> It(World); It; ++It)
					{
						if (IsValid(*It))
						{
							++ActorCount;
						}
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("map_name"), World->GetMapName());
					Out->SetNumberField(TEXT("world_time_s"), World->GetTimeSeconds());
					Out->SetNumberField(TEXT("actor_count"), ActorCount);
					Out->SetNumberField(TEXT("mcp_spawned_count"), Sub->GetTrackedSpawnedActorCount());
					Out->SetStringField(TEXT("net_mode"), NetModeToString(World->GetNetMode()));
					Out->SetStringField(TEXT("engine_version"), FEngineVersion::Current().ToString());
					Out->SetStringField(TEXT("plugin_version"), UKawnMcpSubsystem::GetPluginVersion());
					Out->SetNumberField(TEXT("port"), Sub->GetPort());
					Out->SetBoolField(TEXT("allow_write_tools"), Sub->AllowsWriteTools());

					Out->SetField(TEXT("player_location_cm"), MakeShared<FJsonValueNull>());
					Out->SetField(TEXT("player_location_m"), MakeShared<FJsonValueNull>());
					if (const APlayerController* PC = GI->GetFirstLocalPlayerController())
					{
						if (const APawn* Pawn = PC->GetPawn())
						{
							const FVector LocCm = Pawn->GetActorLocation();
							Out->SetArrayField(TEXT("player_location_cm"), VecToJsonArray(LocCm));
							Out->SetArrayField(TEXT("player_location_m"), VecToJsonArray(LocCm / 100.0));
						}
					}
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 3. list_levels (world)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("world");
			Subsystem.RegisterTool(
				TEXT("list_levels"),
				TEXT("List the persistent level and all streaming levels with loaded/visible flags."),
				KawnMcpSchema::EmptyObject(),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("persistent_level"), World->GetMapName());
					if (World->PersistentLevel)
					{
						Out->SetNumberField(TEXT("persistent_actor_count"), World->PersistentLevel->Actors.Num());
					}

					TArray<TSharedPtr<FJsonValue>> StreamingArr;
					for (const ULevelStreaming* Stream : World->GetStreamingLevels())
					{
						if (!Stream)
						{
							continue;
						}
						TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
						Row->SetStringField(TEXT("package"), Stream->GetWorldAssetPackageName());
						Row->SetBoolField(TEXT("loaded"), Stream->IsLevelLoaded());
						Row->SetBoolField(TEXT("visible"), Stream->IsLevelVisible());
						StreamingArr.Add(MakeShared<FJsonValueObject>(Row));
					}
					Out->SetArrayField(TEXT("streaming_levels"), StreamingArr);
					Out->SetNumberField(TEXT("streaming_count"), StreamingArr.Num());
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 4. list_actors (actors)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("actors");
			Subsystem.RegisterTool(
				TEXT("list_actors"),
				TEXT("List actors in the active world with optional class, name, tag, or mcp_spawned_only filters and offset/limit pagination."),
				KawnMcpSchema::FromPropertiesJson(TEXT(R"({
					"class": {"type": "string", "description": "Case-insensitive substring match against actor class name."},
					"name": {"type": "string", "description": "Case-insensitive substring match against actor object name."},
					"tag": {"type": "string", "description": "Exact actor tag filter."},
					"mcp_spawned_only": {"type": "boolean", "default": false},
					"offset": {"type": "integer", "minimum": 0, "default": 0},
					"limit": {"type": "integer", "minimum": 1, "maximum": 200, "default": 50}
				})")),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!Sub || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					const FString ClassFilter = GetStringArg(Args, TEXT("class"));
					const FString NameFilter = GetStringArg(Args, TEXT("name"));
					const FString TagFilter = GetStringArg(Args, TEXT("tag"));
					const bool bSpawnedOnly = GetBoolArg(Args, TEXT("mcp_spawned_only"), false);
					const int32 Offset = FMath::Max(0, GetIntArg(Args, TEXT("offset"), 0));
					const int32 Limit = FMath::Clamp(GetIntArg(Args, TEXT("limit"), 50), 1, 200);
					const FName TagFName = TagFilter.IsEmpty() ? NAME_None : FName(*TagFilter);

					TArray<AActor*> Matched;
					for (TActorIterator<AActor> It(World); It; ++It)
					{
						AActor* Actor = *It;
						if (!IsValid(Actor))
						{
							continue;
						}
						if (bSpawnedOnly && !Sub->IsMcpSpawnedActor(Actor))
						{
							continue;
						}
						if (!ClassFilter.IsEmpty() && !Actor->GetClass()->GetName().Contains(ClassFilter, ESearchCase::IgnoreCase))
						{
							continue;
						}
						if (!NameFilter.IsEmpty() && !Actor->GetName().Contains(NameFilter, ESearchCase::IgnoreCase))
						{
							continue;
						}
						if (TagFName != NAME_None && !Actor->ActorHasTag(TagFName))
						{
							continue;
						}
						Matched.Add(Actor);
					}

					Matched.Sort([](const AActor& A, const AActor& B) { return A.GetName() < B.GetName(); });

					TArray<TSharedPtr<FJsonValue>> Page;
					const int32 End = FMath::Min(Matched.Num(), Offset + Limit);
					for (int32 Index = Offset; Index < End; ++Index)
					{
						Page.Add(MakeShared<FJsonValueObject>(MakeActorSummary(Matched[Index], Sub, false)));
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetNumberField(TEXT("total"), Matched.Num());
					Out->SetNumberField(TEXT("offset"), Offset);
					Out->SetNumberField(TEXT("limit"), Limit);
					Out->SetBoolField(TEXT("has_more"), End < Matched.Num());
					Out->SetArrayField(TEXT("actors"), Page);
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 5. get_actor (actors)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("actors");
			Subsystem.RegisterTool(
				TEXT("get_actor"),
				TEXT("Inspect a single actor by name: class, transform, bounds, visibility, tags, and component summary."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({"name": {"type": "string", "minLength": 1, "description": "Actor object name."}})"),
					TEXT(R"(["name"])")),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!Sub || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}
					const FString Name = GetStringArg(Args, TEXT("name"));
					AActor* Actor = FindActorByName(World, Name);
					if (!Actor)
					{
						return FKawnMcpResult::Error(FString::Printf(TEXT("Actor not found: '%s'."), *Name));
					}
					return FKawnMcpResult::JsonResult(MakeActorSummary(Actor, Sub, true));
				},
				Opts);
		}

		// 6. set_actor_transform (actors)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("actors");
			Subsystem.RegisterTool(
				TEXT("set_actor_transform"),
				TEXT("Update an actor's location (cm), rotation (pitch, yaw, roll degrees), and/or 3D scale in the running world."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"name": {"type": "string", "minLength": 1},
						"location": {"description": "Target world location in cm: [x, y, z] or {x, y, z}."},
						"rotation": {"description": "Target world rotation in degrees: [pitch, yaw, roll] or {pitch, yaw, roll}."},
						"scale": {"description": "Target 3D scale: [x, y, z] or {x, y, z}."},
						"sweep": {"type": "boolean", "default": false},
						"teleport": {"type": "boolean", "default": true},
						"mark_movable": {"type": "boolean", "default": true, "description": "Set root component mobility to Movable if Static."}
					})"),
					TEXT(R"(["name"])")),
				EKawnMcpToolKind::ChangesWorld,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!Sub || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					const FString Name = GetStringArg(Args, TEXT("name"));
					AActor* Actor = FindActorByName(World, Name);
					if (!Actor)
					{
						return FKawnMcpResult::Error(FString::Printf(TEXT("Actor not found: '%s'."), *Name));
					}

					const bool bHasLoc = Args.IsValid() && Args->HasField(TEXT("location"));
					const bool bHasRot = Args.IsValid() && Args->HasField(TEXT("rotation"));
					const bool bHasScale = Args.IsValid() && Args->HasField(TEXT("scale"));
					if (!bHasLoc && !bHasRot && !bHasScale)
					{
						return FKawnMcpResult::Error(TEXT("Provide at least one of location, rotation, or scale."));
					}

					FString ParseErr;
					FVector NewLoc = Actor->GetActorLocation();
					FRotator NewRot = Actor->GetActorRotation();
					FVector NewScale = Actor->GetActorScale3D();

					if (bHasLoc)
					{
						if (!TryParseVector3(Args, TEXT("location"), NewLoc, ParseErr))
						{
							return FKawnMcpResult::Error(ParseErr);
						}
						if (!IsLocationWithinBounds(NewLoc))
						{
							return FKawnMcpResult::Error(TEXT("location coordinates exceed safe world bounds (+/- 1,000,000 cm)."));
						}
					}
					if (bHasRot && !TryParseRotator(Args, TEXT("rotation"), NewRot, ParseErr))
					{
						return FKawnMcpResult::Error(ParseErr);
					}
					if (bHasScale)
					{
						if (!TryParseVector3(Args, TEXT("scale"), NewScale, ParseErr))
						{
							return FKawnMcpResult::Error(ParseErr);
						}
						if (!IsScaleWithinBounds(NewScale))
						{
							return FKawnMcpResult::Error(TEXT("scale axes must be within [0.001, 1000.0]."));
						}
					}

					if (GetBoolArg(Args, TEXT("mark_movable"), true))
					{
						if (USceneComponent* Root = Actor->GetRootComponent())
						{
							if (Root->Mobility != EComponentMobility::Movable)
							{
								Root->SetMobility(EComponentMobility::Movable);
							}
						}
					}

					const bool bSweep = GetBoolArg(Args, TEXT("sweep"), false);
					const ETeleportType Teleport = GetBoolArg(Args, TEXT("teleport"), true)
						? ETeleportType::TeleportPhysics : ETeleportType::None;

					if (bHasLoc && bHasRot)
					{
						Actor->SetActorLocationAndRotation(NewLoc, NewRot, bSweep, nullptr, Teleport);
					}
					else if (bHasLoc)
					{
						Actor->SetActorLocation(NewLoc, bSweep, nullptr, Teleport);
					}
					else if (bHasRot)
					{
						Actor->SetActorRotation(NewRot, Teleport);
					}
					if (bHasScale)
					{
						Actor->SetActorScale3D(NewScale);
					}

					return FKawnMcpResult::JsonResult(MakeActorSummary(Actor, Sub, false));
				},
				Opts);
		}

		// 7. set_actor_visibility (actors)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("actors");
			Subsystem.RegisterTool(
				TEXT("set_actor_visibility"),
				TEXT("Show or hide an actor in the running game (SetActorHiddenInGame)."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"name": {"type": "string", "minLength": 1},
						"visible": {"type": "boolean"},
						"propagate_to_children": {"type": "boolean", "default": false}
					})"),
					TEXT(R"(["name", "visible"])")),
				EKawnMcpToolKind::ChangesWorld,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!Sub || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					const FString Name = GetStringArg(Args, TEXT("name"));
					AActor* Actor = FindActorByName(World, Name);
					if (!Actor)
					{
						return FKawnMcpResult::Error(FString::Printf(TEXT("Actor not found: '%s'."), *Name));
					}

					bool bVisible = true;
					if (!Args.IsValid() || !Args->TryGetBoolField(TEXT("visible"), bVisible))
					{
						return FKawnMcpResult::Error(TEXT("Boolean field 'visible' is required."));
					}

					Actor->SetActorHiddenInGame(!bVisible);
					if (GetBoolArg(Args, TEXT("propagate_to_children"), false))
					{
						TArray<AActor*> Attached;
						Actor->GetAttachedActors(Attached);
						for (AActor* Child : Attached)
						{
							if (IsValid(Child))
							{
								Child->SetActorHiddenInGame(!bVisible);
							}
						}
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("name"), Actor->GetName());
					Out->SetBoolField(TEXT("visible"), !Actor->IsHidden());
					Out->SetBoolField(TEXT("hidden"), Actor->IsHidden());
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 8. spawn_actor (actors)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("actors");
			Opts.bAdditiveOnly = true;
			Subsystem.RegisterTool(
				TEXT("spawn_actor"),
				TEXT("Spawn a runtime actor (StaticMeshActor, PointLight, SpotLight, DirectionalLight, CameraActor, Actor, or Blueprint class path) with optional static mesh, transform, tags, and light properties."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"class": {"type": "string", "minLength": 1, "description": "StaticMeshActor, PointLight, SpotLight, DirectionalLight, CameraActor, Actor, or /Script/... or /Game/... class path."},
						"location": {"description": "World location in cm: [x, y, z] or {x, y, z}. Default [0, 0, 0]."},
						"rotation": {"description": "World rotation in degrees: [pitch, yaw, roll] or {pitch, yaw, roll}. Default [0, 0, 0]."},
						"scale": {"description": "World 3D scale: [x, y, z] or {x, y, z}. Default [1, 1, 1]."},
						"static_mesh": {"type": "string", "description": "Optional UStaticMesh asset path for StaticMeshActor (e.g. /Engine/BasicShapes/Cube.Cube)."},
						"tag": {"type": "string", "description": "Optional single actor tag."},
						"tags": {"type": "array", "items": {"type": "string"}, "description": "Optional list of actor tags."},
						"intensity": {"type": "number", "description": "Optional light intensity for spawned light actors."},
						"color_rgb": {"type": "array", "items": {"type": "number"}, "description": "Optional [r, g, b] color in 0..1 for spawned light actors."}
					})"),
					TEXT(R"(["class"])")),
				EKawnMcpToolKind::ChangesWorld,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!Sub || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					Sub->PruneTrackedSpawnedActors();
					const UKawnMcpSettings* Settings = GetDefault<UKawnMcpSettings>();
					const int32 MaxAllowed = Settings ? Settings->MaxSpawnedActors : 256;
					if (Sub->GetTrackedSpawnedActorCount() >= MaxAllowed)
					{
						return FKawnMcpResult::Error(FString::Printf(
							TEXT("Spawn limit reached (%d live MCP-spawned actors). Destroy unused actors first."), MaxAllowed));
					}

					const FString ClassSpec = GetStringArg(Args, TEXT("class"));
					FString ClassErr;
					UClass* ActorClass = ResolveSpawnableClass(ClassSpec, ClassErr);
					if (!ActorClass)
					{
						return FKawnMcpResult::Error(ClassErr);
					}

					FString ParseErr;
					FVector Location = FVector::ZeroVector;
					FRotator Rotation = FRotator::ZeroRotator;
					FVector Scale = FVector::OneVector;

					if (Args.IsValid() && Args->HasField(TEXT("location")))
					{
						if (!TryParseVector3(Args, TEXT("location"), Location, ParseErr))
						{
							return FKawnMcpResult::Error(ParseErr);
						}
						if (!IsLocationWithinBounds(Location))
						{
							return FKawnMcpResult::Error(TEXT("location exceeds safe world bounds (+/- 1,000,000 cm)."));
						}
					}
					if (Args.IsValid() && Args->HasField(TEXT("rotation")))
					{
						if (!TryParseRotator(Args, TEXT("rotation"), Rotation, ParseErr))
						{
							return FKawnMcpResult::Error(ParseErr);
						}
					}
					if (Args.IsValid() && Args->HasField(TEXT("scale")))
					{
						if (!TryParseVector3(Args, TEXT("scale"), Scale, ParseErr))
						{
							return FKawnMcpResult::Error(ParseErr);
						}
						if (!IsScaleWithinBounds(Scale))
						{
							return FKawnMcpResult::Error(TEXT("scale axes must be within [0.001, 1000.0]."));
						}
					}

					const FString MeshPath = GetStringArg(Args, TEXT("static_mesh"));
					UStaticMesh* MeshAsset = nullptr;
					if (!MeshPath.IsEmpty())
					{
						MeshAsset = LoadObject<UStaticMesh>(nullptr, *MeshPath);
						if (!MeshAsset)
						{
							return FKawnMcpResult::Error(FString::Printf(TEXT("Could not load static_mesh '%s'."), *MeshPath));
						}
					}

					FLinearColor LightColor = FLinearColor::White;
					const bool bHasColor = Args.IsValid() && Args->HasField(TEXT("color_rgb"));
					if (bHasColor && !TryParseColorRgb(Args, TEXT("color_rgb"), LightColor, ParseErr))
					{
						return FKawnMcpResult::Error(ParseErr);
					}

					FActorSpawnParameters SpawnParams;
					SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
					const FTransform SpawnTransform(Rotation, Location, Scale);
					AActor* Spawned = World->SpawnActor<AActor>(ActorClass, SpawnTransform, SpawnParams);
					if (!IsValid(Spawned))
					{
						return FKawnMcpResult::Error(FString::Printf(TEXT("Failed to spawn actor of class '%s'."), *ActorClass->GetName()));
					}

					if (USceneComponent* Root = Spawned->GetRootComponent())
					{
						Root->SetMobility(EComponentMobility::Movable);
					}
					Spawned->SetActorScale3D(Scale);

					if (MeshAsset)
					{
						if (AStaticMeshActor* MeshActor = Cast<AStaticMeshActor>(Spawned))
						{
							if (UStaticMeshComponent* MeshComp = MeshActor->GetStaticMeshComponent())
							{
								MeshComp->SetMobility(EComponentMobility::Movable);
								MeshComp->SetStaticMesh(MeshAsset);
							}
						}
					}

					if (ULightComponent* LightComp = Spawned->FindComponentByClass<ULightComponent>())
					{
						LightComp->SetMobility(EComponentMobility::Movable);
						double Intensity = 0.0;
						if (Args.IsValid() && Args->TryGetNumberField(TEXT("intensity"), Intensity) && FMath::IsFinite(Intensity) && Intensity >= 0.0)
						{
							LightComp->SetIntensity(static_cast<float>(Intensity));
						}
						if (bHasColor)
						{
							LightComp->SetLightColor(LightColor);
						}
					}

					Spawned->Tags.AddUnique(FName(TEXT("KAWN_MCP_SPAWNED")));
					const FString SingleTag = GetStringArg(Args, TEXT("tag"));
					if (!SingleTag.IsEmpty())
					{
						Spawned->Tags.AddUnique(FName(*SingleTag));
					}
					const TArray<TSharedPtr<FJsonValue>>* TagValues = nullptr;
					if (Args.IsValid() && Args->TryGetArrayField(TEXT("tags"), TagValues) && TagValues)
					{
						for (const TSharedPtr<FJsonValue>& Val : *TagValues)
						{
							FString TagStr;
							if (Val.IsValid() && Val->TryGetString(TagStr) && !TagStr.IsEmpty())
							{
								Spawned->Tags.AddUnique(FName(*TagStr));
							}
						}
					}

					Sub->TrackSpawnedActor(Spawned);
					return FKawnMcpResult::JsonResult(MakeActorSummary(Spawned, Sub, false));
				},
				Opts);
		}

		// 9. destroy_actor (actors)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("actors");
			Subsystem.RegisterTool(
				TEXT("destroy_actor"),
				TEXT("Destroy an actor in the running world. By default only MCP-spawned actors can be destroyed unless settings allow force=true."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"name": {"type": "string", "minLength": 1},
						"force": {"type": "boolean", "default": false, "description": "Required alongside UKawnMcpSettings::bAllowDestroyNonSpawnedActors to destroy non-MCP actors."}
					})"),
					TEXT(R"(["name"])")),
				EKawnMcpToolKind::ChangesWorld,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!Sub || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					const FString Name = GetStringArg(Args, TEXT("name"));
					AActor* Actor = FindActorByName(World, Name);
					if (!Actor)
					{
						return FKawnMcpResult::Error(FString::Printf(TEXT("Actor not found: '%s'."), *Name));
					}

					const bool bWasSpawned = Sub->IsMcpSpawnedActor(Actor);
					const bool bForce = GetBoolArg(Args, TEXT("force"), false);
					const UKawnMcpSettings* Settings = GetDefault<UKawnMcpSettings>();
					const bool bPermitNonSpawned = Settings && Settings->bAllowDestroyNonSpawnedActors;

					if (!bWasSpawned && !(bForce && bPermitNonSpawned))
					{
						return FKawnMcpResult::Error(FString::Printf(
							TEXT("Refused to destroy non-MCP actor '%s'. Only MCP-spawned actors are destroyable by default."), *Actor->GetName()));
					}

					const FString DestroyedName = Actor->GetName();
					const bool bDestroyed = Actor->Destroy();
					Sub->PruneTrackedSpawnedActors();

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("name"), DestroyedName);
					Out->SetBoolField(TEXT("destroyed"), bDestroyed);
					Out->SetBoolField(TEXT("was_mcp_spawned"), bWasSpawned);
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 10. get_player_state (player)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("player");
			Subsystem.RegisterTool(
				TEXT("get_player_state"),
				TEXT("Inspect the first local player controller and pawn transform, control rotation, and velocity."),
				KawnMcpSchema::EmptyObject(),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UGameInstance* GI = Sub ? Sub->GetGameInstance() : nullptr;
					if (!GI)
					{
						return FKawnMcpResult::Error(TEXT("Game instance unavailable."));
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					APlayerController* PC = GI->GetFirstLocalPlayerController();
					if (!PC)
					{
						Out->SetBoolField(TEXT("has_player"), false);
						return FKawnMcpResult::JsonResult(Out);
					}

					Out->SetBoolField(TEXT("has_player"), true);
					Out->SetStringField(TEXT("controller_class"), PC->GetClass()->GetName());
					Out->SetArrayField(TEXT("control_rotation"), RotToJsonArray(PC->GetControlRotation()));

					if (APawn* Pawn = PC->GetPawn())
					{
						const FVector Vel = Pawn->GetVelocity();
						Out->SetBoolField(TEXT("has_pawn"), true);
						Out->SetStringField(TEXT("pawn_name"), Pawn->GetName());
						Out->SetStringField(TEXT("pawn_class"), Pawn->GetClass()->GetName());
						Out->SetArrayField(TEXT("location"), VecToJsonArray(Pawn->GetActorLocation()));
						Out->SetArrayField(TEXT("rotation"), RotToJsonArray(Pawn->GetActorRotation()));
						Out->SetArrayField(TEXT("velocity"), VecToJsonArray(Vel));
						Out->SetNumberField(TEXT("speed_cm_s"), Vel.Size());
					}
					else
					{
						Out->SetBoolField(TEXT("has_pawn"), false);
					}
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 11. teleport_player (player)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("player");
			Subsystem.RegisterTool(
				TEXT("teleport_player"),
				TEXT("Teleport the first local player's pawn to a world location (cm) and optional rotation."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"location": {"description": "Target world location in cm: [x, y, z] or {x, y, z}."},
						"rotation": {"description": "Optional rotation in degrees: [pitch, yaw, roll] or {pitch, yaw, roll}."},
						"set_control_rotation": {"type": "boolean", "default": true}
					})"),
					TEXT(R"(["location"])")),
				EKawnMcpToolKind::ChangesWorld,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UGameInstance* GI = Sub ? Sub->GetGameInstance() : nullptr;
					APlayerController* PC = GI ? GI->GetFirstLocalPlayerController() : nullptr;
					APawn* Pawn = PC ? PC->GetPawn() : nullptr;
					if (!PC || !Pawn)
					{
						return FKawnMcpResult::Error(TEXT("No active local player pawn available to teleport."));
					}

					FString ParseErr;
					FVector TargetLoc = FVector::ZeroVector;
					if (!TryParseVector3(Args, TEXT("location"), TargetLoc, ParseErr))
					{
						return FKawnMcpResult::Error(ParseErr.IsEmpty() ? TEXT("location is required.") : ParseErr);
					}
					if (!IsLocationWithinBounds(TargetLoc))
					{
						return FKawnMcpResult::Error(TEXT("location exceeds safe world bounds (+/- 1,000,000 cm)."));
					}

					FRotator TargetRot = Pawn->GetActorRotation();
					const bool bHasRot = Args.IsValid() && Args->HasField(TEXT("rotation"));
					if (bHasRot && !TryParseRotator(Args, TEXT("rotation"), TargetRot, ParseErr))
					{
						return FKawnMcpResult::Error(ParseErr);
					}

					const bool bTeleported = Pawn->TeleportTo(TargetLoc, TargetRot, false, true);
					if (bHasRot && GetBoolArg(Args, TEXT("set_control_rotation"), true))
					{
						PC->SetControlRotation(TargetRot);
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetBoolField(TEXT("teleported"), bTeleported);
					Out->SetArrayField(TEXT("location"), VecToJsonArray(Pawn->GetActorLocation()));
					Out->SetArrayField(TEXT("rotation"), RotToJsonArray(Pawn->GetActorRotation()));
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 12. set_sun_angle (lighting)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("lighting");
			Subsystem.RegisterTool(
				TEXT("set_sun_angle"),
				TEXT("Rotate the active DirectionalLight (sun) in real time by pitch/yaw degrees, with optional intensity and RGB color."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"pitch": {"type": "number", "minimum": -180, "maximum": 180, "description": "Sun elevation pitch in degrees (negative points downward, e.g. -45)."},
						"yaw": {"type": "number", "minimum": -360, "maximum": 360, "description": "Sun azimuth yaw in degrees."},
						"roll": {"type": "number", "default": 0},
						"actor_name": {"type": "string", "description": "Optional specific DirectionalLight actor name."},
						"intensity": {"type": "number", "minimum": 0, "description": "Optional light intensity."},
						"color_rgb": {"type": "array", "items": {"type": "number"}, "description": "Optional [r, g, b] color in 0..1."},
						"mark_movable": {"type": "boolean", "default": true}
					})"),
					TEXT(R"(["pitch", "yaw"])")),
				EKawnMcpToolKind::ChangesWorld,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					double Pitch = 0.0, Yaw = 0.0, Roll = 0.0;
					if (!Args.IsValid() || !Args->TryGetNumberField(TEXT("pitch"), Pitch) || !Args->TryGetNumberField(TEXT("yaw"), Yaw)
						|| !FMath::IsFinite(Pitch) || !FMath::IsFinite(Yaw))
					{
						return FKawnMcpResult::Error(TEXT("Finite numeric pitch and yaw are required."));
					}
					Args->TryGetNumberField(TEXT("roll"), Roll);
					if (!FMath::IsFinite(Roll))
					{
						Roll = 0.0;
					}

					const FString TargetName = GetStringArg(Args, TEXT("actor_name"));
					ADirectionalLight* Sun = FindDirectionalLight(World, TargetName);
					if (!Sun)
					{
						return FKawnMcpResult::Error(TEXT("No DirectionalLight actor found in the active world. Spawn one with spawn_actor(class='DirectionalLight') first."));
					}

					FLinearColor LightColor = FLinearColor::White;
					FString ColorErr;
					const bool bHasColor = Args->HasField(TEXT("color_rgb"));
					if (bHasColor && !TryParseColorRgb(Args, TEXT("color_rgb"), LightColor, ColorErr))
					{
						return FKawnMcpResult::Error(ColorErr);
					}

					ULightComponent* LightComp = Sun->GetLightComponent();
					if (LightComp && GetBoolArg(Args, TEXT("mark_movable"), true) && LightComp->Mobility != EComponentMobility::Movable)
					{
						LightComp->SetMobility(EComponentMobility::Movable);
					}

					const FRotator NewRot(Pitch, Yaw, Roll);
					Sun->SetActorRotation(NewRot);

					if (LightComp)
					{
						double Intensity = 0.0;
						if (Args->TryGetNumberField(TEXT("intensity"), Intensity) && FMath::IsFinite(Intensity) && Intensity >= 0.0)
						{
							LightComp->SetIntensity(static_cast<float>(Intensity));
						}
						if (bHasColor)
						{
							LightComp->SetLightColor(LightColor);
						}
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("actor"), Sun->GetName());
					Out->SetArrayField(TEXT("rotation"), RotToJsonArray(Sun->GetActorRotation()));
					if (LightComp)
					{
						Out->SetNumberField(TEXT("intensity"), LightComp->Intensity);
						Out->SetStringField(TEXT("mobility"), MobilityToString(LightComp->Mobility));
					}
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 13. set_time_of_day (lighting)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("lighting");
			Subsystem.RegisterTool(
				TEXT("set_time_of_day"),
				TEXT("Set solar time of day (hours 0..24) by updating the running world's DirectionalLight elevation, azimuth, and optional sun color."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"hours": {"type": "number", "minimum": 0, "maximum": 24, "description": "Time of day in hours (6=sunrise, 12=noon, 17.5=golden hour, 18=sunset)."},
						"azimuth_yaw": {"type": "number", "default": 135, "description": "Compass azimuth offset in degrees."},
						"actor_name": {"type": "string", "description": "Optional specific DirectionalLight actor name."},
						"adjust_color": {"type": "boolean", "default": true, "description": "Adjust warm/daylight sun tint based on solar elevation."},
						"mark_movable": {"type": "boolean", "default": true}
					})"),
					TEXT(R"(["hours"])")),
				EKawnMcpToolKind::ChangesWorld,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					double Hours = 12.0;
					if (!Args.IsValid() || !Args->TryGetNumberField(TEXT("hours"), Hours)
						|| !FMath::IsFinite(Hours) || Hours < 0.0 || Hours > 24.0)
					{
						return FKawnMcpResult::Error(TEXT("hours must be a finite number in [0, 24]."));
					}

					double AzimuthYaw = 135.0;
					Args->TryGetNumberField(TEXT("azimuth_yaw"), AzimuthYaw);
					if (!FMath::IsFinite(AzimuthYaw))
					{
						AzimuthYaw = 135.0;
					}

					const FString TargetName = GetStringArg(Args, TEXT("actor_name"));
					ADirectionalLight* Sun = FindDirectionalLight(World, TargetName);
					if (!Sun)
					{
						return FKawnMcpResult::Error(TEXT("No DirectionalLight actor found in the active world."));
					}

					// Map 0..24 hours to solar elevation: 6h = 0 deg, 12h = 80 deg above horizon (pitch = -80), 18h = 0 deg.
					const double PhaseRad = ((Hours - 6.0) / 24.0) * 2.0 * PI;
					const double SinElev = FMath::Sin(PhaseRad);
					const double ElevationDeg = SinElev * 80.0;
					const double PitchDeg = -ElevationDeg;
					const double YawDeg = FMath::Fmod(AzimuthYaw + ((Hours - 12.0) * 15.0) + 360.0, 360.0);

					ULightComponent* LightComp = Sun->GetLightComponent();
					if (LightComp && GetBoolArg(Args, TEXT("mark_movable"), true) && LightComp->Mobility != EComponentMobility::Movable)
					{
						LightComp->SetMobility(EComponentMobility::Movable);
					}

					Sun->SetActorRotation(FRotator(PitchDeg, YawDeg, 0.0));

					if (LightComp && GetBoolArg(Args, TEXT("adjust_color"), true))
					{
						const float DayFactor = FMath::Clamp(static_cast<float>(SinElev), 0.0f, 1.0f);
						const FLinearColor HorizonWarm(1.0f, 0.62f, 0.35f, 1.0f);
						const FLinearColor NoonNeutral(1.0f, 0.96f, 0.90f, 1.0f);
						const FLinearColor NightCool(0.25f, 0.35f, 0.55f, 1.0f);
						const FLinearColor SunColor = SinElev >= 0.0
							? FMath::Lerp(HorizonWarm, NoonNeutral, FMath::Pow(DayFactor, 0.5f))
							: NightCool;
						LightComp->SetLightColor(SunColor);
					}

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("actor"), Sun->GetName());
					Out->SetNumberField(TEXT("hours"), Hours);
					Out->SetNumberField(TEXT("solar_elevation_deg"), ElevationDeg);
					Out->SetArrayField(TEXT("rotation"), RotToJsonArray(Sun->GetActorRotation()));
					Out->SetBoolField(TEXT("is_daylight"), SinElev >= 0.0);
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 14. get_perf_stats (performance)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("performance");
			Subsystem.RegisterTool(
				TEXT("get_perf_stats"),
				TEXT("Return live rolling FPS/frame-time statistics (mean, p95, max), actor counts, and platform memory usage."),
				KawnMcpSchema::EmptyObject(),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					UWorld* World = (Sub && Sub->GetGameInstance()) ? Sub->GetGameInstance()->GetWorld() : nullptr;
					if (!Sub || !World)
					{
						return FKawnMcpResult::Error(TEXT("Active game world is unavailable."));
					}

					int32 ActorCount = 0;
					for (TActorIterator<AActor> It(World); It; ++It)
					{
						if (IsValid(*It))
						{
							++ActorCount;
						}
					}

					const UKawnMcpSubsystem::FPerfSnapshot Snap = Sub->GetPerfSnapshot();
					const FPlatformMemoryStats Mem = FPlatformMemory::GetStats();
					constexpr double BytesPerMiB = 1024.0 * 1024.0;

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetNumberField(TEXT("sample_count"), Snap.SampleCount);
					Out->SetNumberField(TEXT("estimated_fps"), Snap.EstimatedFps);
					Out->SetNumberField(TEXT("last_frame_ms"), Snap.LastFrameMs);
					Out->SetNumberField(TEXT("mean_frame_ms"), Snap.MeanFrameMs);
					Out->SetNumberField(TEXT("p95_frame_ms"), Snap.P95FrameMs);
					Out->SetNumberField(TEXT("max_frame_ms"), Snap.MaxFrameMs);
					Out->SetNumberField(TEXT("engine_delta_ms"), FApp::GetDeltaTime() * 1000.0);
					Out->SetNumberField(TEXT("actor_count"), ActorCount);
					Out->SetNumberField(TEXT("mcp_spawned_count"), Sub->GetTrackedSpawnedActorCount());
					Out->SetNumberField(TEXT("world_time_s"), World->GetTimeSeconds());
					Out->SetNumberField(TEXT("memory_used_physical_mb"), static_cast<double>(Mem.UsedPhysical) / BytesPerMiB);
					Out->SetNumberField(TEXT("memory_available_physical_mb"), static_cast<double>(Mem.AvailablePhysical) / BytesPerMiB);
					Out->SetNumberField(TEXT("memory_total_physical_mb"), static_cast<double>(Mem.TotalPhysical) / BytesPerMiB);
					Out->SetNumberField(TEXT("memory_used_virtual_mb"), static_cast<double>(Mem.UsedVirtual) / BytesPerMiB);
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 15. job_status (jobs)
		{
			TSharedRef<FKawnMcpJobManager> Jobs = Registry.GetJobs();
			TSharedRef<int32> ActiveWaiters = MakeShared<int32>(0);
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("jobs");
			Opts.TimeoutSeconds = 65.0;

			Registry.RegisterTool(
				TEXT("job_status"),
				TEXT("Poll or await an async MCP job by job_id (timeout_s in 0..60 without blocking the game thread)."),
				KawnMcpSchema::FromPropertiesJson(
					TEXT(R"({
						"job_id": {"type": "string", "minLength": 1, "maxLength": 128},
						"timeout_s": {"type": "number", "minimum": 0, "maximum": 60, "default": 0}
					})"),
					TEXT(R"(["job_id"])")),
				EKawnMcpToolKind::ReadOnly,
				[Jobs, ActiveWaiters](const TSharedPtr<FJsonObject>& Args, FKawnMcpRespond Respond)
				{
					const FString JobId = GetStringArg(Args, TEXT("job_id"));
					if (JobId.IsEmpty() || JobId.Len() > 128)
					{
						Respond(FKawnMcpResult::Error(TEXT("job_id (1..128 chars) is required.")));
						return;
					}

					double WaitSeconds = 0.0;
					if (Args.IsValid() && Args->HasField(TEXT("timeout_s")))
					{
						if (!Args->TryGetNumberField(TEXT("timeout_s"), WaitSeconds)
							|| !FMath::IsFinite(WaitSeconds) || WaitSeconds < 0.0 || WaitSeconds > 60.0)
						{
							Respond(FKawnMcpResult::Error(TEXT("timeout_s must be in 0..60.")));
							return;
						}
					}

					const double Now = FPlatformTime::Seconds();
					TSharedPtr<FJsonObject> State = Jobs->Get(JobId, Now);
					if (!State.IsValid())
					{
						Respond(FKawnMcpResult::Error(TEXT("job_not_found: unknown or expired job_id.")));
						return;
					}

					FString StatusStr;
					State->TryGetStringField(TEXT("status"), StatusStr);
					if (WaitSeconds <= 0.0 || StatusStr != TEXT("running"))
					{
						Respond(FKawnMcpResult::JsonResult(State));
						return;
					}

					if (*ActiveWaiters >= 64)
					{
						Respond(FKawnMcpResult::Error(TEXT("Too many concurrent job_status waiters.")));
						return;
					}
					++(*ActiveWaiters);

					FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
						[Jobs, ActiveWaiters, JobId, Deadline = Now + WaitSeconds, Respond = MoveTemp(Respond)](float)
						{
							const double CurrentTime = FPlatformTime::Seconds();
							TSharedPtr<FJsonObject> Cur = Jobs->Get(JobId, CurrentTime);
							FString CurStatus;
							if (Cur.IsValid())
							{
								Cur->TryGetStringField(TEXT("status"), CurStatus);
							}
							if (Cur.IsValid() && CurStatus == TEXT("running") && CurrentTime < Deadline)
							{
								return true;
							}
							--(*ActiveWaiters);
							if (!Cur.IsValid())
							{
								Respond(FKawnMcpResult::Error(TEXT("job_not_found: job expired while waiting.")));
							}
							else
							{
								Cur->SetBoolField(TEXT("timed_out"), CurStatus == TEXT("running"));
								Respond(FKawnMcpResult::JsonResult(Cur));
							}
							return false;
						}));
				},
				Opts);
		}

		// 16. list_jobs (jobs)
		{
			TSharedRef<FKawnMcpJobManager> Jobs = Registry.GetJobs();
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("jobs");
			Subsystem.RegisterTool(
				TEXT("list_jobs"),
				TEXT("List all active and recently retained async MCP jobs."),
				KawnMcpSchema::FromPropertiesJson(TEXT(R"({"include_result": {"type": "boolean", "default": false}})")),
				EKawnMcpToolKind::ReadOnly,
				[Jobs](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					const bool bIncludeResult = GetBoolArg(Args, TEXT("include_result"), false);
					TArray<TSharedPtr<FJsonValue>> Rows = Jobs->List(FPlatformTime::Seconds(), bIncludeResult);
					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetNumberField(TEXT("count"), Rows.Num());
					Out->SetArrayField(TEXT("jobs"), Rows);
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}

		// 17. list_toolsets (discovery)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("discovery");
			Subsystem.RegisterTool(
				TEXT("list_toolsets"),
				TEXT("Return a compact grouped directory of all registered MCP toolsets, tool names, and current tools_version."),
				KawnMcpSchema::EmptyObject(),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					if (!Sub)
					{
						return FKawnMcpResult::Error(TEXT("KAWN MCP subsystem unavailable."));
					}
					return FKawnMcpResult::JsonResult(Sub->GetRegistry().ListToolsetsJson());
				},
				Opts);
		}

		// 18. search_tools (discovery)
		{
			FKawnMcpToolOptions Opts;
			Opts.Toolset = TEXT("discovery");
			Subsystem.RegisterTool(
				TEXT("search_tools"),
				TEXT("Search registered MCP tools by keyword, toolset, or kind (read_only / changes_world), optionally returning full input schemas."),
				KawnMcpSchema::FromPropertiesJson(TEXT(R"({
					"query": {"type": "string", "description": "Case-insensitive keyword matched against tool name, toolset, and description."},
					"toolset": {"type": "string", "description": "Exact toolset name filter (e.g. actors, lighting, world, custom)."},
					"kind": {"type": "string", "enum": ["read_only", "changes_world"]},
					"include_schema": {"type": "boolean", "default": false},
					"limit": {"type": "integer", "minimum": 1, "maximum": 200, "default": 50}
				})")),
				EKawnMcpToolKind::ReadOnly,
				[WeakSub](const TSharedPtr<FJsonObject>& Args) -> FKawnMcpResult
				{
					UKawnMcpSubsystem* Sub = WeakSub.Get();
					if (!Sub)
					{
						return FKawnMcpResult::Error(TEXT("KAWN MCP subsystem unavailable."));
					}

					const FString Query = GetStringArg(Args, TEXT("query"));
					const FString Toolset = GetStringArg(Args, TEXT("toolset"));
					const FString Kind = GetStringArg(Args, TEXT("kind"));
					const bool bIncludeSchema = GetBoolArg(Args, TEXT("include_schema"), false);
					const int32 Limit = GetIntArg(Args, TEXT("limit"), 50);

					TArray<TSharedPtr<FJsonValue>> Matches = Sub->GetRegistry().SearchTools(
						Query, Toolset, Kind, bIncludeSchema, Limit);

					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetNumberField(TEXT("count"), Matches.Num());
					Out->SetArrayField(TEXT("tools"), Matches);
					return FKawnMcpResult::JsonResult(Out);
				},
				Opts);
		}
	}
}
