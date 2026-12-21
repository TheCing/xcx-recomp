#include "XcxBackgroundOut.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Misc/FileHelper.h"
#include "Framework/Application/SlateApplication.h"
#include "RHICommandList.h"
#include "RHIGPUReadback.h"
#include "RenderingThread.h"
#include "Rendering/SlateRenderer.h"
#include "Slate/SlateViewportProvider.h"
#include "Widgets/SWindow.h"
#include <atomic>

#include "Windows/AllowWindowsPlatformTypes.h"
#include <windows.h>
#include "Windows/HideWindowsPlatformTypes.h"

namespace
{
	uint32 Get32(const uint8* P) { uint32 V; FMemory::Memcpy(&V, P, 4); return V; }
	void Put32(uint8* P, uint32 V) { FMemory::Memcpy(P, &V, 4); }
	void Put64(uint8* P, uint64 V) { FMemory::Memcpy(P, &V, 8); }
	std::atomic_ref<uint64> Counter(uint8* P) { return std::atomic_ref<uint64>(*reinterpret_cast<uint64*>(P)); }
}

FXcxBackgroundOut::~FXcxBackgroundOut() { Close(); }

void FXcxBackgroundOut::SetFrame(uint32 Pid, uint64 Stamp, bool bValid, float Ahead)
{
	if (!Handle.IsValid() && FSlateApplication::IsInitialized() && GEngine && GEngine->GameViewport)
	{
		TSharedPtr<SWindow> W = GEngine->GameViewport->GetWindow();
		if (W.IsValid())
		{
			Window = W.Get();
			Handle = FSlateApplication::Get().GetRenderer()->OnBackBufferReadyToPresent().AddSP(
				this, &FXcxBackgroundOut::OnBackBuffer);
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: each frame of this window goes to the game's background block"));
		}
	}
	// ahead of this frame's drawing in the render thread's queue: the present that follows shows this camera
	ENQUEUE_RENDER_COMMAND(XcxBackgroundStamp)([Self = AsShared(), Pid, Stamp, bValid, Ahead](FRHICommandListImmediate&)
	{
		Self->RTPid = Pid, Self->RTStamp = Stamp, Self->RTValid = bValid, Self->RTAhead = Ahead;
		Self->RTAtStamp = Self->Block ? Counter(Self->Block + OffNow).load(std::memory_order_acquire) : 0;
	});
}

void FXcxBackgroundOut::Stop()
{
	if (Handle.IsValid() && FSlateApplication::IsInitialized())
		FSlateApplication::Get().GetRenderer()->OnBackBufferReadyToPresent().Remove(Handle);
	Handle.Reset();
	FlushRenderingCommands();   // no present is using the block or the readbacks any more
	for (FCopy& C : Ring) C.Readback.Reset(), C.bBusy = false;
	Close();
	if (!LogPath.IsEmpty())
		FFileHelper::SaveStringToFile(TEXT("stamp,at_stamp,at_copy,at_write,ahead\n") + FString::Join(LogLines, TEXT("\n")) + TEXT("\n"), *LogPath);
}

bool FXcxBackgroundOut::Open(uint32 Pid)
{
	Close();
	const FString Name = FString::Printf(TEXT("Local\\xcx-bridge-bg-%u"), Pid);
	HANDLE H = OpenFileMappingW(FILE_MAP_ALL_ACCESS, false, *Name);
	if (!H) return false;
	uint8* B = static_cast<uint8*>(MapViewOfFile(H, FILE_MAP_ALL_ACCESS, 0, 0, 0));
	if (!B)
	{
		CloseHandle(H);
		return false;
	}
	if (Get32(B) != Magic || (Get32(B + OffVersion) & 0xffff) != Version || Get32(B + OffMaxW) != MaxW ||
		Get32(B + OffMaxH) != MaxH)
	{
		UE_LOG(LogTemp, Error, TEXT("xcx viewer: %s is not a version %u background block: not written to"), *Name, Version);
		UnmapViewOfFile(B);
		CloseHandle(H);
		return false;
	}
	Mapping = H, Block = B, BlockPid = Pid;
	UE_LOG(LogTemp, Display, TEXT("xcx viewer: writing frames to %s"), *Name);
	return true;
}

