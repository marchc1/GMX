#include "gmx/world/studio_model.h"
#include "gmx/world/vmt.h"
#include "gmx/world/vtf.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

using namespace gmx;
using namespace gmx::world;

namespace
{
	class Bytes
	{
	public:
		explicit Bytes(std::size_t size) : data(size, 0) {}

		template <class T>
		void Put(std::size_t at, T value)
		{
			if (at + sizeof(T) > data.size())
				data.resize(at + sizeof(T));
			std::memcpy(data.data() + at, &value, sizeof(T));
		}

		void Text(std::size_t at, const std::string& text)
		{
			if (at + text.size() + 1 > data.size())
				data.resize(at + text.size() + 1);
			std::memcpy(data.data() + at, text.c_str(), text.size() + 1);
		}

		std::vector<std::uint8_t> data;
	};

	/// One mesh of one triangle, its three vertices given in the VVD
	struct TinyModel
	{
		Bytes mdl{512};
		Bytes vvd{256};
		Bytes vtx{512};

		TinyModel()
		{
			mdl.Put<std::uint32_t>(0, 0x54534449);
			mdl.Put<std::int32_t>(4, 48);
			// view bounds
			for (int k = 0; k < 3; ++k)
			{
				mdl.Put<float>(128 + k * 4, -1.0f);
				mdl.Put<float>(140 + k * 4, 2.0f);
			}
			// a texture, its name 64 bytes past it, and a folder
			mdl.Put<std::int32_t>(204, 1);
			mdl.Put<std::int32_t>(208, 300);
			mdl.Put<std::int32_t>(300, 100);
			mdl.Text(400, "rock");
			mdl.Put<std::int32_t>(212, 1);
			mdl.Put<std::int32_t>(216, 420);
			mdl.Put<std::int32_t>(420, 430);
			mdl.Text(430, "models\\props");
			// skin family 0: material 0 is texture 0
			mdl.Put<std::int32_t>(220, 1);
			mdl.Put<std::int32_t>(224, 1);
			mdl.Put<std::int32_t>(228, 460);
			mdl.Put<std::int16_t>(460, 0);
			// body part at 240, its model at 240 + 16, the model's mesh at its + 148
			mdl.Put<std::int32_t>(236, 240);
			mdl.Put<std::int32_t>(240 + 12, 16);
			mdl.data.resize(1024);
			mdl.Put<std::int32_t>(256 + 72, 1);
			mdl.Put<std::int32_t>(256 + 76, 148);
			mdl.Put<std::int32_t>(256 + 84, 0);

			vvd.Put<std::uint32_t>(0, 0x56534449);
			vvd.Put<std::int32_t>(12, 1);
			vvd.Put<std::int32_t>(16, 3);
			vvd.Put<std::int32_t>(56, 64);
			const float positions[3][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
			for (int v = 0; v < 3; ++v)
			{
				for (int k = 0; k < 3; ++k)
				{
					vvd.Put<float>(64 + v * 48 + 16 + k * 4, positions[v][k]);
					vvd.Put<float>(64 + v * 48 + 28 + k * 4, k == 2 ? 1.0f : 0.0f);
				}
				vvd.Put<float>(64 + v * 48 + 40, positions[v][0]);
				vvd.Put<float>(64 + v * 48 + 44, positions[v][1]);
			}

			// VTX: body part at 40, model at 50, LOD at 60, mesh at 80, strip group at 100, strip at 140
			vtx.Put<std::int32_t>(32, 40);
			vtx.Put<std::int32_t>(40, 1);
			vtx.Put<std::int32_t>(44, 10);
			vtx.Put<std::int32_t>(50, 1);
			vtx.Put<std::int32_t>(54, 10);
			vtx.Put<std::int32_t>(60, 1);
			vtx.Put<std::int32_t>(64, 20);
			vtx.Put<std::int32_t>(80, 1);
			vtx.Put<std::int32_t>(84, 20);
			// strip group: 3 vertices at +100, 3 indices at +200, 1 strip at +40
			vtx.Put<std::int32_t>(100, 3);
			vtx.Put<std::int32_t>(104, 100);
			vtx.Put<std::int32_t>(108, 3);
			vtx.Put<std::int32_t>(112, 200);
			vtx.Put<std::int32_t>(116, 1);
			vtx.Put<std::int32_t>(120, 40);
			vtx.Put<std::int32_t>(140, 3);
			vtx.Put<std::int32_t>(144, 0);
			vtx.Put<std::uint8_t>(158, 1);
			for (int v = 0; v < 3; ++v)
			{
				// in reverse, to see the VTX's vertex order is used
				vtx.Put<std::uint16_t>(200 + v * 9 + 4, static_cast<std::uint16_t>(2 - v));
				vtx.Put<std::uint16_t>(300 + v * 2, static_cast<std::uint16_t>(v));
			}
		}
	};
}

TEST(StudioModel, OneTriangle)
{
	TinyModel tiny;
	auto model = ParseStudioModel(tiny.mdl.data, tiny.vvd.data, tiny.vtx.data);
	ASSERT_TRUE(model) << model.error();
	ASSERT_EQ(model->materials.size(), 1u);
	EXPECT_EQ(model->materials[0], "rock");
	ASSERT_EQ(model->materialFolders.size(), 1u);
	EXPECT_EQ(model->materialFolders[0], "models/props/");
	ASSERT_EQ(model->meshes.size(), 1u);
	const auto& mesh = model->meshes[0];
	ASSERT_EQ(mesh.vertices.size(), 3u);
	EXPECT_EQ(mesh.vertices[0].position.y, 1.0f);
	EXPECT_EQ(mesh.vertices[2].position.x, 0.0f);
	EXPECT_EQ(mesh.vertices[0].normal.z, 1.0f);
	EXPECT_EQ(mesh.indices, (std::vector<std::uint16_t>{0, 1, 2}));
	EXPECT_EQ(model->bounds.max.x, 2.0);
}

TEST(StudioModel, SkinsPickTheMaterial)
{
	TinyModel tiny;
	// a second texture, and skin family 1 drawing it
	tiny.mdl.Put<std::int32_t>(204, 2);
	tiny.mdl.Put<std::int32_t>(364, 46);
	tiny.mdl.Text(410, "moss");
	tiny.mdl.Put<std::int32_t>(224, 2);
	tiny.mdl.Put<std::int16_t>(462, 1);
	auto model = ParseStudioModel(tiny.mdl.data, tiny.vvd.data, tiny.vtx.data);
	ASSERT_TRUE(model) << model.error();
	ASSERT_EQ(model->materials.size(), 2u);
	EXPECT_EQ(model->materials[1], "moss");
	const auto& mesh = model->meshes[0];
	EXPECT_EQ(MaterialOf(*model, mesh, 0), 0);
	EXPECT_EQ(MaterialOf(*model, mesh, 1), 1);
	// one it hasn't is skin 0
	EXPECT_EQ(MaterialOf(*model, mesh, 7), 0);
}

TEST(StudioModel, LevelsOfDetail)
{
	TinyModel tiny;
	// fixups put vertex 2 first: one only LOD 0 has, then two LOD 1 has too
	tiny.vvd.Put<std::int32_t>(48, 2);
	tiny.vvd.Put<std::int32_t>(52, 220);
	tiny.vvd.Put<std::int32_t>(220, 0);
	tiny.vvd.Put<std::int32_t>(224, 2);
	tiny.vvd.Put<std::int32_t>(228, 1);
	tiny.vvd.Put<std::int32_t>(232, 1);
	tiny.vvd.Put<std::int32_t>(236, 0);
	tiny.vvd.Put<std::int32_t>(240, 2);
	// two LODs at 450: LOD 0 the mesh at 80, LOD 1 a mesh at 480 switching at 12
	tiny.vtx.Put<std::int32_t>(50, 2);
	tiny.vtx.Put<std::int32_t>(54, 400);
	tiny.vtx.Put<std::int32_t>(450, 1);
	tiny.vtx.Put<std::int32_t>(454, 80 - 450);
	tiny.vtx.Put<float>(458, 0.0f);
	tiny.vtx.Put<std::int32_t>(462, 1);
	tiny.vtx.Put<std::int32_t>(466, 480 - 462);
	tiny.vtx.Put<float>(470, 12.0f);
	// its strip group at 500: 3 vertices at 570, 3 indices at 620, 1 strip at 540
	tiny.vtx.Put<std::int32_t>(480, 1);
	tiny.vtx.Put<std::int32_t>(484, 20);
	tiny.vtx.Put<std::int32_t>(500, 3);
	tiny.vtx.Put<std::int32_t>(504, 70);
	tiny.vtx.Put<std::int32_t>(508, 3);
	tiny.vtx.Put<std::int32_t>(512, 120);
	tiny.vtx.Put<std::int32_t>(516, 1);
	tiny.vtx.Put<std::int32_t>(520, 40);
	tiny.vtx.Put<std::int32_t>(540, 3);
	tiny.vtx.Put<std::int32_t>(544, 0);
	tiny.vtx.Put<std::uint8_t>(558, 1);
	for (int v = 0; v < 3; ++v)
	{
		tiny.vtx.Put<std::uint16_t>(570 + v * 9 + 4, static_cast<std::uint16_t>(v));
		tiny.vtx.Put<std::uint16_t>(620 + v * 2, static_cast<std::uint16_t>(v));
	}

	auto first = ParseStudioModel(tiny.mdl.data, tiny.vvd.data, tiny.vtx.data, 0);
	auto second = ParseStudioModel(tiny.mdl.data, tiny.vvd.data, tiny.vtx.data, 1);
	ASSERT_TRUE(first) << first.error();
	ASSERT_TRUE(second) << second.error();
	EXPECT_EQ(first->switchPoints, (std::vector<float>{0.0f, 12.0f}));
	// both index the vertices with every fixup: 2, 0, 1
	ASSERT_EQ(first->meshes[0].vertices.size(), 3u);
	ASSERT_EQ(second->meshes[0].vertices.size(), 3u);
	EXPECT_EQ(first->meshes[0].vertices[0].position.x, 1.0f);
	EXPECT_EQ(second->meshes[0].vertices[0].position.y, 1.0f);
	EXPECT_EQ(second->meshes[0].vertices[2].position.x, 1.0f);

	EXPECT_EQ(LodForMetric(*first, 2, 5.0f), 0);
	EXPECT_EQ(LodForMetric(*first, 2, 20.0f), 1);
	EXPECT_EQ(LodForMetric(*first, 1, 20.0f), 0);
	// a shadow LOD is never drawn
	first->switchPoints[1] = -1.0f;
	EXPECT_EQ(LodForMetric(*first, 2, 20.0f), 0);
}

TEST(StudioModel, ShortFilesFail)
{
	TinyModel tiny;
	tiny.vtx.data.resize(150);
	EXPECT_FALSE(ParseStudioModel(tiny.mdl.data, tiny.vvd.data, tiny.vtx.data));
}

TEST(Vtf, Bgr888BecomesBgraWithEveryMip)
{
	Bytes vtf(80);
	std::memcpy(vtf.data.data(), "VTF", 4);
	vtf.Put<std::uint32_t>(4, 7);
	vtf.Put<std::uint32_t>(8, 2);
	vtf.Put<std::uint32_t>(12, 80);
	vtf.Put<std::uint16_t>(16, 2);
	vtf.Put<std::uint16_t>(18, 2);
	vtf.Put<std::uint16_t>(24, 1);
	vtf.Put<std::int32_t>(52, 3);
	vtf.Put<std::uint8_t>(56, 2);
	vtf.Put<std::int32_t>(57, -1);
	vtf.Put<std::uint16_t>(63, 1);
	// the 1x1 mip, then the 2x2
	std::size_t at = 80;
	for (std::uint8_t value : {std::uint8_t{9}, std::uint8_t{8}, std::uint8_t{7}})
		vtf.Put<std::uint8_t>(at++, value);
	for (int t = 0; t < 4; ++t)
		for (std::uint8_t value : {std::uint8_t{1}, std::uint8_t{2}, std::uint8_t{static_cast<std::uint8_t>(t)}})
			vtf.Put<std::uint8_t>(at++, value);
	auto texture = ParseVtf(vtf.data);
	ASSERT_TRUE(texture) << texture.error();
	EXPECT_EQ(texture->format, TexelFormat::Bgra8);
	ASSERT_EQ(texture->mips.size(), 2u);
	ASSERT_EQ(texture->mips[0].size(), 16u);
	// B, G, R from the file, alpha full
	EXPECT_EQ(texture->mips[0][12], 1);
	EXPECT_EQ(texture->mips[0][14], 3);
	EXPECT_EQ(texture->mips[0][15], 255);
	EXPECT_EQ(texture->mips[1][0], 9);
}

TEST(Vtf, AnOldVersionSkipsItsThumbnail)
{
	// 7.1: a 64-byte header, then a 4x4 DXT1 thumbnail, then a 4x4 DXT1 image with its 2x2 and 1x1 mips
	Bytes vtf(64);
	std::memcpy(vtf.data.data(), "VTF", 4);
	vtf.Put<std::uint32_t>(4, 7);
	vtf.Put<std::uint32_t>(8, 1);
	vtf.Put<std::uint32_t>(12, 64);
	vtf.Put<std::uint16_t>(16, 4);
	vtf.Put<std::uint16_t>(18, 4);
	vtf.Put<std::uint16_t>(24, 1);
	vtf.Put<std::int32_t>(52, 13);
	vtf.Put<std::uint8_t>(56, 3);
	vtf.Put<std::int32_t>(57, 13);
	vtf.Put<std::uint8_t>(61, 4);
	vtf.Put<std::uint8_t>(62, 4);
	// garbage where 7.2 keeps its depth
	vtf.Put<std::uint16_t>(63, 999);
	for (int i = 0; i < 8; ++i)
		vtf.Put<std::uint8_t>(64 + i, 0xEE);
	for (int mip = 0; mip < 3; ++mip)
		for (int i = 0; i < 8; ++i)
			vtf.Put<std::uint8_t>(72 + mip * 8 + i, static_cast<std::uint8_t>(mip));
	auto texture = ParseVtf(vtf.data);
	ASSERT_TRUE(texture) << texture.error();
	EXPECT_EQ(texture->format, TexelFormat::Dxt1);
	ASSERT_EQ(texture->mips.size(), 3u);
	// smallest first in the file: the 1x1 is mip 0's bytes there
	EXPECT_EQ(texture->mips[2][0], 0);
	EXPECT_EQ(texture->mips[0][0], 2);
}

TEST(Vmt, ParametersAndPatches)
{
	auto material = ParseVmt(R"("VertexLitGeneric"
{
	"$baseTexture" "Nature/rock"
	$detailscale 8.0
	// "$alphatest" 1
	"$color2" "[1.5 1.6 1.5]"
	"Proxies" { "Sine" { "resultVar" "$alpha" } }
})");
	ASSERT_TRUE(material) << material.error();
	EXPECT_EQ(material->shader, "vertexlitgeneric");
	EXPECT_EQ(material->Get("$basetexture"), "Nature/rock");
	EXPECT_EQ(material->Number("$detailscale"), 8.0);
	EXPECT_EQ(material->Number("$color2"), 1.5);
	EXPECT_FALSE(material->Get("$alphatest"));
	EXPECT_FALSE(material->Get("resultvar"));

	auto patch = ParseVmt(R"(patch { include "materials/a/b.vmt" insert { "$alphatest" 1 } })");
	ASSERT_TRUE(patch) << patch.error();
	EXPECT_EQ(patch->include, "materials/a/b.vmt");
	auto patched = Patched(*material, *patch);
	EXPECT_TRUE(patched.Flag("$alphatest"));
	EXPECT_EQ(patched.Get("$basetexture"), "Nature/rock");
}
