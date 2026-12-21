// Where the viewer's samples come from: a running game's shared-memory block (runtime/xcx_bridge_share.h; the same
// reading rules as tools/xcx_bridge_live.py) or an .xbr recording (runtime/xcx_bridge_record.c) played back.
#pragma once

#include "CoreMinimal.h"
#include "XcxBridgeSample.h"

class XCXBRIDGEVIEWER_API FXcxBridgeSource
{
public:
	enum class EState : uint8
	{
		NoGame,       // live: no process with a valid block (yet)
		Waiting,      // live: attached, nothing published yet
		Live,         // live: samples arriving
		Stale,        // live: attached, but no new sample for StaleSeconds
		Replay,       // replaying a recording
		ReplayEnded,  // replay: past the last sample (the last one stays)
		Failed,       // replay: the file could not be read
	};

	double StaleSeconds = 0.5;

	~FXcxBridgeSource();

	// Live: follow process Pid's block, or with Pid 0 the first xcx.exe that has one (and the next after it exits).
	void OpenLive(uint32 Pid);
	// Replay: every whole sample of the file. Rate 1 plays at the recorded pace.
	bool OpenReplay(const FString& Path, double Rate = 1.0);
	// Replay only: stay on the sample with this sequence number (0: play on). False when the file has none.
	bool Hold(uint64 Seq);
	const TArray<FXcxSample>& ReplaySamples() const { return Samples; }

	// Once a frame. True with the newest sample in Out when there is one newer than the last returned.
	bool Tick(double NowSeconds, FXcxSample& Out);

	EState GetState() const { return State; }
	FString Describe() const;
	uint32 AttachedPid() const { return Pid; }
	// Live: the time the game published the newest sample (its monotonic clock, QueryPerformanceCounter in ns), and
	// copies turned down because the game was writing.
	uint64 PublishNs() const { return LastPublishNs; }
	uint64 TurnedDown() const { return TurnedDownCount; }
	uint64 Missed() const { return MissedCount; }
	FString LastError() const { return Error; }

private:
	bool bLive = false;
	EState State = EState::NoGame;
	FString Error;
	// live
	uint32 WantPid = 0, Pid = 0;
	void* Mapping = nullptr;
	void* ProcessHandle = nullptr;
	const uint8* Block = nullptr;
	uint64 LastCounter = 0, LastPublishNs = 0, TurnedDownCount = 0, MissedCount = 0;
	double LastChange = 0, NextAttach = 0;
	TSet<uint32> Refused;
	bool TryAttach(uint32 CandidatePid);
	void Detach();
	bool Alive() const;
	// replay
	TArray<FXcxSample> Samples;
	double Rate = 1.0, Start = -1;
	int32 Index = -1, HoldIndex = -1, LastReturned = -1;
};
