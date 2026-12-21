#include "XcxBridgeSample.h"

namespace
{
	template <typename T> T Get(const uint8* B, int32 Off)
	{
		T V;
		FMemory::Memcpy(&V, B + Off, sizeof V);   // little-endian, as Win64 is
		return V;
	}
}

bool FXcxSample::Parse(const uint8* B, FString& Error)
{
	using namespace XcxBridge;
	const uint32 Magic = Get<uint32>(B, XBR_OFF_MAGIC);
	const uint16 Version = Get<uint16>(B, XBR_OFF_VERSION), Bytes = Get<uint16>(B, XBR_OFF_BYTES);
	if (Magic != XBR_MAGIC)
	{
		Error = FString::Printf(TEXT("sample magic %08x, not %08x"), Magic, XBR_MAGIC);
		return false;
	}
	if (Version != XBR_VERSION || Bytes != XBR_SAMPLE_BYTES)
	{
		Error = FString::Printf(TEXT("sample version %u, %u bytes; this viewer knows version %u, %u bytes"), Version,
			Bytes, XBR_VERSION, XBR_SAMPLE_BYTES);
		return false;
	}
	FMemory::Memcpy(Raw, B, XBR_SAMPLE_BYTES);
	char BuildChars[9] = {};
	FMemory::Memcpy(BuildChars, B + XBR_OFF_BUILD, 8);
	Build = ANSI_TO_TCHAR(BuildChars);
	Session = Get<uint64>(B, XBR_OFF_SESSION);
	Scene = Get<uint32>(B, XBR_OFF_SCENE);
	Zone = Get<uint32>(B, XBR_OFF_ZONE);
	Flags = Get<uint32>(B, XBR_OFF_FLAGS);
	Seq = Get<uint64>(B, XBR_OFF_SEQ);
	Update = Get<uint64>(B, XBR_OFF_UPDATE);
	Frame = Get<uint64>(B, XBR_OFF_FRAME);
	TimeNs = Get<uint64>(B, XBR_OFF_TIME);
	FMemory::Memcpy(View, B + XBR_OFF_VIEW, sizeof View);
	FMemory::Memcpy(Proj, B + XBR_OFF_PROJ, sizeof Proj);
	FMemory::Memcpy(Viewport, B + XBR_OFF_VIEWPORT, sizeof Viewport);
	FMemory::Memcpy(Target, B + XBR_OFF_TARGET, sizeof Target);
	FMemory::Memcpy(&Pos, B + XBR_OFF_POS, sizeof Pos);
	Facing = Get<float>(B, XBR_OFF_FACING);
	return true;
}
