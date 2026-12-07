#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

// A studio model as a prop draws it: its first body part's first model at one level of detail, a triangle list per mesh,
// from its MDL, VVD and VTX (dx90). Materials are named as the MDL names them, with the folders to look for them in

namespace gmx::world
{
	struct StudioVertex
	{
		math::Vector3f position;
		math::Vector3f normal;
		float uv[2] = {};
		/// xyz along increasing u, w the side the other tangent is on
		float tangent[4] = {};
		/// Its number among the .vvd's vertices, where baked vertex light is looked up (gmxmap::InstanceLightEntry)
		float lightIndex = 0.0f;
	};

	struct StudioMesh
	{
		/// A skin reference: the material is MaterialOf's
		int material = 0;
		std::vector<StudioVertex> vertices;
		std::vector<std::uint16_t> indices;
	};

	struct StudioModel
	{
		/// Names without a folder, as "rockcliff02a"
		std::vector<std::string> materials;
		/// Folders under materials/ to look in, first first, as "models/props_wasteland/"
		std::vector<std::string> materialFolders;
		std::vector<StudioMesh> meshes;
		/// Skin families: each a material for every skin reference
		std::vector<std::vector<int>> skins;
		/// The MDL's view bounds, or its hull's
		partition::Bounds bounds;
		/// The VTX's switch point for each level of detail, as $lod gives it. A shadow LOD's is negative
		std::vector<float> switchPoints;
		/// The MDL's rootLOD: the most detailed one drawn
		int rootLod = 0;
	};

	/// The mesh's material in model.materials with the skin on, skin 0 for one the model doesn't have
	int MaterialOf(const StudioModel& model, const StudioMesh& mesh, int skin);

	/// studiohwdata_t::GetLODForMetric: the level of detail for a metric of 100 / the pixels a unit is wide, never the
	/// shadow LOD. lods is how many are loaded
	int LodForMetric(const StudioModel& model, int lods, float metric);

	/// The meshes at the VTX's lod. Vertices are read with every fixup as the engine reads them at root LOD 0, which all of
	/// the VTX's LODs index into
	std::expected<StudioModel, std::string> ParseStudioModel(std::span<const std::uint8_t> mdl, std::span<const std::uint8_t> vvd,
		std::span<const std::uint8_t> vtx, int lod = 0);
}
