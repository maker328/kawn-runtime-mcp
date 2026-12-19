// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#include "KawnMcpServer.h"
#include "KawnMcpSubsystem.h"
#include "KawnRuntimeMcpModule.h"

#include "Async/Async.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HttpPath.h"
#include "HttpServerModule.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "IHttpRouter.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	constexpr int32 MaxRequestBytes = 4 * 1024 * 1024;
	constexpr double SessionIdleTimeoutSeconds = 3600.0;
	constexpr int32 MaxSessions = 128;
	constexpr int32 MaxPendingCalls = 128;

	const TCHAR* LatestProtocolVersion = TEXT("2025-11-25");
	TSet<int32> ActiveOwnedPorts;

	bool IsSupportedProtocol(const FString& Version)
	{
		return Version == LatestProtocolVersion
			|| Version == TEXT("2025-06-18")
			|| Version == TEXT("2025-03-26")
			|| Version == TEXT("2024-11-05");
	}

	bool ConstantTimeEquals(const FString& A, const FString& B)
	{
		if (A.Len() != B.Len() || A.IsEmpty())
		{
			return false;
		}
		uint32 Diff = 0;
		for (int32 Index = 0; Index < A.Len(); ++Index)
		{
			Diff |= static_cast<uint32>(A[Index]) ^ static_cast<uint32>(B[Index]);
		}
		return Diff == 0;
	}

	FString GenerateRandomToken()
	{
		// Two 128-bit GUIDs -> 64 hex chars (256-bit per-process secret).
		return FGuid::NewGuid().ToString(EGuidFormats::Digits)
			+ FGuid::NewGuid().ToString(EGuidFormats::Digits);
	}

	TSharedPtr<FJsonObject> MakeEnvelope(const TSharedPtr<FJsonValue>& Id)
	{
		TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
		Json->SetField(TEXT("id"), Id.IsValid() ? Id : MakeShared<FJsonValueNull>());
		return Json;
	}

	TSharedPtr<FJsonObject> MakeRpcError(const TSharedPtr<FJsonValue>& Id, int32 Code, const FString& Message)
	{
		TSharedPtr<FJsonObject> Json = MakeEnvelope(Id);
		TSharedPtr<FJsonObject> ErrorObj = MakeShared<FJsonObject>();
		ErrorObj->SetNumberField(TEXT("code"), Code);
		ErrorObj->SetStringField(TEXT("message"), Message);
		Json->SetObjectField(TEXT("error"), ErrorObj);
		return Json;
	}

	TSharedPtr<FJsonObject> MakeRpcResult(const TSharedPtr<FJsonValue>& Id, const TSharedPtr<FJsonObject>& ResultObj)
	{
		TSharedPtr<FJsonObject> Json = MakeEnvelope(Id);
		Json->SetObjectField(TEXT("result"), ResultObj);
		return Json;
	}

	void SendJsonResponse(
		const FHttpResultCallback& Complete,
		EHttpServerResponseCodes Status,
		const TSharedPtr<FJsonObject>& Json = nullptr,
		const FString& SessionId = FString(),
		const FString& RunSessionId = FString())
	{
		FString Body;
		if (Json.IsValid())
		{
			FJsonSerializer::Serialize(Json.ToSharedRef(), TJsonWriterFactory<>::Create(&Body));
		}

		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(Body, TEXT("application/json"));
		Response->Code = Status;
		Response->Headers.Add(TEXT("Cache-Control"), {TEXT("no-store")});
		if (!RunSessionId.IsEmpty())
		{
			Response->Headers.Add(TEXT("X-KAWN-Run-Session"), {RunSessionId});
		}
		if (!SessionId.IsEmpty())
		{
			Response->Headers.Add(TEXT("Mcp-Session-Id"), {SessionId});
		}
		if (Status == EHttpServerResponseCodes::Denied)
		{
			Response->Headers.Add(TEXT("WWW-Authenticate"), {TEXT("Bearer realm=\"KAWNRuntimeMCP\"")});
		}
		if (Status == EHttpServerResponseCodes::BadMethod)
		{
			Response->Headers.Add(TEXT("Allow"), {TEXT("POST, DELETE")});
		}
		Complete(MoveTemp(Response));
	}

	/** Reads a header that must appear at most once (rejects duplicate security headers). */
	bool ReadSingleHeader(const FHttpServerRequest& Request, const TCHAR* Name, FString& OutValue, bool& bOutPresent)
	{
		OutValue.Reset();
		bOutPresent = false;
		int32 Count = 0;
		for (const auto& Pair : Request.Headers)
		{
			if (Pair.Key.Equals(Name, ESearchCase::IgnoreCase))
			{
				for (const FString& Value : Pair.Value)
				{
					++Count;
					if (Count > 1)
					{
						return false;
					}
					OutValue = Value.TrimStartAndEnd();
					bOutPresent = true;
				}
			}
		}
		return true;
	}

	/** Reads a header that UE's HTTPServer may split on commas (e.g. Accept). */
	FString ReadJoinedHeader(const FHttpServerRequest& Request, const TCHAR* Name)
	{
		TArray<FString> Values;
		for (const auto& Pair : Request.Headers)
		{
			if (Pair.Key.Equals(Name, ESearchCase::IgnoreCase))
			{
				for (const FString& Value : Pair.Value)
				{
					Values.Add(Value.TrimStartAndEnd());
				}
			}
		}
		return FString::Join(Values, TEXT(", "));
	}

	bool IsValidLoopbackAuthority(const FString& Authority)
	{
		FString Host;
		FString PortPart;
		int32 ColonIdx = INDEX_NONE;
		if (Authority.FindChar(TEXT(':'), ColonIdx))
		{
			Host = Authority.Left(ColonIdx);
			PortPart = Authority.Mid(ColonIdx);
		}
		else
		{
			Host = Authority;
		}

		if (!Host.Equals(TEXT("localhost"), ESearchCase::IgnoreCase) && Host != TEXT("127.0.0.1"))
		{
			return false;
		}
		if (PortPart.IsEmpty())
		{
			return true;
		}
		if (!PortPart.StartsWith(TEXT(":")) || PortPart.Len() < 2 || PortPart.Len() > 6)
		{
			return false;
		}
		for (int32 Index = 1; Index < PortPart.Len(); ++Index)
		{
			if (PortPart[Index] < TEXT('0') || PortPart[Index] > TEXT('9'))
			{
				return false;
			}
		}
		const int32 ParsedPort = FCString::Atoi(*PortPart.Mid(1));
		return ParsedPort > 0 && ParsedPort <= 65535;
	}

	bool IsValidLoopbackOrigin(const FString& Origin)
	{
		if (Origin.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase))
		{
			return IsValidLoopbackAuthority(Origin.Mid(7));
		}
		if (Origin.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
		{
			return IsValidLoopbackAuthority(Origin.Mid(8));
		}
		return false;
	}

	bool IsLoopbackBindConfigured(int32 Port)
	{
		if (!GConfig)
		{
			return false;
		}
		FString Address = TEXT("localhost");
		GConfig->GetString(TEXT("HTTPServer.Listeners"), TEXT("DefaultBindAddress"), Address, GEngineIni);

		TArray<FString> Overrides;
		GConfig->GetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), Overrides, GEngineIni);
		for (FString Override : Overrides)
		{
			Override.TrimStartAndEndInline();
			Override.ReplaceInline(TEXT("("), TEXT(""));
			Override.ReplaceInline(TEXT(")"), TEXT(""));
			uint32 OverridePort = 0;
			if (FParse::Value(*Override, TEXT("Port="), OverridePort) && OverridePort == static_cast<uint32>(Port))
			{
				FParse::Value(*Override, TEXT("BindAddress="), Address);
				break;
			}
		}
		return Address.Equals(TEXT("localhost"), ESearchCase::IgnoreCase) || Address == TEXT("127.0.0.1");
	}

	bool IsValidJsonRpcId(const TSharedPtr<FJsonValue>& Id)
	{
		if (!Id.IsValid())
		{
			return false;
		}
		if (Id->Type == EJson::String)
		{
			return true;
		}
		if (Id->Type == EJson::Number)
		{
			const double Val = Id->AsNumber();
			return FMath::IsFinite(Val) && FMath::FloorToDouble(Val) == Val;
		}
		return false;
	}
}

