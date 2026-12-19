// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#include "KawnMcpToolRegistry.h"
#include "KawnRuntimeMcpModule.h"

namespace
{
	bool ParseCursorOffset(const FString& Cursor, int32& OutOffset)
	{
		if (Cursor.IsEmpty())
		{
			OutOffset = 0;
			return true;
		}
		if (Cursor.Len() > 9)
		{
			return false;
		}
		for (const TCHAR Ch : Cursor)
		{
			if (Ch < TEXT('0') || Ch > TEXT('9'))
			{
				return false;
			}
		}
		OutOffset = FCString::Atoi(*Cursor);
		return OutOffset >= 0;
	}
}

bool FKawnMcpToolRegistry::RegisterTool(
	const FString& Name,
	const FString& Description,
	const TSharedPtr<FJsonObject>& InputSchema,
	EKawnMcpToolKind Kind,
	FKawnMcpToolHandler Handler,
	const FKawnMcpToolOptions& Options)
{
	if (!IsInGameThread())
	{
		UE_LOG(LogKawnMcp, Error, TEXT("RegisterTool('%s') must be called on the game thread."), *Name);
		return false;
	}
	if (Kind != EKawnMcpToolKind::ReadOnly && Kind != EKawnMcpToolKind::ChangesWorld)
	{
		UE_LOG(LogKawnMcp, Error, TEXT("RegisterTool('%s') requires ReadOnly or ChangesWorld kind."), *Name);
		return false;
	}
	if (!FMath::IsFinite(Options.TimeoutSeconds) || Options.TimeoutSeconds <= 0.0)
	{
		UE_LOG(LogKawnMcp, Error, TEXT("RegisterTool('%s') requires a positive finite timeout."), *Name);
		return false;
	}

	FString SchemaType;
	if (Name.IsEmpty() || !Handler || !InputSchema.IsValid()
		|| !InputSchema->TryGetStringField(TEXT("type"), SchemaType) || SchemaType != TEXT("object"))
	{
		UE_LOG(LogKawnMcp, Error, TEXT("RegisterTool('%s') requires non-empty name, object inputSchema, and handler."), *Name);
		return false;
	}
	if (Tools.Contains(Name))
	{
		UE_LOG(LogKawnMcp, Warning, TEXT("Duplicate MCP tool '%s' ignored."), *Name);
		return false;
	}

	FToolEntry Entry;
	Entry.Description = Description;
	Entry.InputSchema = InputSchema;
	Entry.Handler = MoveTemp(Handler);
	Entry.Kind = Kind;
	Entry.Toolset = Options.Toolset.IsEmpty() ? TEXT("custom") : Options.Toolset;
	Entry.TimeoutSeconds = Options.TimeoutSeconds;
	Entry.bSlow = Options.bSlow;
	Entry.bAdditiveOnly = Options.bAdditiveOnly;
	Entry.bOpenWorld = Options.bOpenWorld;
	Entry.Cancel = Options.Cancel;

	Tools.Add(Name, MoveTemp(Entry));
	++ToolsVersion;
	return true;
}

bool FKawnMcpToolRegistry::UnregisterTool(const FString& Name)
{
	if (!IsInGameThread())
	{
		UE_LOG(LogKawnMcp, Error, TEXT("UnregisterTool('%s') must be called on the game thread."), *Name);
		return false;
	}
	if (Tools.Remove(Name) > 0)
	{
		++ToolsVersion;
		return true;
	}
	return false;
}

void FKawnMcpToolRegistry::Reset()
{
	if (!IsInGameThread())
	{
		UE_LOG(LogKawnMcp, Error, TEXT("ToolRegistry::Reset must be called on the game thread."));
		return;
	}
	Tools.Empty();
	++ToolsVersion;
}

bool FKawnMcpToolRegistry::Contains(const FString& Name) const
{
	return Tools.Contains(Name);
}

bool FKawnMcpToolRegistry::FindHandler(const FString& Name, FKawnMcpToolHandler& OutHandler) const
{
	if (!IsInGameThread())
	{
		UE_LOG(LogKawnMcp, Error, TEXT("FindHandler must be called on the game thread."));
		return false;
	}
	if (const FToolEntry* Entry = Tools.Find(Name))
	{
		OutHandler = Entry->Handler;
		return true;
	}
	return false;
}

