// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#include "KawnMcpJobManager.h"
#include "Misc/Guid.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

FString FKawnMcpJobManager::Start(const FString& ToolName, double NowSeconds)
{
	check(IsInGameThread());
	Prune(NowSeconds);

	int32 RunningCount = 0;
	for (const TPair<FString, FJobEntry>& Pair : Entries)
	{
		if (Pair.Value.Status == TEXT("running"))
		{
			++RunningCount;
		}
	}
	if (RunningCount >= MaxRunning)
	{
		return FString();
	}

	const FString JobId = FString::Printf(TEXT("job-%s-%llu"), *Prefix, static_cast<unsigned long long>(++StartCounter));
	FJobEntry Entry;
	Entry.ToolName = ToolName;
	Entry.Status = TEXT("running");
	Entry.StartedAt = NowSeconds;
	Entry.Order = StartCounter;
	Entries.Add(JobId, MoveTemp(Entry));
	return JobId;
}

void FKawnMcpJobManager::Finish(const FString& JobId, const TSharedPtr<FJsonObject>& Result, bool bFailed, double NowSeconds)
{
	check(IsInGameThread());
	FJobEntry* Entry = Entries.Find(JobId);
	if (!Entry || Entry->Status != TEXT("running"))
	{
		return;
	}

	FString Serialized;
	if (Result.IsValid())
	{
		FJsonSerializer::Serialize(Result.ToSharedRef(), TJsonWriterFactory<>::Create(&Serialized));
	}

	if (!Result.IsValid() || FTCHARToUTF8(*Serialized).Length() > MaxResultBytes)
	{
		Entry->Result = FKawnMcpResult::Error(TEXT("job_result_too_large: exceeds 4 MiB limit.")).ToJson();
		bFailed = true;
	}
	else
	{
		// Deep-copy via serialize/deserialize so handlers cannot mutate retained results afterwards.
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Serialized), Entry->Result);
	}

	Entry->Status = bFailed ? TEXT("failed") : TEXT("done");
	Entry->FinishedAt = NowSeconds;
	Entry->Order = ++CompletionCounter;
	Prune(NowSeconds);
}

void FKawnMcpJobManager::Cancel(const FString& JobId, double NowSeconds)
{
	check(IsInGameThread());
	FJobEntry* Entry = Entries.Find(JobId);
	if (!Entry || Entry->Status != TEXT("running"))
	{
		return;
	}

	Entry->Status = TEXT("cancelled");
	Entry->FinishedAt = NowSeconds;
	Entry->Order = ++CompletionCounter;
	Entry->Result = FKawnMcpResult::Error(TEXT("Job cancelled.")).ToJson();
	Prune(NowSeconds);
}

TSharedPtr<FJsonObject> FKawnMcpJobManager::Get(const FString& JobId, double NowSeconds)
{
	check(IsInGameThread());
	Prune(NowSeconds);

	const FJobEntry* Entry = Entries.Find(JobId);
	if (!Entry)
	{
		return nullptr;
	}

	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetStringField(TEXT("job_id"), JobId);
	Out->SetStringField(TEXT("tool"), Entry->ToolName);
	Out->SetStringField(TEXT("status"), Entry->Status);
	const double Elapsed = (Entry->Status == TEXT("running") ? NowSeconds : Entry->FinishedAt) - Entry->StartedAt;
	Out->SetNumberField(TEXT("elapsed_s"), FMath::Max(0.0, Elapsed));
	if (Entry->Result.IsValid())
	{
		Out->SetObjectField(TEXT("result"), Entry->Result);
	}
	return Out;
}

TArray<TSharedPtr<FJsonValue>> FKawnMcpJobManager::List(double NowSeconds, bool bIncludeResult)
{
	check(IsInGameThread());
	Prune(NowSeconds);

	TArray<FString> Ids;
	Entries.GetKeys(Ids);
	Ids.Sort();

	TArray<TSharedPtr<FJsonValue>> Out;
	Out.Reserve(Ids.Num());
	for (const FString& JobId : Ids)
	{
		const FJobEntry& Entry = Entries[JobId];
		TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("job_id"), JobId);
		Row->SetStringField(TEXT("tool"), Entry.ToolName);
		Row->SetStringField(TEXT("status"), Entry.Status);
		const double Elapsed = (Entry.Status == TEXT("running") ? NowSeconds : Entry.FinishedAt) - Entry.StartedAt;
		Row->SetNumberField(TEXT("elapsed_s"), FMath::Max(0.0, Elapsed));
		if (bIncludeResult && Entry.Result.IsValid())
		{
			Row->SetObjectField(TEXT("result"), Entry.Result);
		}
		Out.Add(MakeShared<FJsonValueObject>(Row));
	}
	return Out;
}

void FKawnMcpJobManager::Prune(double NowSeconds)
{
	TArray<FString> Completed;
	for (auto It = Entries.CreateIterator(); It; ++It)
	{
		if (It.Value().Status == TEXT("running"))
		{
			continue;
		}
		if (NowSeconds - It.Value().FinishedAt >= RetentionSeconds)
		{
			It.RemoveCurrent();
		}
		else
		{
			Completed.Add(It.Key());
		}
	}

	if (Completed.Num() > MaxRetained)
	{
		Completed.Sort([this](const FString& A, const FString& B)
		{
			return Entries[A].Order < Entries[B].Order;
		});
		const int32 ToRemove = Completed.Num() - MaxRetained;
		for (int32 Index = 0; Index < ToRemove; ++Index)
		{
			Entries.Remove(Completed[Index]);
		}
	}
}