struct FKawnMcpPendingCall
{
	TSharedPtr<FJsonValue> Id;
	FString ToolName;
	FString SessionId;
	FString RunSession;
	TWeakObjectPtr<UGameInstance> GameInstance;
	TWeakObjectPtr<UWorld> World;
	FHttpResultCallback Complete;
	double StartSeconds = 0.0;
	double TimeoutSeconds = FKawnMcpToolRegistry::DefaultTimeoutSeconds;
	TSharedPtr<FKawnMcpJobManager> Jobs;
	FString JobId;
	TFunction<void()> Cancel;
	bool bInvoked = false;
	bool bDone = false;
	bool bLateLogged = false;

	bool HasLostWorld() const
	{
		return Jobs.IsValid() && (!GameInstance.IsValid()
			|| GameInstance->GetWorld() != World.Get()
			|| !FKawnMcpServer::IsAuthoritativeGameWorld(World.Get()));
	}

	void Finish(const TSharedPtr<FJsonObject>& Reply, bool bError)
	{
		if (bDone)
		{
			return;
		}
		bDone = true;

		const double ElapsedMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		UE_LOG(LogKawnMcp, Log, TEXT("MCP tool %s: %.1f ms (%s)"), *ToolName, ElapsedMs, bError ? TEXT("error") : TEXT("ok"));

		if (Jobs.IsValid())
		{
			const TSharedPtr<FJsonObject>* ResultPtr = nullptr;
			TSharedPtr<FJsonObject> Stored;
			if (Reply.IsValid() && Reply->TryGetObjectField(TEXT("result"), ResultPtr))
			{
				Stored = *ResultPtr;
			}
			else if (Reply.IsValid())
			{
				const TSharedPtr<FJsonObject>* ErrPtr = nullptr;
				FString ErrMsg = TEXT("Job failed.");
				if (Reply->TryGetObjectField(TEXT("error"), ErrPtr) && ErrPtr && (*ErrPtr).IsValid())
				{
					(*ErrPtr)->TryGetStringField(TEXT("message"), ErrMsg);
				}
				Stored = FKawnMcpResult::Error(ErrMsg).ToJson();
			}
			Jobs->Finish(JobId, Stored, bError, FPlatformTime::Seconds());
			return;
		}

		FHttpResultCallback Callback = MoveTemp(Complete);
		if (Callback)
		{
			SendJsonResponse(Callback, EHttpServerResponseCodes::Ok, Reply, SessionId, RunSession);
		}
	}