EKawnMcpToolKind FKawnMcpToolRegistry::GetKind(const FString& Name) const
{
	const FToolEntry* Entry = Tools.Find(Name);
	return Entry ? Entry->Kind : EKawnMcpToolKind::Unspecified;
}

double FKawnMcpToolRegistry::GetTimeoutSeconds(const FString& Name) const
{
	const FToolEntry* Entry = Tools.Find(Name);
	return Entry ? Entry->TimeoutSeconds : DefaultTimeoutSeconds;
}

bool FKawnMcpToolRegistry::IsSlow(const FString& Name) const
{
	const FToolEntry* Entry = Tools.Find(Name);
	return Entry && Entry->bSlow;
}

FString FKawnMcpToolRegistry::GetToolset(const FString& Name) const
{
	const FToolEntry* Entry = Tools.Find(Name);
	return Entry ? Entry->Toolset : FString();
}

TFunction<void()> FKawnMcpToolRegistry::GetCancellation(const FString& Name) const
{
	const FToolEntry* Entry = Tools.Find(Name);
	return Entry ? Entry->Cancel : TFunction<void()>();
}

TArray<FString> FKawnMcpToolRegistry::ListNames() const
{
	TArray<FString> Names;
	Tools.GetKeys(Names);
	Names.Sort();
	return Names;
}

TSharedPtr<FJsonObject> FKawnMcpToolRegistry::Describe(const FString& Name) const
{
	const FToolEntry* Entry = Tools.Find(Name);
	if (!Entry)
	{
		return nullptr;
	}

	const bool bReadOnly = Entry->Kind == EKawnMcpToolKind::ReadOnly;
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("name"), Name);
	Json->SetStringField(TEXT("description"), Entry->Description);
	Json->SetObjectField(TEXT("inputSchema"), Entry->InputSchema);
	Json->SetStringField(TEXT("toolset"), Entry->Toolset);
	Json->SetStringField(TEXT("kind"), bReadOnly ? TEXT("read_only") : TEXT("changes_world"));
	Json->SetBoolField(TEXT("slow"), Entry->bSlow);
	Json->SetNumberField(TEXT("timeout_s"), Entry->TimeoutSeconds);

	TSharedPtr<FJsonObject> Annotations = MakeShared<FJsonObject>();
	Annotations->SetBoolField(TEXT("readOnlyHint"), bReadOnly);
	if (!bReadOnly)
	{
		Annotations->SetBoolField(TEXT("destructiveHint"), !Entry->bAdditiveOnly);
	}
	Annotations->SetBoolField(TEXT("openWorldHint"), Entry->bOpenWorld);
	Json->SetObjectField(TEXT("annotations"), Annotations);
	return Json;
}

TArray<TSharedPtr<FJsonValue>> FKawnMcpToolRegistry::ListTools() const
{
	TArray<TSharedPtr<FJsonValue>> Out;
	if (!IsInGameThread())
	{
		UE_LOG(LogKawnMcp, Error, TEXT("ListTools must be called on the game thread."));
		return Out;
	}
	const TArray<FString> Names = ListNames();
	Out.Reserve(Names.Num());
	for (const FString& Name : Names)
	{
		if (TSharedPtr<FJsonObject> Desc = Describe(Name))
		{
			Out.Add(MakeShared<FJsonValueObject>(Desc));
		}
	}
	return Out;
}