void FXcxBackgroundOut::Close()
{
	if (Block) UnmapViewOfFile(Block);
	if (Mapping) CloseHandle(static_cast<HANDLE>(Mapping));
	Block = nullptr, Mapping = nullptr, BlockPid = 0;
}

// One picture into the slot with the older one (runtime/xcx_bridge_bg.h xbg_publish), converted row by row from the
// readback to RGBA bytes.
void FXcxBackgroundOut::Write(const uint8* Src, int32 PitchPixels, const FCopy& C)
{
	const uint64 A = Counter(Block + HeaderBytes).load(std::memory_order_relaxed);
	const uint64 B = Counter(Block + HeaderBytes + SlotBytes).load(std::memory_order_relaxed);
	const uint32 K = A <= B ? 0 : 1;
	const uint64 Top = ((A > B ? A : B) + 1) & ~1ull;
	uint8* S = Block + HeaderBytes + K * SlotBytes;
	Counter(S).store(Top + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	Put32(S + SlotW, C.W);
	Put32(S + SlotH, C.H);
	Put64(S + SlotStamp, C.Stamp);
	LARGE_INTEGER Q, F;
	QueryPerformanceCounter(&Q), QueryPerformanceFrequency(&F);
	Put64(S + SlotTime, (uint64)((double)Q.QuadPart * 1e9 / (double)F.QuadPart));
	Put32(S + SlotProducer, FPlatformProcess::GetCurrentProcessId());
	Put32(S + SlotFormat, FormatRGBA8);
	Put32(S + SlotAhead, (uint32)FMath::Max(0, FMath::RoundToInt(C.Ahead * 1000)));
	uint8* Dst = S + SlotPixels;
	for (int32 Y = 0; Y < C.H; Y++)
	{
		const uint8* Row = Src + (size_t)Y * PitchPixels * 4;
		uint8* Out = Dst + (size_t)Y * C.W * 4;
		if (C.Format == PF_B8G8R8A8)
			for (int32 X = 0; X < C.W; X++)
				Out[4 * X] = Row[4 * X + 2], Out[4 * X + 1] = Row[4 * X + 1], Out[4 * X + 2] = Row[4 * X], Out[4 * X + 3] = 255;
		else if (C.Format == PF_R8G8B8A8)
			for (int32 X = 0; X < C.W; X++)
				Out[4 * X] = Row[4 * X], Out[4 * X + 1] = Row[4 * X + 1], Out[4 * X + 2] = Row[4 * X + 2], Out[4 * X + 3] = 255;
		else   // PF_A2B10G10R10: red in the low ten bits
			for (int32 X = 0; X < C.W; X++)
			{
				const uint32 V = Get32(Row + 4 * X);
				Out[4 * X] = (uint8)((V & 1023) >> 2), Out[4 * X + 1] = (uint8)(((V >> 10) & 1023) >> 2);
				Out[4 * X + 2] = (uint8)(((V >> 20) & 1023) >> 2), Out[4 * X + 3] = 255;
			}
	}
	Counter(S).store(Top + 2, std::memory_order_release);
}

// The newest copy the GPU has finished into the block; older finished ones are dropped.
void FXcxBackgroundOut::WriteNewest()
{
	FCopy* Best = nullptr;
	for (FCopy& C : Ring)
		if (C.bBusy && C.Readback->IsReady())
		{
			if (Best && Best->Order > C.Order) { C.bBusy = false, Superseded++; continue; }
			if (Best) Best->bBusy = false, Superseded++;
			Best = &C;
		}
	if (Best)
	{
		if (Block)
		{
			int32 Pitch = 0;
			if (const uint8* Px = static_cast<const uint8*>(Best->Readback->Lock(Pitch)))
			{
				Write(Px, Pitch, *Best);
				const uint64 GameNow = Counter(Block + OffNow).load(std::memory_order_acquire);
				const uint64 Age = GameNow > Best->Stamp ? GameNow - Best->Stamp : 0;
				AgeSum += Age, AgeMax = FMath::Max(AgeMax, Age), Written++;
				if (!LogPath.IsEmpty())
					LogLines.Add(FString::Printf(TEXT("%llu,%llu,%llu,%llu,%.3f"), Best->Stamp, Best->AtStamp, Best->AtCopy,
						GameNow, Best->Ahead));
			}
			Best->Readback->Unlock();
		}
		Best->bBusy = false;
		if (Written == 600)
		{
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: 600 frames to the game (%dx%d), %.2f game frames old when written "
				"on average, %llu at most; %u copies dropped for a newer one, %u frames not copied (no readback free)"),
				Best->W, Best->H, (double)AgeSum / Written, AgeMax, Superseded, NoneFree);
			Written = NoneFree = Superseded = 0, AgeSum = AgeMax = 0;
		}
	}
}

