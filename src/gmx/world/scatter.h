#pragma once

#include "gmx/world/generator_registry.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gmx::world
{
	/// "scatter": models stood as props on the meshes of the layers it reads, upright, at random turns and sizes: a place
	/// somewhere in each square of a grid set by the density. Only on triangles no steeper than its slope and drawn with its
	/// materials, where a four-way blend's texture has at least its share when it asks for one, none under other layers'
	/// clear stamps and none within clearance of the meshes of the layers it avoids. The same props in a chunk on every
	/// machine. Up to its far detail, every other coarser detail keeps a quarter of the finer one's places (detail 1 a
	/// quarter of 0's, 2 the same as 1, 3 a quarter of 2's), on its own ground, never fading
	class ScatterGenerator final : public Generator
	{
	public:
		struct Model
		{
			std::string name;
			double weight = 1.0;
		};

		struct Settings
		{
			std::vector<Model> models;
			/// Props on a million square units
			double density = 4.0;
			/// Degrees from flat
			double maxSlope = 30.0;
			double minScale = 1.0;
			double maxScale = 1.0;
			/// How far each is pushed into the ground, times its size. Negative lifts it, for models whose origin isn't at
			/// their base
			double sink = 0.0;
			int skin = 0;
			/// As Prop's
			float fadeMin = -1.0f;
			float fadeMax = 0.0f;
			std::uint64_t seed = 0;
			/// Only on these. Any without
			std::vector<std::string> materials;
			/// Which of a four-way blend's textures, 1 to 4, and the share of it a place needs. Any place at 0
			int blendTexture = 0;
			double blendShare = 0.0;
			/// Of the layers it reads, those it keeps clearance from seen from above, rather than standing on
			std::vector<std::string> avoid;
			double clearance = 0.0;
			/// The coarsest detail it places at
			int farDetail = 0;
		};

		ScatterGenerator(Settings settings, std::vector<std::string> reads, std::vector<const Generator*> readGenerators);

		/// Where the ground it reads could be
		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

	private:
		Settings settings_;
		std::vector<std::string> reads_;
		std::vector<const Generator*> readGenerators_;
		double totalWeight_ = 0.0;
	};

	/// models ("model.mdl" or "model.mdl:weight", separated by ;) and reads, and optionally density, maxslope, scale ("min
	/// max"), sink, skin, fademindist, fademaxdist, seed, materials ("a;b"), onblend ("texture share", texture 1 to 4,
	/// share 0 to 1), avoid (layers it reads, separated by spaces), clearance and fardetail
	std::expected<std::unique_ptr<Generator>, std::string> MakeScatterGenerator(const KeyValues& settings, const GeneratorContext& context);
}