	void Timeout()
	{
		TSharedPtr<FJsonObject> Reply = MakeRpcError(Id, -32000, TEXT("Tool execution timed out."));
		TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
		Data->SetStringField(TEXT("tool"), ToolName);
		Data->SetNumberField(TEXT("timeout_s"), TimeoutSeconds);
		Reply->GetObjectField(TEXT("error"))->SetObjectField(TEXT("data"), Data);
		Finish(Reply, true);
	}

	void CancelForWorldChange()
	{
		if (Jobs.IsValid())
		{
			Jobs->Cancel(JobId, FPlatformTime::Seconds());
		}
		Finish(MakeRpcError(Id, -32000, TEXT("Cancelled: world closed or authority changed.")), true);
		if (bInvoked && Cancel)
		{
			Cancel();
		}
	}

	void Respond(const FKawnMcpResult& Result)
	{
		if (!bDone && HasLostWorld())
		{
			CancelForWorldChange();
			return;
		}
		if (!bDone && (FPlatformTime::Seconds() - StartSeconds) >= TimeoutSeconds)
		{
			Timeout();
		}
		if (bDone)
		{
			if (!bLateLogged)
			{
				UE_LOG(LogKawnMcp, Warning, TEXT("MCP: late or duplicate response ignored for tool '%s'."), *ToolName);
				bLateLogged = true;
			}
			return;
		}

		TSharedPtr<FJsonObject> Json = Result.ToJson();
		bool bIsErr = Result.bIsError;
		Json->TryGetBoolField(TEXT("isError"), bIsErr);
		Finish(MakeRpcResult(Id, Json), bIsErr);
	}
};

bool FKawnMcpServer::IsAuthoritativeGameWorld(const UWorld* World)
{
	if (!World || !World->IsGameWorld())
	{
		return false;
	}
	const ENetMode NetMode = World->GetNetMode();
	return NetMode == NM_Standalone || NetMode == NM_ListenServer || NetMode == NM_DedicatedServer;
}

FKawnMcpServer::FKawnMcpServer(
	FKawnMcpToolRegistry& InRegistry,
	UGameInstance* InGameInstance,
	bool bInAllowWriteTools,
	bool bInRequireLoopback)
	: Registry(InRegistry)
	, GameInstance(InGameInstance)
	, bAllowWriteTools(bInAllowWriteTools)
	, bRequireLoopback(bInRequireLoopback)
{
	Token = GenerateRandomToken();
	RunSession = FGuid::NewGuid().ToString(EGuidFormats::Digits);
}

FKawnMcpServer::~FKawnMcpServer()
{
	Stop();
}

