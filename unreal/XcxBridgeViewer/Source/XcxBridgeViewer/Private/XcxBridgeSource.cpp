#include "XcxBridgeSource.h"

#include "Misc/FileHelper.h"
#include <atomic>

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <windows.h>
#include <tlhelp32.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif

using namespace XcxBridge;

namespace
{
	template <typename T> T Get(const uint8* B, int32 Off)
	{
		T V;
		FMemory::Memcpy(&V, B + Off, sizeof V);
		return V;
	}

	// The block's counter. The view is mapped read-only, so no interlocked instruction (they write); an aligned 8-byte
	// load is atomic on x64, and the fences keep the compiler from moving the sample copy across it.
	uint64 ReadCounter(const uint8* Block)
	{
		const uint64 V = *reinterpret_cast<const volatile uint64*>(Block + XBM_OFF_SEQ);
		std::atomic_thread_fence(std::memory_order_acquire);
		return V;
	}
}

FXcxBridgeSource::~FXcxBridgeSource() { Detach(); }

void FXcxBridgeSource::OpenLive(uint32 InPid)
{
	Detach();
	bLive = true;
	WantPid = InPid;
	State = EState::NoGame;
	NextAttach = 0;
}

bool FXcxBridgeSource::OpenReplay(const FString& Path, double InRate)
{
	Detach();
	bLive = false;
	Rate = InRate > 0 ? InRate : 1.0;
	Samples.Reset();
	TArray<uint8> Data;
	if (!FFileHelper::LoadFileToArray(Data, *Path))
	{
		Error = FString::Printf(TEXT("cannot read %s"), *Path);
		State = EState::Failed;
		return false;
	}
	// Every sample of a recording has the size its first one gives (version 2, or 1 from an older game).
	const int32 Stride = Data.Num() >= 8 && Get<uint16>(Data.GetData(), XBR_OFF_BYTES) == XBR_LEADER_ONLY_BYTES
		? (int32)XBR_LEADER_ONLY_BYTES : (int32)XBR_SAMPLE_BYTES;
	for (int32 Off = 0; Off + Stride <= Data.Num(); Off += Stride)
	{
		FXcxSample S;
		if (!S.Parse(Data.GetData() + Off, Error))
		{
			Error = FString::Printf(TEXT("%s, offset %d: %s"), *Path, Off, *Error);
			State = EState::Failed;
			return false;
		}
		Samples.Add(MoveTemp(S));
	}
	if (Samples.IsEmpty())
	{
		Error = FString::Printf(TEXT("%s holds no whole sample"), *Path);
		State = EState::Failed;
		return false;
	}
	State = EState::Replay;
	Start = -1;
	Index = LastReturned = -1;
	return true;
}

bool FXcxBridgeSource::Hold(uint64 Seq)
{
	HoldIndex = -1;
	if (!Seq) return true;
	for (int32 I = 0; I < Samples.Num(); I++)
		if (Samples[I].Seq == Seq)
		{
			HoldIndex = I;
			return true;
		}
	return false;
}

bool FXcxBridgeSource::Tick(double Now, FXcxSample& Out)
{
	if (!bLive)
	{
		if (State == EState::Failed || Samples.IsEmpty()) return false;
		if (HoldIndex >= 0)
			Index = HoldIndex;
		else
		{
			if (Start < 0) Start = Now, Index = 0;
			const uint64 T0 = Samples[0].TimeNs;
			const double Elapsed = (Now - Start) * Rate * 1e9;
			while (Index + 1 < Samples.Num() && double(Samples[Index + 1].TimeNs - T0) <= Elapsed) Index++;
			State = Index + 1 < Samples.Num() ? EState::Replay : EState::ReplayEnded;
		}
		if (Index == LastReturned) return false;
		LastReturned = Index;
		Out = Samples[Index];
		return true;
	}

#if PLATFORM_WINDOWS
	if (Block && !Alive())
	{
		UE_LOG(LogTemp, Display, TEXT("xcx viewer: pid %u has gone"), Pid);
		Detach();
		State = EState::NoGame;
	}
	if (!Block)
	{
		if (Now < NextAttach) return false;
		NextAttach = Now + 0.5;
		if (WantPid)
			TryAttach(WantPid);
		else
		{
			HANDLE Snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
			if (Snap != INVALID_HANDLE_VALUE)
			{
				PROCESSENTRY32W E;
				E.dwSize = sizeof E;
				for (BOOL Ok = Process32FirstW(Snap, &E); Ok && !Block; Ok = Process32NextW(Snap, &E))
					if (!FCString::Stricmp(E.szExeFile, TEXT("xcx.exe"))) TryAttach(E.th32ProcessID);
				CloseHandle(Snap);
			}
		}
		if (!Block) return false;
		LastChange = Now;
	}
	// The sequence-counter check: keep a copy only if the counter was even (no write in progress) and the same before
	// and after it. A few tries, then the previous sample stays: the game never waits for us.
	uint8 Copy[XBR_SAMPLE_BYTES];
	for (int Try = 0; Try < 4; Try++)
	{
		const uint64 S1 = ReadCounter(Block);
		if (!S1)
		{
			State = EState::Waiting;
			return false;
		}
		if (S1 & 1)
		{
			TurnedDownCount++;
			continue;
		}
		if (S1 == LastCounter)
		{
			if (Now - LastChange > StaleSeconds) State = EState::Stale;
			return false;
		}
		FMemory::Memcpy(Copy, Block + XBM_OFF_SAMPLE, XBR_SAMPLE_BYTES);
		const uint64 PublishNs = Get<uint64>(Block, XBM_OFF_TIME);
		std::atomic_thread_fence(std::memory_order_acquire);
		if (ReadCounter(Block) != S1)
		{
			TurnedDownCount++;
			continue;
		}
		FXcxSample S;
		if (!S.Parse(Copy, Error)) return false;
		if (LastCounter) MissedCount += (S1 - LastCounter) / 2 - 1;
		LastCounter = S1;
		LastPublishNs = PublishNs;
		LastChange = Now;
		State = EState::Live;
		Out = MoveTemp(S);
		return true;
	}
#endif
	return false;
}

