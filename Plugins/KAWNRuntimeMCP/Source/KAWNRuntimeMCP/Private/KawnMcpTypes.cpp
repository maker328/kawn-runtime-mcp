// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

#include "KawnMcpTypes.h"
#include "Misc/Base64.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

FKawnMcpResult FKawnMcpResult::TextResult(const FString& Text)
{
	FKawnMcpResult Out;
	Out.Content.Add({TEXT("text"), Text, FString(), FString()});
	return Out;
}

FKawnMcpResult FKawnMcpResult::JsonResult(const TSharedPtr<FJsonObject>& Obj)
{
	if (!Obj.IsValid())
	{
		return Error(TEXT("Missing JSON result object."));
	}
	FString Serialized;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Serialized);
	if (!FJsonSerializer::Serialize(Obj.ToSharedRef(), Writer))
	{
		return Error(TEXT("Failed to serialize JSON result object."));
	}
	return TextResult(Serialized);
}

FKawnMcpResult FKawnMcpResult::Error(const FString& Message)
{
	FKawnMcpResult Out = TextResult(Message);
	Out.bIsError = true;
	return Out;
}

FKawnMcpResult FKawnMcpResult::Image(const TArray<uint8>& PngBytes, const FString& Caption)
{
	if (PngBytes.IsEmpty())
	{
		return Error(TEXT("Empty PNG image buffer."));
	}
	FKawnMcpResult Out;
	if (!Caption.IsEmpty())
	{
		Out.Content.Add({TEXT("text"), Caption, FString(), FString()});
	}
	Out.Content.Add({TEXT("image"), FString(), FBase64::Encode(PngBytes), TEXT("image/png")});
	return Out;
}

TSharedPtr<FJsonObject> FKawnMcpResult::ToJson() const
{
	TArray<TSharedPtr<FJsonValue>> Items;
	bool bInvalidBlock = false;
	for (const FKawnMcpContent& Block : Content)
	{
		TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
		if (Block.Type == TEXT("text"))
		{
			Entry->SetStringField(TEXT("type"), TEXT("text"));
			Entry->SetStringField(TEXT("text"), Block.Text);
		}
		else if (Block.Type == TEXT("image") && !Block.Base64Data.IsEmpty() && !Block.MimeType.IsEmpty())
		{
			Entry->SetStringField(TEXT("type"), TEXT("image"));
			Entry->SetStringField(TEXT("data"), Block.Base64Data);
			Entry->SetStringField(TEXT("mimeType"), Block.MimeType);
		}
		else
		{
			bInvalidBlock = true;
			Entry->SetStringField(TEXT("type"), TEXT("text"));
			Entry->SetStringField(TEXT("text"), TEXT("Tool returned invalid MCP content block."));
		}
		Items.Add(MakeShared<FJsonValueObject>(Entry));
	}

	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetArrayField(TEXT("content"), Items);
	Root->SetBoolField(TEXT("isError"), bIsError || bInvalidBlock);
	return Root;
}

namespace KawnMcpSchema
{
	TSharedPtr<FJsonObject> EmptyObject()
	{
		TSharedPtr<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("object"));
		Schema->SetObjectField(TEXT("properties"), MakeShared<FJsonObject>());
		Schema->SetBoolField(TEXT("additionalProperties"), false);
		return Schema;
	}

	TSharedPtr<FJsonObject> FromPropertiesJson(
		const FString& PropertiesJson,
		const FString& RequiredJson,
		bool bAdditionalProperties)
	{
		TSharedPtr<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("object"));

		TSharedPtr<FJsonObject> PropsObj;
		if (!PropertiesJson.IsEmpty())
		{
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PropertiesJson), PropsObj);
		}
		Schema->SetObjectField(TEXT("properties"), PropsObj.IsValid() ? PropsObj : MakeShared<FJsonObject>());

		TArray<TSharedPtr<FJsonValue>> ReqArr;
		if (!RequiredJson.IsEmpty())
		{
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(RequiredJson), ReqArr);
		}
		if (!ReqArr.IsEmpty())
		{
			Schema->SetArrayField(TEXT("required"), ReqArr);
		}
		Schema->SetBoolField(TEXT("additionalProperties"), bAdditionalProperties);
		return Schema;
	}
}