bool FKawnMcpServer::Start(int32 InPort)
{
	if (!IsInGameThread() || !GameInstance.IsValid() || !IsAuthoritativeGameWorld(GameInstance->GetWorld())
		|| InPort <= 0 || InPort > 65535 || bRunning)
	{
		return false;
	}
	if (ActiveOwnedPorts.Contains(InPort))
	{
		UE_LOG(LogKawnMcp, Error, TEXT("MCP: port %d is already owned by another active instance in this process."), InPort);
		return false;
	}
	if (bRequireLoopback && !IsLoopbackBindConfigured(InPort))
	{
		UE_LOG(LogKawnMcp, Error, TEXT("MCP: refusing to start on port %d because HTTPServer is not configured for loopback (127.0.0.1 / localhost)."), InPort);
		return false;
	}

	Port = InPort;
	Token = GenerateRandomToken();

	FHttpServerModule& HttpModule = FHttpServerModule::Get();
	HttpModule.StartAllListeners();
	Router = HttpModule.GetHttpRouter(Port, true);
	if (!Router.IsValid())
	{
		UE_LOG(LogKawnMcp, Error, TEXT("MCP: failed to bind HTTPServer router on port %d."), Port);
		return false;
	}

	const TWeakPtr<FKawnMcpServer, ESPMode::ThreadSafe> WeakSelf = AsShared();
	const FHttpRequestHandler RequestHandler = FHttpRequestHandler::CreateLambda(
		[WeakSelf](const FHttpServerRequest& Request, const FHttpResultCallback& Complete)
		{
			if (IsInGameThread())
			{
				if (const TSharedPtr<FKawnMcpServer, ESPMode::ThreadSafe> Self = WeakSelf.Pin())
				{
					Self->HandleRequest(Request, Complete);
				}
				else
				{
					SendJsonResponse(Complete, EHttpServerResponseCodes::ServiceUnavail);
				}
				return true;
			}

			AsyncTask(ENamedThreads::GameThread, [WeakSelf, Request, Complete]()
			{
				if (const TSharedPtr<FKawnMcpServer, ESPMode::ThreadSafe> Self = WeakSelf.Pin())
				{
					Self->HandleRequest(Request, Complete);
				}
				else
				{
					SendJsonResponse(Complete, EHttpServerResponseCodes::ServiceUnavail);
				}
			});
			return true;
		});

	const EHttpServerRequestVerbs AllVerbs =
		EHttpServerRequestVerbs::VERB_POST
		| EHttpServerRequestVerbs::VERB_GET
		| EHttpServerRequestVerbs::VERB_DELETE
		| EHttpServerRequestVerbs::VERB_OPTIONS
		| EHttpServerRequestVerbs::VERB_PUT
		| EHttpServerRequestVerbs::VERB_PATCH
		| EHttpServerRequestVerbs::VERB_HEAD;

	RouteHandle = Router->BindRoute(FHttpPath(TEXT("/mcp")), AllVerbs, RequestHandler);
	if (!RouteHandle.IsValid())
	{
		Router.Reset();
		UE_LOG(LogKawnMcp, Error, TEXT("MCP: /mcp route already occupied on port %d."), Port);
		return false;
	}

	bRunning = true;
	ActiveOwnedPorts.Add(Port);
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakSelf](float DeltaSeconds)
	{
		const TSharedPtr<FKawnMcpServer, ESPMode::ThreadSafe> Self = WeakSelf.Pin();
		return Self.IsValid() && Self->Tick(DeltaSeconds);
	}));
	return true;
}

void FKawnMcpServer::Stop()
{
	if (!bRunning)
	{
		return;
	}
	bRunning = false;

	FTSTicker::RemoveTicker(TickHandle);
	TickHandle.Reset();

	if (Router.IsValid() && RouteHandle.IsValid())
	{
		Router->UnbindRoute(RouteHandle);
	}
	RouteHandle.Reset();
	Router.Reset();

	const double Now = FPlatformTime::Seconds();
	for (const TSharedPtr<FKawnMcpPendingCall, ESPMode::ThreadSafe>& Call : PendingCalls)
	{
		const bool bNeedsCancel = Call->bInvoked && !Call->bDone;
		if (Call->Jobs.IsValid())
		{
			Call->Jobs->Cancel(Call->JobId, Now);
		}
		Call->Finish(MakeRpcError(Call->Id, -32603, TEXT("MCP server stopped.")), true);
		if (bNeedsCancel && Call->Cancel)
		{
			Call->Cancel();
		}
	}
	PendingCalls.Empty();
	Sessions.Empty();
	ActiveOwnedPorts.Remove(Port);
}