bool FXcxBridgeSource::TryAttach(uint32 Candidate)
{
#if PLATFORM_WINDOWS
	const FString Name = FString::Printf(TEXT("Local\\xcx-bridge-%u"), Candidate);
	HANDLE H = OpenFileMappingW(FILE_MAP_READ, false, *Name);
	if (!H) return false;
	const uint8* B = static_cast<const uint8*>(MapViewOfFile(H, FILE_MAP_READ, 0, 0, 0));
	if (!B)
	{
		CloseHandle(H);
		return false;
	}
	const uint32 Magic = Get<uint32>(B, XBM_OFF_MAGIC), Bytes = Get<uint32>(B, XBM_OFF_BYTES);
	const uint32 Version = Get<uint16>(B, XBM_OFF_VERSION), Header = Get<uint16>(B, XBM_OFF_HEADER);
	const uint32 SampleBytes = Get<uint32>(B, XBM_OFF_SAMPLE_BYTES), BlockPid = Get<uint32>(B, XBM_OFF_PID);
	FString Why;
	if (Magic != XBM_MAGIC)
		Why = FString::Printf(TEXT("magic %08x, not %08x"), Magic, XBM_MAGIC);
	else if (Version != XBM_VERSION)
		Why = FString::Printf(TEXT("version %u, this viewer knows %u"), Version, XBM_VERSION);
	else if (Header != XBM_HEADER_BYTES || Bytes != XBM_BYTES || SampleBytes != XBR_SAMPLE_BYTES)
		Why = FString::Printf(TEXT("header %u, block %u, sample %u bytes; version %u has %u, %u, %u"), Header, Bytes,
			SampleBytes, XBM_VERSION, XBM_HEADER_BYTES, XBM_BYTES, XBR_SAMPLE_BYTES);
	else if (BlockPid != Candidate)
		Why = FString::Printf(TEXT("written by pid %u"), BlockPid);
	if (!Why.IsEmpty())
	{
		Error = FString::Printf(TEXT("%s refused: %s"), *Name, *Why);
		if (!Refused.Contains(Candidate)) UE_LOG(LogTemp, Warning, TEXT("xcx viewer: %s"), *Error);
		Refused.Add(Candidate);
		UnmapViewOfFile(B);
		CloseHandle(H);
		return false;
	}
	Mapping = H;
	Block = B;
	Pid = Candidate;
	ProcessHandle = OpenProcess(SYNCHRONIZE, false, Candidate);
	LastCounter = 0;
	State = EState::Waiting;
	Error.Reset();
	UE_LOG(LogTemp, Display, TEXT("xcx viewer: attached to %s"), *Name);
	return true;
#else
	return false;
#endif
}

bool FXcxBridgeSource::Alive() const
{
#if PLATFORM_WINDOWS
	if (Get<uint32>(Block, XBM_OFF_STATE) == XBM_CLOSED) return false;
	return !ProcessHandle || WaitForSingleObject(ProcessHandle, 0) == WAIT_TIMEOUT;
#else
	return false;
#endif
}

void FXcxBridgeSource::Detach()
{
#if PLATFORM_WINDOWS
	if (Block) UnmapViewOfFile(Block);
	if (Mapping) CloseHandle(Mapping);
	if (ProcessHandle) CloseHandle(ProcessHandle);
#endif
	Block = nullptr;
	Mapping = ProcessHandle = nullptr;
	Pid = 0;
}

FString FXcxBridgeSource::Describe() const
{
	switch (State)
	{
	case EState::NoGame:
		return WantPid ? FString::Printf(TEXT("no game connected (waiting for pid %u with XCX_BRIDGE_SHARE=1)"), WantPid)
		               : TEXT("no game connected (waiting for an xcx.exe with XCX_BRIDGE_SHARE=1)");
	case EState::Waiting: return FString::Printf(TEXT("pid %u: attached, nothing published yet"), Pid);
	case EState::Live: return FString::Printf(TEXT("live, pid %u"), Pid);
	case EState::Stale: return FString::Printf(TEXT("STALE: pid %u has published nothing new for over %.1f s"), Pid, StaleSeconds);
	case EState::Replay: return FString::Printf(TEXT("replay, sample %d of %d"), Index + 1, Samples.Num());
	case EState::ReplayEnded: return FString::Printf(TEXT("replay ended (%d samples)"), Samples.Num());
	case EState::Failed: return FString::Printf(TEXT("replay failed: %s"), *Error);
	}
	return TEXT("?");
}