bool FKawnMcpToolRegistry::ListToolsPage(
	const FString& Cursor,
	int32 PageSize,
	TArray<TSharedPtr<FJsonValue>>& OutTools,
	FString& OutNext,
	FString& OutError) const
{
	OutTools.Reset();
	OutNext.Reset();
	OutError.Reset();

	if (!IsInGameThread())
	{
		OutError = TEXT("ListToolsPage must be called on the game thread.");
		return false;
	}

	int32 Offset = 0;
	if (!ParseCursorOffset(Cursor, Offset))
	{
		OutError = TEXT("Invalid cursor: expected non-negative integer offset.");
		return false;
	}

	const TArray<FString> Names = ListNames();
	if (Offset > Names.Num() || (Offset > 0 && Offset == Names.Num()))
	{
		OutError = TEXT("Invalid cursor: offset out of range.");
		return false;
	}

	const int32 ClampedSize = FMath::Clamp(PageSize > 0 ? PageSize : DefaultListPageSize, 1, 200);
	const int32 End = FMath::Min(Names.Num(), Offset + ClampedSize);
	OutTools.Reserve(End - Offset);
	for (int32 Index = Offset; Index < End; ++Index)
	{
		if (TSharedPtr<FJsonObject> Desc = Describe(Names[Index]))
		{
			OutTools.Add(MakeShared<FJsonValueObject>(Desc));
		}
	}
	if (End < Names.Num())
	{
		OutNext = LexToString(End);
	}
	return true;
}

TSharedPtr<FJsonObject> FKawnMcpToolRegistry::ListToolsetsJson() const
{
	TMap<FString, TArray<FString>> Groups;
	for (const FString& Name : ListNames())
	{
		const FToolEntry& Entry = Tools[Name];
		Groups.FindOrAdd(Entry.Toolset).Add(Name);
	}

	TArray<FString> SetNames;
	Groups.GetKeys(SetNames);
	SetNames.Sort();

	TArray<TSharedPtr<FJsonValue>> ToolsetRows;
	for (const FString& SetName : SetNames)
	{
		const TArray<FString>& Members = Groups[SetName];
		TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("name"), SetName);
		Row->SetNumberField(TEXT("count"), Members.Num());
		TArray<TSharedPtr<FJsonValue>> ToolNameVals;
		for (const FString& Member : Members)
		{
			ToolNameVals.Add(MakeShared<FJsonValueString>(Member));
		}
		Row->SetArrayField(TEXT("tools"), ToolNameVals);
		ToolsetRows.Add(MakeShared<FJsonValueObject>(Row));
	}

	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetArrayField(TEXT("toolsets"), ToolsetRows);
	Out->SetNumberField(TEXT("total_tools"), Tools.Num());
	Out->SetNumberField(TEXT("tools_version"), static_cast<double>(ToolsVersion));
	return Out;
}

TArray<TSharedPtr<FJsonValue>> FKawnMcpToolRegistry::SearchTools(
	const FString& Query,
	const FString& ToolsetFilter,
	const FString& KindFilter,
	bool bIncludeSchema,
	int32 Limit) const
{
	const FString QueryLower = Query.ToLower();
	const int32 MaxResults = FMath::Clamp(Limit > 0 ? Limit : 50, 1, 200);

	TArray<TSharedPtr<FJsonValue>> Matches;
	for (const FString& Name : ListNames())
	{
		const FToolEntry& Entry = Tools[Name];
		const FString KindStr = Entry.Kind == EKawnMcpToolKind::ReadOnly ? TEXT("read_only") : TEXT("changes_world");

		if (!ToolsetFilter.IsEmpty() && !Entry.Toolset.Equals(ToolsetFilter, ESearchCase::IgnoreCase))
		{
			continue;
		}
		if (!KindFilter.IsEmpty() && !KindStr.Equals(KindFilter, ESearchCase::IgnoreCase))
		{
			continue;
		}
		if (!QueryLower.IsEmpty()
			&& !Name.ToLower().Contains(QueryLower)
			&& !Entry.Description.ToLower().Contains(QueryLower)
			&& !Entry.Toolset.ToLower().Contains(QueryLower))
		{
			continue;
		}

		if (bIncludeSchema)
		{
			if (TSharedPtr<FJsonObject> Full = Describe(Name))
			{
				Matches.Add(MakeShared<FJsonValueObject>(Full));
			}
		}
		else
		{
			TSharedPtr<FJsonObject> Compact = MakeShared<FJsonObject>();
			Compact->SetStringField(TEXT("name"), Name);
			Compact->SetStringField(TEXT("toolset"), Entry.Toolset);
			Compact->SetStringField(TEXT("kind"), KindStr);
			Compact->SetStringField(TEXT("description"), Entry.Description);
			Matches.Add(MakeShared<FJsonValueObject>(Compact));
		}

		if (Matches.Num() >= MaxResults)
		{
			break;
		}
	}
	return Matches;
}
