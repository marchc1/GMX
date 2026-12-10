#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// engine.dll's sites for the relative traces (trace_patch.h)

namespace gmx::engine::sites
{
	// IEngineTrace: GetPointContents, GetPointContents_Collideable, ClipRayToEntity, ClipRayToCollideable, TraceRay

	/// ClipRayToCollideable, up to the trace's start and end: CM_ClearTrace, startpos = m_Start + m_StartOffset,
	/// endpos = startpos + m_Delta
	inline constexpr Site ClipRayToCollideable = Site("CEngineTraceServer::ClipRayToCollideable")
		.InVTable("CEngineTraceServer")
		.WithSlot(Windows64, 3)
		.WithSlot(LinuxDev64, 3)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 45 31 FF 41 56 49 89 FE 4C 89 C7 41 55 49 89 CD 41 54 49 89 F4 53 4C 89 C3 48 83 EC ?? 89 55 ?? "
			"E8 {clearTrace:rel32} F3 41 0F 10 14 24 4C 89 EF F3 41 0F 58 54 24 20 F3 0F 11 13")
		.WithSignature(Windows64,
			"40 53 55 57 41 54 41 55 41 56 41 57 48 83 EC 50 48 8B AC 24 B0 00 00 00 4C 8B E1 48 8B CD 4D 8B F1 45 8B E8 "
			"4C 8B FA E8 {clearTrace:rel32} F3 41 0F 10 57 20 49 8B CE F3 41 0F 58 17 F3 0F 11 55 00 F3 41 0F 10 4F 24 "
			"F3 41 0F 58 4F 04 F3 0F 11 4D 04 F3 41 0F 10 47 28 F3 41 0F 58 47 08 F3 0F 11 45 08 F3 41 0F 58 57 10");

	/// TraceRay, and in it the world trace: CM_BoxTrace(ray, 0, mask, true, trace)
	inline constexpr Site TraceRay = Site("CEngineTraceServer::TraceRay")
		.InVTable("CEngineTraceServer")
		.WithSlot(Windows64, 4)
		.WithSlot(LinuxDev64, 4);
	inline constexpr Site TraceRayWorldCall = Site("TraceRay's world trace")
		.WithSignature(LinuxDev64, "8B 95 ?? ?? ?? ?? 31 F6 4C 89 CF 4D 89 E0 B9 01 00 00 00 4C 89 8D ?? ?? ?? ?? E8 {boxTrace:rel32}")
		.WithSignature(Windows64, "41 B1 01 48 89 7C 24 20 45 8B C5 33 D2 48 8B CE 48 8B D8 E8 {boxTrace:rel32}");
	inline constexpr Site BoxTrace = Site("CM_BoxTrace")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 4D 89 C6 41 55 41 54 49 89 FC 53 89 CB")
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 45 0F B6 F1 41 8B E8 8B F2 48 8B F9 E8");

	/// GetPointContents, and in it the world's: CM_PointContents(point, 0)
	inline constexpr Site GetPointContents = Site("CEngineTraceServer::GetPointContents")
		.InVTable("CEngineTraceServer")
		.WithSlot(Windows64, 0)
		.WithSlot(LinuxDev64, 0);
	inline constexpr Site GetPointContentsWorldCall = Site("GetPointContents' world contents")
		.WithSignature(LinuxDev64, "83 43 0C 01 31 F6 4C 89 E7 E8 {pointContents:rel32}")
		.WithSignature(Windows64, "33 D2 48 8B CD 4D 8B F0 E8 {pointContents:rel32}");
	inline constexpr Site PointContents = Site("CM_PointContents")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 41 55 41 54 53 48 83 EC 08 44 8B 3D ?? ?? ?? ?? 45 85 FF 0F 84")
		.WithSignature(Windows64, "40 55 48 83 EC 40 83 3D ?? ?? ?? ?? 00 48 8B E9 75 08 33 C0");

	// Ray_t (its size is trace_patch.cpp's RaySize: a buffer's). engine_srv.so's are the same: ClipRayToCollideable and
	// CVoxelTree::EnumerateElementsAlongRay read them there, and CM_ClearTrace clears 0x68 bytes of trace_t with the
	// fraction at 0x2C and the surface at 0x40
	inline constexpr Value<std::ptrdiff_t> RayStart = Value<std::ptrdiff_t>("Ray_t: m_Start").With(Windows64, 0x0).With(LinuxDev64, 0x0);
	inline constexpr Value<std::ptrdiff_t> RayDelta = Value<std::ptrdiff_t>("Ray_t: m_Delta").With(Windows64, 0x10).With(LinuxDev64, 0x10);
	inline constexpr Value<std::ptrdiff_t> RayStartOffset = Value<std::ptrdiff_t>("Ray_t: m_StartOffset").With(Windows64, 0x20).With(LinuxDev64, 0x20);
	inline constexpr Value<std::ptrdiff_t> RayExtents = Value<std::ptrdiff_t>("Ray_t: m_Extents").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> RayIsSwept = Value<std::ptrdiff_t>("Ray_t: m_IsSwept").With(Windows64, 0x41).With(LinuxDev64, 0x41);

	// trace_t (what CM_BoxTrace fills is trace_patch.cpp's TraceSize: a buffer's)
	inline constexpr Value<std::ptrdiff_t> TraceStart = Value<std::ptrdiff_t>("trace_t: startpos").With(Windows64, 0x0).With(LinuxDev64, 0x0);
	inline constexpr Value<std::ptrdiff_t> TraceEnd = Value<std::ptrdiff_t>("trace_t: endpos").With(Windows64, 0xC).With(LinuxDev64, 0xC);
	inline constexpr Value<std::ptrdiff_t> TraceNormal = Value<std::ptrdiff_t>("trace_t: plane.normal").With(Windows64, 0x18).With(LinuxDev64, 0x18);
	inline constexpr Value<std::ptrdiff_t> TraceDistance = Value<std::ptrdiff_t>("trace_t: plane.dist").With(Windows64, 0x24).With(LinuxDev64, 0x24);
	inline constexpr Value<std::ptrdiff_t> TracePlaneType = Value<std::ptrdiff_t>("trace_t: plane.type").With(Windows64, 0x28).With(LinuxDev64, 0x28);
	inline constexpr Value<std::ptrdiff_t> TracePlaneSigns = Value<std::ptrdiff_t>("trace_t: plane.signbits").With(Windows64, 0x29).With(LinuxDev64, 0x29);
	inline constexpr Value<std::ptrdiff_t> TraceFraction = Value<std::ptrdiff_t>("trace_t: fraction").With(Windows64, 0x2C).With(LinuxDev64, 0x2C);
	inline constexpr Value<std::ptrdiff_t> TraceContents = Value<std::ptrdiff_t>("trace_t: contents").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> TraceAllSolid = Value<std::ptrdiff_t>("trace_t: allsolid").With(Windows64, 0x36).With(LinuxDev64, 0x36);
	inline constexpr Value<std::ptrdiff_t> TraceStartSolid = Value<std::ptrdiff_t>("trace_t: startsolid").With(Windows64, 0x37).With(LinuxDev64, 0x37);
	inline constexpr Value<std::ptrdiff_t> TraceFractionLeftSolid = Value<std::ptrdiff_t>("trace_t: fractionleftsolid")
		.With(Windows64, 0x38).With(LinuxDev64, 0x38);
	/// csurface_t at 0x40: name, surfaceProps and flags
	inline constexpr Value<std::ptrdiff_t> TraceSurfaceName = Value<std::ptrdiff_t>("trace_t: surface.name").With(Windows64, 0x40).With(LinuxDev64, 0x40);
	inline constexpr Value<std::ptrdiff_t> TraceSurfaceProps = Value<std::ptrdiff_t>("trace_t: surface.surfaceProps")
		.With(Windows64, 0x48).With(LinuxDev64, 0x48);
	inline constexpr Value<std::ptrdiff_t> TraceSurfaceFlags = Value<std::ptrdiff_t>("trace_t: surface.flags").With(Windows64, 0x4A).With(LinuxDev64, 0x4A);
}