void FXcxBackgroundOut::OnBackBuffer(SWindow& InWindow, ISlateViewportProvider& Viewport)
{
	if (&InWindow != Window) return;
	FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
	const double Now = FPlatformTime::Seconds();
	if (RTPid != BlockPid || (Block && Get32(Block + OffState) != StateOpen))
	{
		Close();
		for (FCopy& C : Ring) C.bBusy = false;   // copies for another game are of no use
		NextOpen = 0;
	}
	if (RTPid && !Block && Now >= NextOpen)
	{
		NextOpen = Now + 0.5;
		if (!Open(RTPid) && !bToldNoBlock)
		{
			bToldNoBlock = true;
			UE_LOG(LogTemp, Warning, TEXT("xcx viewer: game %u has no background block yet (XCX_BRIDGE_BACKGROUND=share)"), RTPid);
		}
	}
	if (Block)   // how late the game shows the pictures: an average over about a second of the ones it drew
	{
		const uint64 At = Counter(Block + OffShownAt).load(std::memory_order_acquire);
		uint64 Stamp;
		FMemory::Memcpy(&Stamp, Block + OffShownStamp, 8);
		if (At != LastShownAt && At >= Stamp && At - Stamp < 30)
		{
			Late = LastShownAt ? FMath::Lerp(Late, (float)(At - Stamp), 0.05f) : (float)(At - Stamp);
			LatenessNow.store(Late, std::memory_order_relaxed);
		}
		LastShownAt = At;
	}
	WriteNewest();
	if (!Block || !RTValid) return;
	FRHITexture* BackBuffer = Viewport.GetBackBufferResource();
	if (!BackBuffer) return;
	const EPixelFormat Format = BackBuffer->GetFormat();
	const FIntVector Size = BackBuffer->GetSizeXYZ();
	if ((Format != PF_B8G8R8A8 && Format != PF_R8G8B8A8 && Format != PF_A2B10G10R10) || Size.X > (int32)MaxW ||
		Size.Y > (int32)MaxH)
	{
		if (!bToldFormat)
			UE_LOG(LogTemp, Error, TEXT("xcx viewer: a back buffer of format %d, %dx%d, is not sent to the game"),
				(int32)Format, Size.X, Size.Y);
		bToldFormat = true;
		return;
	}
	FCopy* Free = nullptr;
	for (FCopy& C : Ring) if (!C.bBusy) { Free = &C; break; }
	if (!Free) { NoneFree++; return; }
	if (!Free->Readback.IsValid() || Free->W != Size.X || Free->H != Size.Y || Free->Format != Format)
		Free->Readback = MakeUnique<FRHIGPUTextureReadback>(TEXT("XcxBackgroundOut"));
	RHICmdList.Transition(FRHITransitionInfo(BackBuffer, ERHIAccess::Unknown, ERHIAccess::CopySrc));
	Free->Readback->EnqueueCopy(RHICmdList, BackBuffer, FIntVector(0, 0, 0), 0, FIntVector(Size.X, Size.Y, 1));
	RHICmdList.Transition(FRHITransitionInfo(BackBuffer, ERHIAccess::CopySrc, ERHIAccess::Present));
	Free->AtStamp = RTAtStamp, Free->AtCopy = Counter(Block + OffNow).load(std::memory_order_acquire);
	Free->Stamp = RTStamp, Free->Order = NextOrder++, Free->W = Size.X, Free->H = Size.Y, Free->Format = Format;
	Free->Ahead = RTAhead, Free->bBusy = true;
	if (bWait)   // the viewer waits for its own GPU, never the game: the copy goes out in this present
	{
		RHICmdList.BlockUntilGPUIdle();
		WriteNewest();
	}
}