bool FKawnMcpServer::WriteDiscoveryFile(const FString& FilePath) const
{
	if (Token.IsEmpty())
	{
		return false;
	}

	TSharedPtr<FJsonObject> Discovery = MakeShared<FJsonObject>();
	Discovery->SetStringField(TEXT("plugin"), TEXT("KAWNRuntimeMCP"));
	Discovery->SetStringField(TEXT("plugin_version"), UKawnMcpSubsystem::GetPluginVersion());
	Discovery->SetStringField(TEXT("url"), FString::Printf(TEXT("http://127.0.0.1:%d/mcp"), Port));
	Discovery->SetNumberField(TEXT("port"), Port);
	Discovery->SetNumberField(TEXT("pid"), static_cast<double>(FPlatformProcess::GetCurrentProcessId()));
	Discovery->SetStringField(TEXT("token"), Token);
	Discovery->SetStringField(TEXT("auth_header"), TEXT("Authorization"));
	Discovery->SetStringField(TEXT("auth_scheme"), TEXT("Bearer"));
	Discovery->SetStringField(TEXT("run_session"), RunSession);
	Discovery->SetBoolField(TEXT("allow_write_tools"), bAllowWriteTools);

	FString OutputJson;
	FJsonSerializer::Serialize(Discovery.ToSharedRef(), TJsonWriterFactory<>::Create(&OutputJson));
	return FFileHelper::SaveStringToFile(OutputJson, *FilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

bool FKawnMcpServer::Tick(float DeltaSeconds)
{
	if (!IsInGameThread())
	{
		return true;
	}

	const double Now = FPlatformTime::Seconds();
	Registry.GetJobs()->Prune(Now);

	for (const TSharedPtr<FKawnMcpPendingCall, ESPMode::ThreadSafe>& Call : PendingCalls)
	{
		if (!Call->bDone && Call->HasLostWorld())
		{
			Call->CancelForWorldChange();
		}
		if (!Call->bDone && (Now - Call->StartSeconds) >= Call->TimeoutSeconds)
		{
			Call->Timeout();
			if (Call->bInvoked && Call->Cancel)
			{
				Call->Cancel();
			}
		}
	}
	PendingCalls.RemoveAll([](const TSharedPtr<FKawnMcpPendingCall, ESPMode::ThreadSafe>& Call)
	{
		return Call->bDone;
	});

	for (auto It = Sessions.CreateIterator(); It; ++It)
	{
		if ((Now - It.Value().LastSeenSeconds) > SessionIdleTimeoutSeconds)
		{
			It.RemoveCurrent();
		}
	}
	return bRunning;
}

void FKawnMcpServer::HandleRequest(const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
{
	if (!IsInGameThread())
	{
		const TSharedRef<FKawnMcpServer, ESPMode::ThreadSafe> Self = AsShared();
		AsyncTask(ENamedThreads::GameThread, [Self, Request, OnComplete]()
		{
			Self->HandleRequest(Request, OnComplete);
		});
		return;
	}

	// 1. Validate Host header (prevents DNS rebinding attacks).
	FString HostHeader;
	bool bHasHost = false;
	if (!ReadSingleHeader(Request, TEXT("Host"), HostHeader, bHasHost) || !bHasHost || !IsValidLoopbackAuthority(HostHeader))
	{
		UE_LOG(LogKawnMcp, Warning, TEXT("MCP: rejected non-loopback or duplicate Host header."));
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Forbidden, nullptr, FString(), RunSession);
		return;
	}

	// 2. Validate Origin header when present (prevents cross-origin browser requests).
	FString OriginHeader;
	bool bHasOrigin = false;
	if (!ReadSingleHeader(Request, TEXT("Origin"), OriginHeader, bHasOrigin) || (bHasOrigin && !IsValidLoopbackOrigin(OriginHeader)))
	{
		UE_LOG(LogKawnMcp, Warning, TEXT("MCP: rejected non-loopback or duplicate Origin header."));
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Forbidden, nullptr, FString(), RunSession);
		return;
	}

	// 3. Authenticate Bearer token (or X-KAWN-Token fallback).
	FString AuthHeader;
	bool bHasAuth = false;
	FString CustomTokenHeader;
	bool bHasCustomToken = false;
	if (!ReadSingleHeader(Request, TEXT("Authorization"), AuthHeader, bHasAuth)
		|| !ReadSingleHeader(Request, TEXT("X-KAWN-Token"), CustomTokenHeader, bHasCustomToken))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Denied, nullptr, FString(), RunSession);
		return;
	}

	FString SuppliedToken;
	if (bHasAuth && AuthHeader.StartsWith(TEXT("Bearer "), ESearchCase::IgnoreCase))
	{
		SuppliedToken = AuthHeader.Mid(7).TrimStartAndEnd();
	}
	else if (bHasCustomToken)
	{
		SuppliedToken = CustomTokenHeader;
	}

	if (Token.IsEmpty() || !ConstantTimeEquals(SuppliedToken, Token))
	{
		UE_LOG(LogKawnMcp, Warning, TEXT("MCP: rejected request with missing or invalid Bearer token."));
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Denied,
			MakeRpcError(nullptr, -32001, TEXT("Unauthorized: valid Bearer token required.")),
			FString(), RunSession);
		return;
	}

	// 4. Verify live authoritative game world.
	if (!bRunning || !GameInstance.IsValid() || !IsAuthoritativeGameWorld(GameInstance->GetWorld()))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::ServiceUnavail, nullptr, FString(), RunSession);
		return;
	}

	if (Request.FullPath.GetPath() != TEXT("/mcp"))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::NotFound, nullptr, FString(), RunSession);
		return;
	}

	if (Request.Body.Num() > MaxRequestBytes)
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::RequestTooLarge,
			MakeRpcError(nullptr, -32600, TEXT("Request body exceeds 4 MiB limit.")),
			FString(), RunSession);
		return;
	}

	// 5. Validate session & protocol headers.
	FString SessionId;
	bool bHasSession = false;
	FString ProtocolHeader;
	bool bHasProtocol = false;
	if (!ReadSingleHeader(Request, TEXT("Mcp-Session-Id"), SessionId, bHasSession)
		|| !ReadSingleHeader(Request, TEXT("MCP-Protocol-Version"), ProtocolHeader, bHasProtocol)
		|| (bHasProtocol && !ProtocolHeader.IsEmpty() && !IsSupportedProtocol(ProtocolHeader)))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest,
			MakeRpcError(nullptr, -32600, TEXT("Invalid session or protocol header.")),
			FString(), RunSession);
		return;
	}

	const double Now = FPlatformTime::Seconds();
	FSessionState* Session = Sessions.Find(SessionId);
	if (!SessionId.IsEmpty() && (!Session || (Now - Session->LastSeenSeconds) > SessionIdleTimeoutSeconds))
	{
		Sessions.Remove(SessionId);
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::NotFound, nullptr, FString(), RunSession);
		return;
	}
	if (Session && !ProtocolHeader.IsEmpty() && ProtocolHeader != Session->ProtocolVersion)
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest,
			MakeRpcError(nullptr, -32600, TEXT("MCP-Protocol-Version does not match negotiated session version.")),
			FString(), RunSession);
		return;
	}
	if (Session)
	{
		Session->LastSeenSeconds = Now;
	}

	// 6. Enforce HTTP verb rules.
	if (Request.Verb != EHttpServerRequestVerbs::VERB_POST && Request.Verb != EHttpServerRequestVerbs::VERB_DELETE)
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadMethod, nullptr, FString(), RunSession);
		return;
	}
	if (Request.Verb == EHttpServerRequestVerbs::VERB_DELETE)
	{
		if (!Session)
		{
			SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest, nullptr, FString(), RunSession);
			return;
		}
		Sessions.Remove(SessionId);
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::NoContent, nullptr, FString(), RunSession);
		return;
	}

	// 7. Validate Content-Type & Accept headers.
	FString ContentType = ReadJoinedHeader(Request, TEXT("Content-Type"));
	FString MediaType;
	FString UnusedParams;
	if (!ContentType.Split(TEXT(";"), &MediaType, &UnusedParams))
	{
		MediaType = ContentType;
	}
	if (!MediaType.TrimStartAndEnd().Equals(TEXT("application/json"), ESearchCase::IgnoreCase))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::UnsupportedMedia, nullptr, FString(), RunSession);
		return;
	}

	const FString Accept = ReadJoinedHeader(Request, TEXT("Accept"));
	if (!Accept.IsEmpty()
		&& !Accept.Contains(TEXT("application/json"), ESearchCase::IgnoreCase)
		&& !Accept.Contains(TEXT("*/*")))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::NoneAcceptable, nullptr, FString(), RunSession);
		return;
	}

	if (Request.Body.IsEmpty())
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest,
			MakeRpcError(nullptr, -32700, TEXT("Parse error: empty request body.")),
			FString(), RunSession);
		return;
	}

	const FUTF8ToTCHAR Utf8(reinterpret_cast<const ANSICHAR*>(Request.Body.GetData()), Request.Body.Num());
	const FString BodyStr(Utf8.Length(), Utf8.Get());
	TSharedPtr<FJsonValue> RootVal;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(BodyStr), RootVal) || !RootVal.IsValid())
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest,
			MakeRpcError(nullptr, -32700, TEXT("Parse error: invalid JSON.")),
			FString(), RunSession);
		return;
	}
	if (RootVal->Type != EJson::Object)
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest,
			MakeRpcError(nullptr, -32600, TEXT("Invalid request: single JSON-RPC object required (batches unsupported).")),
			FString(), RunSession);
		return;
	}

	Dispatch(RootVal->AsObject(), SessionId, OnComplete);
}

