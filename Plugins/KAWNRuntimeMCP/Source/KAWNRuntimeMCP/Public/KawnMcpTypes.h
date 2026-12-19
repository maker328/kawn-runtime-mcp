// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Templates/Function.h"

/**
 * Classifies whether a registered MCP tool only inspects state or mutates the running world.
 * Write tools can be gated globally via UKawnMcpSettings::bAllowWriteTools or -kawnmcpreadonly.
 */
enum class EKawnMcpToolKind : uint8
{
	Unspecified = 0,
	ReadOnly,
	ChangesWorld
};

/** Optional metadata when registering a tool with FKawnMcpToolRegistry or UKawnMcpSubsystem. */
struct KAWNRUNTIMEMCP_API FKawnMcpToolOptions
{
	FString Toolset = TEXT("custom");
	double TimeoutSeconds = 30.0;
	bool bSlow = false;
	bool bAdditiveOnly = false;
	bool bOpenWorld = false;
	TFunction<void()> Cancel;
};

/** Single content block inside an MCP tool result (text or base64 image). */
struct KAWNRUNTIMEMCP_API FKawnMcpContent
{
	FString Type;
	FString Text;
	FString Base64Data;
	FString MimeType;
};

/** Result returned by an MCP tool handler (maps directly to MCP tools/call result payload). */
struct KAWNRUNTIMEMCP_API FKawnMcpResult
{
	TArray<FKawnMcpContent> Content;
	bool bIsError = false;

	static FKawnMcpResult TextResult(const FString& Text);
	static FKawnMcpResult JsonResult(const TSharedPtr<FJsonObject>& Obj);
	static FKawnMcpResult Error(const FString& Message);
	static FKawnMcpResult Image(const TArray<uint8>& PngBytes, const FString& Caption = FString());

	TSharedPtr<FJsonObject> ToJson() const;
};

/**
 * Callback invoked by a tool handler to deliver its result.
 * May be called synchronously or asynchronously; off-thread calls are marshaled to the game thread.
 */
using FKawnMcpRespond = TFunction<void(const FKawnMcpResult&)>;

/** Game-thread handler for an MCP tool invocation. */
using FKawnMcpToolHandler = TFunction<void(const TSharedPtr<FJsonObject>& Args, FKawnMcpRespond Respond)>;

/** Synchronous helper handler for simple custom tools (automatically wraps return value into Respond). */
using FKawnMcpSyncHandler = TFunction<FKawnMcpResult(const TSharedPtr<FJsonObject>& Args)>;

/** Helper to construct a JSON Schema object for tool input parameters. */
namespace KawnMcpSchema
{
	KAWNRUNTIMEMCP_API TSharedPtr<FJsonObject> EmptyObject();
	KAWNRUNTIMEMCP_API TSharedPtr<FJsonObject> FromPropertiesJson(
		const FString& PropertiesJson,
		const FString& RequiredJson = TEXT("[]"),
		bool bAdditionalProperties = false);
}
