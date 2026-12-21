// One bridge sample (runtime/xcx_bridge_format.h) and the shared block around it (runtime/xcx_bridge_share.h), read
// in C++ for Unreal. The offsets are copies of those headers' (the C headers use GNU builtins MSVC lacks);
// tests/xcx_viewer_test.py checks that the two agree.
#pragma once

#include "CoreMinimal.h"

namespace XcxBridge
{
	// runtime/xcx_bridge_format.h
	constexpr uint32 XBR_MAGIC = 0x53524258u;   // "XBRS"
	constexpr uint32 XBR_VERSION = 2u;
	constexpr uint32 XBR_SAMPLE_BYTES = 288u;
	constexpr uint32 XBR_LEADER_ONLY_BYTES = 232u;   // version 1, before the enemy: still read
	constexpr int32 XBR_OFF_MAGIC = 0;
	constexpr int32 XBR_OFF_VERSION = 4;
	constexpr int32 XBR_OFF_BYTES = 6;
	constexpr int32 XBR_OFF_BUILD = 8;
	constexpr int32 XBR_OFF_SESSION = 16;
	constexpr int32 XBR_OFF_SCENE = 24;
	constexpr int32 XBR_OFF_ZONE = 28;
	constexpr int32 XBR_OFF_FLAGS = 32;
	constexpr int32 XBR_OFF_SEQ = 40;
	constexpr int32 XBR_OFF_UPDATE = 48;
	constexpr int32 XBR_OFF_FRAME = 64;
	constexpr int32 XBR_OFF_TIME = 72;
	constexpr int32 XBR_OFF_VIEW = 88;
	constexpr int32 XBR_OFF_PROJ = 136;
	constexpr int32 XBR_OFF_VIEWPORT = 184;
	constexpr int32 XBR_OFF_TARGET = 200;
	constexpr int32 XBR_OFF_POS = 208;
	constexpr int32 XBR_OFF_FACING = 220;
	constexpr int32 XBR_OFF_ENEMY_TRACK = 232;
	constexpr int32 XBR_OFF_ENEMY_FLAGS = 236;
	constexpr int32 XBR_OFF_ENEMY_HANDLE = 240;
	constexpr int32 XBR_OFF_ENEMY_POS = 256;
	constexpr uint32 XBR_LOADED = 1u << 0;
	constexpr uint32 XBR_LEADER = 1u << 1;
	constexpr uint32 XBR_FACING = 1u << 2;
	constexpr uint32 XBR_CAMERA = 1u << 4;
	constexpr uint32 XBR_VIEWPORT = 1u << 5;
	constexpr uint32 XBR_CAM_REPEAT = 1u << 9;
	constexpr uint32 XBE_SEEN = 1u << 0;       // the enemy's flags (XBR_OFF_ENEMY_FLAGS)
	constexpr uint32 XBE_START = 1u << 1;
	constexpr uint32 XBE_GONE = 1u << 2;
	constexpr uint32 XBE_DEPLETED = 1u << 3;
	constexpr uint32 XBE_KEY = 1u << 4;
	constexpr uint32 XBE_TARGETED = 1u << 5;

	// runtime/xcx_bridge_share.h
	constexpr uint32 XBM_MAGIC = 0x4D524258u;   // "XBRM"
	constexpr uint32 XBM_VERSION = 1u;
	constexpr uint32 XBM_HEADER_BYTES = 64u;
	constexpr uint32 XBM_BYTES = XBM_HEADER_BYTES + XBR_SAMPLE_BYTES;
	constexpr int32 XBM_OFF_MAGIC = 0;
	constexpr int32 XBM_OFF_VERSION = 4;
	constexpr int32 XBM_OFF_HEADER = 6;
	constexpr int32 XBM_OFF_BYTES = 8;
	constexpr int32 XBM_OFF_PID = 12;
	constexpr int32 XBM_OFF_SAMPLE_BYTES = 16;
	constexpr int32 XBM_OFF_STATE = 20;
	constexpr int32 XBM_OFF_SEQ = 32;
	constexpr int32 XBM_OFF_TIME = 40;
	constexpr int32 XBM_OFF_SAMPLE = 64;
	constexpr uint32 XBM_CLOSED = 2u;
}

// A decoded sample: the fields the viewer uses, plus the raw bytes (written next to each screenshot).
struct XCXBRIDGEVIEWER_API FXcxSample
{
	uint8 Raw[XcxBridge::XBR_SAMPLE_BYTES] = {};
	uint32 Bytes = 0;                        // the sample's size: XBR_SAMPLE_BYTES, or XBR_LEADER_ONLY_BYTES (version 1)
	FString Build;
	uint64 Session = 0, Seq = 0, Update = 0, Frame = 0, TimeNs = 0;
	uint32 Scene = 0, Zone = 0, Flags = 0;
	float View[12] = {}, Proj[12] = {}, Viewport[4] = {};
	uint32 Target[2] = {};
	FVector3f Pos = FVector3f::ZeroVector;   // XCX world units and axes
	float Facing = 0;                        // degrees, 0 toward XCX +z, 90 toward +x
	// The followed enemy (runtime/xcx_bridge_enemy.h); all zero in a version 1 sample.
	uint32 EnemyTrack = 0, EnemyFlags = 0, EnemyHandle = 0;
	FVector3f EnemyPos = FVector3f::ZeroVector;

	bool Has(uint32 Flag) const { return (Flags & Flag) == Flag; }
	bool EnemyHas(uint32 Flag) const { return (EnemyFlags & Flag) == Flag; }

	// Decodes one sample of version 2 (XBR_SAMPLE_BYTES) or 1 (XBR_LEADER_ONLY_BYTES; the size is in its header, and
	// B must hold that many bytes); false (and Error says why) on a wrong magic, version or size.
	bool Parse(const uint8* Bytes, FString& Error);
};

// XCX world (right-handed, +y up, metres) to Unreal (left-handed, +z up, centimetres): UE = 100 * (z, -x, y).
// Directions use the same basis without the scale. Leader facing f (degrees, 0 = +z, 90 = +x) is Unreal yaw -f.
namespace XcxBridge
{
	inline FVector ToUnrealDir(const FVector3f& V) { return FVector(V.Z, -V.X, V.Y); }
	inline FVector ToUnreal(const FVector3f& P) { return 100.0 * ToUnrealDir(P); }
	inline double FacingToYaw(float Facing) { return -Facing; }
}
