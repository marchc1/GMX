#pragma once

// What GMX's drawing takes of a frame, for finding slow ones. gmx_profile.request beside gmx.dll starts it for as many
// seconds as it holds (10 when it's empty) and is deleted. It starts with the memory tally, then once a second gmx.log gets
// each part's time and count a frame, and the slowest frame's. Words after the seconds leave parts undrawn meanwhile: nomeshes, noground, noprops

namespace gmx::client
{
	enum class ProfilePart
	{
		/// Main thread: making the ground meshes and world meshes asked for, and the passes drawing the world's meshes, ground and
		/// props
		GroundMeshes,
		DrawnMeshes,
		Meshes,
		Ground,
		Props,
		/// Render thread: the props' quadtree, choosing the models drawn, drawing them, drawing impostors and making them
		PropWalk,
		PropChoose,
		PropModels,
		PropImpostors,
		ImpostorsMade,
		/// Main thread: decals and shadows on the world, the lights' passes and the detail sprites
		Overlays,
		Lights,
		Details,
		/// Counts only: the triangles of the world's meshes drawn, LOD nodes' own and tiles'
		LodTriangles,
		TileTriangles,
		Count,
	};

	bool Profiling();

	/// Whether the request left out Meshes, Ground or Props
	bool ProfileSkips(ProfilePart part);

	/// Any thread
	void ProfileAdd(ProfilePart part, double milliseconds, long long count = 0);

	/// Main thread, once a frame
	void ProfileFrame();

	/// Adds its lifetime to a part while profiling
	class ProfileTimer
	{
	public:
		explicit ProfileTimer(ProfilePart part, long long count = 0);
		~ProfileTimer();
		ProfileTimer(const ProfileTimer&) = delete;
		ProfileTimer& operator=(const ProfileTimer&) = delete;

		long long count;

	private:
		ProfilePart part_;
		bool on_;
		long long started_;
	};
}
