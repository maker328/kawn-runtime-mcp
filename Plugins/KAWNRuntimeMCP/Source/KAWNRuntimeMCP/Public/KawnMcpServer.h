// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "HttpResultCallback.h"
#include "HttpRouteHandle.h"
#include "KawnMcpToolRegistry.h"

class UGameInstance;
class UWorld;
class IHttpRouter;
struct FHttpServerRequest;
struct FKawnMcpPendingCall;

/**
 * Localhost JSON-RPC 2.0 MCP HTTP transport backed by Unreal's Runtime HTTPServer module.
 * All mutable state lives on the game thread; incoming HTTP callbacks marshal safely to the game thread.
 */
class KAWNRUNTIMEMCP_API FKawnMcpServer : public TSharedFromThis<FKawnMcpServer, ESPMode::ThreadSafe>
{
public:
	FKawnMcpServer(FKawnMcpToolRegistry& InRegistry, UGameInstance* InGameInstance, bool bInAllowWriteTools = true, bool bInRequireLoopback = true);
	~FKawnMcpServer();

	bool Start(int32 InPort);
	void Stop();

	bool IsRunning() const { return bRunning; }
	int32 GetPort() const { return Port; }
	const FString& GetRunSession() const { return RunSession; }
	bool AllowsWriteTools() const { return bAllowWriteTools; }

	/** Writes Saved/kawn-mcp-<pid>.json with URL, port, pid, and per-process Bearer token. */
	bool WriteDiscoveryFile(const FString& FilePath) const;

	void HandleRequest(const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete);

	static bool IsAuthoritativeGameWorld(const UWorld* World);

private:
	struct FSessionState
	{
		FString ProtocolVersion;
		bool bInitialized = false;
		double LastSeenSeconds = 0.0;
	};

	bool Tick(float DeltaSeconds);
	void Dispatch(const TSharedPtr<FJsonObject>& Message, const FString& SessionId, const FHttpResultCallback& OnComplete);
	void CallTool(const TSharedPtr<FJsonValue>& Id, const TSharedPtr<FJsonObject>& Params, const FString& SessionId, const FHttpResultCallback& OnComplete);

	FKawnMcpToolRegistry& Registry;
	TWeakObjectPtr<UGameInstance> GameInstance;
	TSharedPtr<IHttpRouter> Router;
	FHttpRouteHandle RouteHandle;
	FTSTicker::FDelegateHandle TickHandle;

	TMap<FString, FSessionState> Sessions;
	TArray<TSharedPtr<FKawnMcpPendingCall, ESPMode::ThreadSafe>> PendingCalls;

	int32 Port = 47800;
	FString Token;
	FString RunSession;
	bool bAllowWriteTools = true;
	bool bRequireLoopback = true;
	bool bRunning = false;
};