void FKawnMcpServer::Dispatch(
	const TSharedPtr<FJsonObject>& Message,
	const FString& SessionId,
	const FHttpResultCallback& OnComplete)
{
	FString JsonRpcVer;
	FString Method;
	const TSharedPtr<FJsonValue> Id = Message->TryGetField(TEXT("id"));
	const TSharedPtr<FJsonValue> ParamsVal = Message->TryGetField(TEXT("params"));

	if (!Message->TryGetStringField(TEXT("jsonrpc"), JsonRpcVer) || JsonRpcVer != TEXT("2.0")
		|| !Message->TryGetStringField(TEXT("method"), Method) || Method.IsEmpty()
		|| (Id.IsValid() && !IsValidJsonRpcId(Id))
		|| (ParamsVal.IsValid() && ParamsVal->Type != EJson::Object)
		|| Message->HasField(TEXT("result")) || Message->HasField(TEXT("error")))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest,
			MakeRpcError(IsValidJsonRpcId(Id) ? Id : nullptr, -32600, TEXT("Invalid JSON-RPC 2.0 request.")),
			FString(), RunSession);
		return;
	}

	const TSharedPtr<FJsonObject> Params = ParamsVal.IsValid() ? ParamsVal->AsObject() : MakeShared<FJsonObject>();

	if (Method != TEXT("initialize") && SessionId.IsEmpty())
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest,
			MakeRpcError(Id, -32600, TEXT("Mcp-Session-Id header required after initialize.")),
			FString(), RunSession);
		return;
	}

	// JSON-RPC Notification (no id field)
	if (!Id.IsValid())
	{
		if (Method == TEXT("initialize"))
		{
			SendJsonResponse(OnComplete, EHttpServerResponseCodes::BadRequest, nullptr, FString(), RunSession);
			return;
		}
		if (Method == TEXT("notifications/initialized"))
		{
			if (FSessionState* Session = Sessions.Find(SessionId))
			{
				Session->bInitialized = true;
			}
		}
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Accepted, nullptr, SessionId, RunSession);
		return;
	}

	// initialize handshake
	if (Method == TEXT("initialize"))
	{
		FString RequestedProtocol;
		const TSharedPtr<FJsonObject>* CapabilitiesObj = nullptr;
		const TSharedPtr<FJsonObject>* ClientInfoObj = nullptr;
		FString ClientName;
		FString ClientVersion;

		if (!SessionId.IsEmpty()
			|| !Params->TryGetStringField(TEXT("protocolVersion"), RequestedProtocol)
			|| !Params->TryGetObjectField(TEXT("capabilities"), CapabilitiesObj)
			|| !Params->TryGetObjectField(TEXT("clientInfo"), ClientInfoObj)
			|| !(*ClientInfoObj)->TryGetStringField(TEXT("name"), ClientName)
			|| !(*ClientInfoObj)->TryGetStringField(TEXT("version"), ClientVersion))
		{
			SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
				MakeRpcError(Id, -32602, TEXT("Invalid initialize parameters (protocolVersion, capabilities, clientInfo.name, clientInfo.version required).")),
				FString(), RunSession);
			return;
		}

		if (Sessions.Num() >= MaxSessions)
		{
			SendJsonResponse(OnComplete, EHttpServerResponseCodes::TooManyRequests,
				MakeRpcError(Id, -32000, TEXT("Maximum active MCP sessions reached.")),
				FString(), RunSession);
			return;
		}

		const FString Negotiated = IsSupportedProtocol(RequestedProtocol) ? RequestedProtocol : FString(LatestProtocolVersion);
		const FString NewSessionId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Sessions.Add(NewSessionId, {Negotiated, false, FPlatformTime::Seconds()});

		TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("protocolVersion"), Negotiated);

		TSharedPtr<FJsonObject> ServerCaps = MakeShared<FJsonObject>();
		TSharedPtr<FJsonObject> ToolCaps = MakeShared<FJsonObject>();
		ToolCaps->SetBoolField(TEXT("listChanged"), false);
		ServerCaps->SetObjectField(TEXT("tools"), ToolCaps);
		Result->SetObjectField(TEXT("capabilities"), ServerCaps);

		TSharedPtr<FJsonObject> ServerInfo = MakeShared<FJsonObject>();
		ServerInfo->SetStringField(TEXT("name"), TEXT("kawn-runtime-mcp"));
		ServerInfo->SetStringField(TEXT("version"), UKawnMcpSubsystem::GetPluginVersion());
		Result->SetObjectField(TEXT("serverInfo"), ServerInfo);
		Result->SetStringField(TEXT("instructions"),
			TEXT("KAWN Runtime MCP runs inside a live Unreal Engine game process. Use list_toolsets or search_tools for compact discovery, world_info to inspect the active map, and spawn_actor/set_actor_transform/set_sun_angle for live runtime authoring."));

		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok, MakeRpcResult(Id, Result), NewSessionId, RunSession);
		return;
	}

	if (Method == TEXT("ping"))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
			MakeRpcResult(Id, MakeShared<FJsonObject>()), SessionId, RunSession);
		return;
	}

	const FSessionState* Session = Sessions.Find(SessionId);
	if (!Session || !Session->bInitialized)
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
			MakeRpcError(Id, -32000, TEXT("Session not initialized. Send notifications/initialized first.")),
			SessionId, RunSession);
		return;
	}

	if (Method == TEXT("tools/list"))
	{
		FString Cursor;
		if (Params->HasField(TEXT("cursor")) && !Params->TryGetStringField(TEXT("cursor"), Cursor))
		{
			SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
				MakeRpcError(Id, -32602, TEXT("cursor must be a string.")),
				SessionId, RunSession);
			return;
		}
		int32 PageSize = FKawnMcpToolRegistry::DefaultListPageSize;
		if (Params->HasField(TEXT("limit")))
		{
			double LimitNum = 0.0;
			if (!Params->TryGetNumberField(TEXT("limit"), LimitNum) || !FMath::IsFinite(LimitNum)
				|| LimitNum < 1.0 || LimitNum > 200.0 || FMath::FloorToDouble(LimitNum) != LimitNum)
			{
				SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
					MakeRpcError(Id, -32602, TEXT("limit must be an integer between 1 and 200.")),
					SessionId, RunSession);
				return;
			}
			PageSize = static_cast<int32>(LimitNum);
		}

		TArray<TSharedPtr<FJsonValue>> ToolPage;
		FString NextCursor;
		FString PageError;
		if (!Registry.ListToolsPage(Cursor, PageSize, ToolPage, NextCursor, PageError))
		{
			SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
				MakeRpcError(Id, -32602, PageError),
				SessionId, RunSession);
			return;
		}

		TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetArrayField(TEXT("tools"), ToolPage);
		if (!NextCursor.IsEmpty())
		{
			Result->SetStringField(TEXT("nextCursor"), NextCursor);
		}
		Result->SetNumberField(TEXT("tools_version"), static_cast<double>(Registry.GetToolsVersion()));
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok, MakeRpcResult(Id, Result), SessionId, RunSession);
		return;
	}

	if (Method == TEXT("tools/call"))
	{
		CallTool(Id, Params, SessionId, OnComplete);
		return;
	}

	SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
		MakeRpcError(Id, -32601, TEXT("Method not found: ") + Method),
		SessionId, RunSession);
}

