// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "KawnMcpTypes.h"

/**
 * Game-thread async job catalogue for slow MCP tool calls.
 * Running jobs are never evicted to make room for new work; completed jobs are bounded and time-retained.
 */
class KAWNRUNTIMEMCP_API FKawnMcpJobManager
{
public:
	static constexpr int32 MaxRunning = 32;
	static constexpr int32 MaxRetained = 64;
	static constexpr int32 MaxResultBytes = 4 * 1024 * 1024;
	static constexpr double RetentionSeconds = 300.0;

	FString Start(const FString& ToolName, double NowSeconds);
	void Finish(const FString& JobId, const TSharedPtr<FJsonObject>& Result, bool bFailed, double NowSeconds);
	void Cancel(const FString& JobId, double NowSeconds);
	TSharedPtr<FJsonObject> Get(const FString& JobId, double NowSeconds);
	TArray<TSharedPtr<FJsonValue>> List(double NowSeconds, bool bIncludeResult = false);
	void Prune(double NowSeconds);
	int32 Num() const { return Entries.Num(); }

private:
	struct FJobEntry
	{
		FString ToolName;
		FString Status = TEXT("running");
		TSharedPtr<FJsonObject> Result;
		double StartedAt = 0.0;
		double FinishedAt = 0.0;
		uint64 Order = 0;
	};

	TMap<FString, FJobEntry> Entries;
	uint64 StartCounter = 0;
	uint64 CompletionCounter = 0;
	FString Prefix = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(12);
};
