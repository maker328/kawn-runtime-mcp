// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#include "KawnRuntimeMcpModule.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY(LogKawnMcp);

void FKawnRuntimeMcpModule::StartupModule()
{
	UE_LOG(LogKawnMcp, Log, TEXT("KAWNRuntimeMCP module loaded."));
}

void FKawnRuntimeMcpModule::ShutdownModule()
{
	UE_LOG(LogKawnMcp, Log, TEXT("KAWNRuntimeMCP module unloaded."));
}

IMPLEMENT_MODULE(FKawnRuntimeMcpModule, KAWNRuntimeMCP)
