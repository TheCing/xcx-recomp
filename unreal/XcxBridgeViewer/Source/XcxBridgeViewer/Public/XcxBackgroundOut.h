// The viewer's frame to the game (docs/xcx-unreal-bridge.md, "Unreal's frame under the game's interface"): with
// -XcxToGame each finished frame of the viewer's window is copied off the GPU and written into the game's background
// block (runtime/xcx_bridge_bg.h), stamped with the render frame of the bridge sample whose camera it was drawn with. A
// game started with XCX_BRIDGE_BACKGROUND=share draws it in place of its own 3D scene, under its interface, while it is
// recent enough (XCX_BRIDGE_BACKGROUND_LATE), and its own scene otherwise.
//
// The copy: at each present of the window (Slate's OnBackBufferReadyToPresent, on the render thread) the back buffer
// is copied into one of four readback buffers, without waiting. At each later present the newest copy the GPU has
// finished is written into the block (the older finished ones are dropped), so the viewer never waits for the GPU and
// a picture reaches the game one to three of the viewer's frames after it was drawn.
#pragma once

#include "CoreMinimal.h"

class FRHIGPUTextureReadback;
class ISlateViewportProvider;
class SWindow;

class FXcxBackgroundOut : public TSharedFromThis<FXcxBackgroundOut, ESPMode::ThreadSafe>
{
public:
	// runtime/xcx_bridge_bg.h; tests/xcx_viewer_test.py checks these against it
	static constexpr uint32 Magic = 0x47524258, Version = 1, HeaderBytes = 128, SlotHeader = 64, Slots = 2;
	static constexpr uint32 MaxW = 3840, MaxH = 2160;
	static constexpr uint64 SlotBytes = SlotHeader + 4ull * MaxW * MaxH;
	enum : uint32
	{
		OffVersion = 4, OffState = 20, OffMaxW = 24, OffMaxH = 28, OffNow = 32,
		SlotSeq = 0, SlotW = 8, SlotH = 12, SlotStamp = 16, SlotTime = 24, SlotProducer = 32, SlotFormat = 36, SlotPixels = 64,
		StateOpen = 1, FormatRGBA8 = 1,
	};

	~FXcxBackgroundOut();
	// Game thread, once a frame: the game process to write to (0: none), and the frame stamp of the camera drawn in
	// this frame (valid: a live sample with a camera, the field loaded). Watches the window on the first call.
	void SetFrame(uint32 Pid, uint64 Stamp, bool bValid);
	void Stop();   // game thread: no more copies; the block is let go

private:
	// game thread
	FDelegateHandle Handle;
	const SWindow* Window = nullptr;
	// render thread
	struct FCopy
	{
		TUniquePtr<FRHIGPUTextureReadback> Readback;
		uint64 Stamp = 0, Order = 0;
		int32 W = 0, H = 0;
		int32 Format = 0;
		bool bBusy = false;
	};
	FCopy Ring[4];
	uint64 NextOrder = 1;
	uint32 RTPid = 0;
	uint64 RTStamp = 0;
	bool RTValid = false;
	void* Mapping = nullptr;
	uint8* Block = nullptr;
	uint32 BlockPid = 0;
	double NextOpen = 0;
	bool bToldNoBlock = false, bToldFormat = false;
	// counts since the last report
	uint32 Written = 0, NoneFree = 0, Superseded = 0;
	uint64 AgeSum = 0, AgeMax = 0;

	void OnBackBuffer(SWindow& InWindow, ISlateViewportProvider& Viewport);
	bool Open(uint32 Pid);
	void Close();
	void Write(const uint8* Src, int32 PitchPixels, const FCopy& C);
};
