// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "KawnMcpJobManager.h"
#include "KawnMcpTypes.h"

/**
 * Game-thread registry of MCP tools exposed by KAWNRuntimeMCP.
 * Supports explicit ReadOnly / ChangesWorld classification, toolset grouping, search, and paginated tools/list.
 */
class KAWNRUNTIMEMCP_API FKawnMcpToolRegistry
{
public:
	static constexpr double DefaultTimeoutSeconds = 30.0;
	static constexpr int32 DefaultListPageSize = 50;

	bool RegisterTool(
		const FString& Name,
		const FString& Description,
		const TSharedPtr<FJsonObject>& InputSchema,
		EKawnMcpToolKind Kind,
		FKawnMcpToolHandler Handler,
		const FKawnMcpToolOptions& Options = FKawnMcpToolOptions());

	bool UnregisterTool(const FString& Name);
	void Reset();

	bool Contains(const FString& Name) const;
	bool FindHandler(const FString& Name, FKawnMcpToolHandler& OutHandler) const;
	EKawnMcpToolKind GetKind(const FString& Name) const;
	double GetTimeoutSeconds(const FString& Name) const;
	bool IsSlow(const FString& Name) const;
	FString GetToolset(const FString& Name) const;
	TFunction<void()> GetCancellation(const FString& Name) const;

	TArray<FString> ListNames() const;
	TSharedPtr<FJsonObject> Describe(const FString& Name) const;
	TArray<TSharedPtr<FJsonValue>> ListTools() const;

	/**
	 * Paginated tools/list slice.
	 * @param Cursor      Empty for page 0, or decimal offset string returned as nextCursor.
	 * @param PageSize    Maximum entries returned per page (clamped to 1..200).
	 * @param OutTools    Populated tool descriptor JSON objects.
	 * @param OutNext     Populated with next cursor if more tools follow; empty on final page.
	 * @param OutError    Populated if Cursor is invalid.
	 */
	bool ListToolsPage(
		const FString& Cursor,
		int32 PageSize,
		TArray<TSharedPtr<FJsonValue>>& OutTools,
		FString& OutNext,
		FString& OutError) const;

	TSharedPtr<FJsonObject> ListToolsetsJson() const;
	TArray<TSharedPtr<FJsonValue>> SearchTools(
		const FString& Query,
		const FString& ToolsetFilter,
		const FString& KindFilter,
		bool bIncludeSchema,
		int32 Limit) const;

	TSharedRef<FKawnMcpJobManager> GetJobs() const { return Jobs; }
	uint64 GetToolsVersion() const { return ToolsVersion; }

private:
	struct FToolEntry
	{
		FString Description;
		TSharedPtr<FJsonObject> InputSchema;
		FKawnMcpToolHandler Handler;
		EKawnMcpToolKind Kind = EKawnMcpToolKind::Unspecified;
		FString Toolset;
		double TimeoutSeconds = DefaultTimeoutSeconds;
		bool bSlow = false;
		bool bAdditiveOnly = false;
		bool bOpenWorld = false;
		TFunction<void()> Cancel;
	};

	TMap<FString, FToolEntry> Tools;
	TSharedRef<FKawnMcpJobManager> Jobs = MakeShared<FKawnMcpJobManager>();
	uint64 ToolsVersion = 0;
};
