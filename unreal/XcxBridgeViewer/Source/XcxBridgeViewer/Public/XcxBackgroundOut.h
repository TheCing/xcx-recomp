// The viewer's frame to the game (docs/xcx-unreal-bridge.md, "Unreal's frame under the game's interface"): with
// -XcxToGame each finished frame of the viewer's window is copied off the GPU and written into the game's background
// block (runtime/xcx_bridge_bg.h), stamped with the render frame of the bridge sample whose camera it was drawn with. A
// game started with XCX_BRIDGE_BACKGROUND=share draws it in place of its own 3D scene, under its interface, while it is
// recent enough (XCX_BRIDGE_BACKGROUND_LATE), and its own scene otherwise.
//
// The copy: at each present of the window (Slate's OnBackBufferReadyToPresent, on the render thread) the back buffer
// is copied into a readback buffer, and the viewer waits for its own GPU to finish the copy and writes it into the
// block at once, a frame sooner than taking it at the next present. -XcxToGameNoWait does not wait: it keeps four
// readbacks and writes the newest finished one at each present (the older finished ones are dropped). Either way the
// game never waits for the viewer.
//
// The lag: the game writes back the stamp of each picture it draws and the frame it draws it in. Lateness() is how
// many game frames after its camera's frame a picture is shown, on average; the viewer moves its camera that far
// ahead (XcxViewerActor.cpp SetCamera) and says by how much in each picture (SetFrame's Ahead).
#pragma once

#include "CoreMinimal.h"
#include <atomic>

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
		OffVersion = 4, OffState = 20, OffMaxW = 24, OffMaxH = 28, OffNow = 32, OffShownStamp = 64, OffShownAt = 72,
		SlotSeq = 0, SlotW = 8, SlotH = 12, SlotStamp = 16, SlotTime = 24, SlotProducer = 32, SlotFormat = 36,
		SlotAhead = 40, SlotPixels = 64,
		StateOpen = 1, FormatRGBA8 = 1,
	};

	~FXcxBackgroundOut();
	// -XcxToGameLog=<file.csv>: a line per frame written, with the game's frame at each stage (the stamp; when the
	// render thread took the stamp; when the back buffer was copied; when the copy was written; the frames ahead)
	FString LogPath;
	bool bWait = true;   // wait for each copy in the present that made it (-XcxToGameNoWait: false)
	// Game thread, once a frame: the game process to write to (0: none), and the frame stamp of the camera drawn in
	// this frame (valid: a live sample with a camera, the field loaded), and the frames that camera was moved ahead by.
	// Watches the window on the first call.
	void SetFrame(uint32 Pid, uint64 Stamp, bool bValid, float Ahead);
	// Any thread: game frames from a picture's camera to the frame the game showed it in, averaged over the last
	// second or so; 0 until the game has shown one.
	float Lateness() const { return LatenessNow.load(std::memory_order_relaxed); }
	void Stop();   // game thread: no more copies; the block is let go

private:
	// game thread
	FDelegateHandle Handle;
	const SWindow* Window = nullptr;
	// render thread
	struct FCopy
	{
		TUniquePtr<FRHIGPUTextureReadback> Readback;
		uint64 Stamp = 0, Order = 0, AtStamp = 0, AtCopy = 0;
		float Ahead = 0;
		int32 W = 0, H = 0;
		int32 Format = 0;
		bool bBusy = false;
	};
	FCopy Ring[4];
	uint64 NextOrder = 1;
	uint32 RTPid = 0;
	uint64 RTStamp = 0, RTAtStamp = 0, LastShownAt = 0;
	float RTAhead = 0, Late = 0;
	std::atomic<float> LatenessNow{0};
	TArray<FString> LogLines;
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
	void WriteNewest();
};
