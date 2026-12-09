#pragma once

// gmx_layer entities, run by gmxc: GMX's generators (src/gmx/world) over the map's tiles, with gmx_map's ground as the
// layer called "ground". What they make is stored in the map, as tiles' meshes and instances.
// This header is C++17, as gmxc is built. The generators are C++23, built on their own (gmxc_layers.cpp)

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace gmxc
{
	/// A gmx_layer's keys: generator, name, reads and the generator's own settings
	struct LayerSettings
	{
		std::vector<std::pair<std::string, std::string>> keys;
	};

	/// gmx_map's ground as the heightfield stores it
	struct GroundSource
	{
		bool on = false;
		std::string material;
		/// Between samples
		double spacing = 1024.0;
		/// Where it has samples
		double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
		double low = 0.0, high = 0.0;
		/// A sample's height, at multiples of spacing
		std::function<double( double x, double y )> heightAt;
		/// The shares of its four-way blend there, 0 to 255. Unset without a blend map
		std::function<void( double x, double y, std::uint8_t shares[4] )> blendAt;
	};

	struct LayerVertex
	{
		double position[3];
		/// In texels
		double texel[2];
	};

	/// Clockwise seen from its front, as Source's faces
	struct LayerTriangle
	{
		std::uint32_t vertices[3];
		/// In the output's materials
		std::uint32_t material;
	};

	struct LayerProp
	{
		std::string model;
		double origin[3];
		/// Pitch, yaw and roll, degrees
		float angles[3];
		float scale;
		int skin;
		/// A negative fadeMin is fadeMax, a fadeMax of 0 never fades
		float fadeMin;
		float fadeMax;
	};

	/// What one layer made in one tile
	struct LayerOutput
	{
		/// Of the layers given
		std::size_t layer = 0;
		std::vector<LayerVertex> vertices;
		std::vector<LayerTriangle> triangles;
		std::vector<std::string> materials;
		std::vector<LayerProp> props;
	};

	/// Runs the layers over every tile the ground or a layer may fill, on every core. made gets each layer's content in
	/// each tile, one call at a time. readFile finds a file a layer names. Returns an error, empty when there's none
	std::string RunLayers( const std::vector<LayerSettings> &layers, const GroundSource &ground, double tileSize, std::uint64_t seed,
		const std::function<bool( const std::string &name, std::vector<std::uint8_t> &out )> &readFile,
		const std::function<void( const LayerOutput & )> &made );

	/// The triangles left of a mesh simplified to within error of its surface, in world units, on its own vertices (they keep
	/// their material), and the error reached. Vertices on a line x or y = a multiple of grid stay, so meshes cut on that grid
	/// still meet (gmx/world/mesh_simplify.h)
	double SimplifyMesh( const std::vector<LayerVertex> &vertices, const std::vector<LayerTriangle> &triangles, double error, double grid,
		std::vector<LayerTriangle> &kept );
}
