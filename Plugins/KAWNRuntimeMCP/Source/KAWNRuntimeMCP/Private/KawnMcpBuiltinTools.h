// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#pragma once

#include "CoreMinimal.h"

class UKawnMcpSubsystem;
class FKawnMcpToolRegistry;

namespace KawnMcpBuiltinTools
{
	/** Registers all generic Unreal Engine 5.9 runtime tools on the given subsystem/registry. */
	void RegisterAll(UKawnMcpSubsystem& Subsystem, FKawnMcpToolRegistry& Registry);
}