void FKawnMcpServer::CallTool(
	const TSharedPtr<FJsonValue>& Id,
	const TSharedPtr<FJsonObject>& Params,
	const FString& SessionId,
	const FHttpResultCallback& OnComplete)
{
	const double StartedAt = FPlatformTime::Seconds();
	FString ToolName;
	const TSharedPtr<FJsonValue> ArgumentsVal = Params->TryGetField(TEXT("arguments"));

	if (!Params->TryGetStringField(TEXT("name"), ToolName) || ToolName.IsEmpty()
		|| (ArgumentsVal.IsValid() && ArgumentsVal->Type != EJson::Object))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
			MakeRpcError(Id, -32602, TEXT("Tool name (string) and optional arguments (object) required.")),
			SessionId, RunSession);
		return;
	}

	FKawnMcpToolHandler Handler;
	if (!Registry.FindHandler(ToolName, Handler))
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
			MakeRpcError(Id, -32602, TEXT("Unknown tool: ") + ToolName),
			SessionId, RunSession);
		return;
	}

	// Enforce read-only / write tool gate.
	if (!bAllowWriteTools && Registry.GetKind(ToolName) == EKawnMcpToolKind::ChangesWorld)
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
			MakeRpcError(Id, -32000, TEXT("Write tool denied: server is running in read-only mode.")),
			SessionId, RunSession);
		return;
	}

	PendingCalls.RemoveAll([](const TSharedPtr<FKawnMcpPendingCall, ESPMode::ThreadSafe>& Call)
	{
		return Call->bDone;
	});
	if (PendingCalls.Num() >= MaxPendingCalls)
	{
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::TooManyRequests,
			MakeRpcError(Id, -32000, TEXT("Too many pending MCP tool calls.")),
			SessionId, RunSession);
		return;
	}

	TSharedPtr<FKawnMcpPendingCall, ESPMode::ThreadSafe> Call = MakeShared<FKawnMcpPendingCall, ESPMode::ThreadSafe>();
	Call->Id = Id;
	Call->ToolName = ToolName;
	Call->SessionId = SessionId;
	Call->RunSession = RunSession;
	Call->GameInstance = GameInstance;
	Call->World = GameInstance.IsValid() ? GameInstance->GetWorld() : nullptr;
	Call->Complete = OnComplete;
	Call->StartSeconds = StartedAt;
	Call->TimeoutSeconds = Registry.GetTimeoutSeconds(ToolName);
	PendingCalls.Add(Call);

	if (!bRunning || !GameInstance.IsValid() || !IsAuthoritativeGameWorld(GameInstance->GetWorld()))
	{
		Call->Finish(MakeRpcError(Id, -32000, TEXT("Authoritative game world unavailable.")), true);
		return;
	}

	const TSharedPtr<FJsonObject> ArgsObj = ArgumentsVal.IsValid() ? ArgumentsVal->AsObject() : MakeShared<FJsonObject>();

	auto Invoke = [Call, Handler = MoveTemp(Handler), ArgsObj]() mutable
	{
		if (Call->bDone)
		{
			return;
		}
		if ((FPlatformTime::Seconds() - Call->StartSeconds) >= Call->TimeoutSeconds)
		{
			Call->Timeout();
			return;
		}
		if (!Call->GameInstance.IsValid() || Call->GameInstance->GetWorld() != Call->World.Get()
			|| !FKawnMcpServer::IsAuthoritativeGameWorld(Call->World.Get()))
		{
			Call->Respond(FKawnMcpResult::Error(TEXT("World changed before tool invocation.")));
			return;
		}

		Call->bInvoked = true;
		Handler(ArgsObj, [Call](const FKawnMcpResult& Result)
		{
			if (IsInGameThread())
			{
				Call->Respond(Result);
			}
			else
			{
				AsyncTask(ENamedThreads::GameThread, [Call, Result]()
				{
					Call->Respond(Result);
				});
			}
		});
	};

	if (Registry.IsSlow(ToolName))
	{
		Call->Jobs = Registry.GetJobs();
		Call->JobId = Call->Jobs->Start(ToolName, StartedAt);
		if (Call->JobId.IsEmpty())
		{
			Call->Jobs.Reset();
			Call->Finish(MakeRpcError(Id, -32000, TEXT("job_limit: too many running async jobs.")), true);
			return;
		}
		Call->Cancel = Registry.GetCancellation(ToolName);

		TSharedPtr<FJsonObject> Ticket = MakeShared<FJsonObject>();
		Ticket->SetStringField(TEXT("job_id"), Call->JobId);
		Ticket->SetStringField(TEXT("status"), TEXT("running"));
		SendJsonResponse(OnComplete, EHttpServerResponseCodes::Ok,
			MakeRpcResult(Id, FKawnMcpResult::JsonResult(Ticket).ToJson()),
			SessionId, RunSession);
		Call->Complete = {};

		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Invoke = MoveTemp(Invoke)](float) mutable
		{
			Invoke();
			return false;
		}));
	}
	else
	{
		Invoke();
	}
}
