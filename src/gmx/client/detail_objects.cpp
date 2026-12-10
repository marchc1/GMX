#include "gmx/client/detail_objects.h"

#include "gmx/client/game_files.h"
#include "gmx/client/render_thread.h"
#include "gmx/client/render_space.h"
#include "gmx/client/static_props.h"
#include "gmx/level/level.h"
#include "gmx/level/level_trace.h"
#include "gmx/log.h"
#include "gmx/platform/d3d9_device_patch.h"
#include "gmx/world/keyvalue_text.h"
#include "gmx/world/vtf.h"

#include <windows.h>
#include <d3d9.h>
#include <d3dcommon.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace gmx::client
{
	namespace
	{
		constexpr double CellSize = 1024.0;
		/// How much bigger a far sprite gets at most, standing in for the ones left out around it
		constexpr float MostGrowth = 2.0f;
		/// Cells being made at once
		constexpr int CellsInFlight = 4;
		/// Spots tried in a cell at most
		constexpr int MostSpots = 65536;
		/// How far over a spot the map's meshes are looked for
		constexpr double CoverHeight = 96.0;
		constexpr std::uint32_t SolidMask = 0x1;

		/// A "sprite" of a detail.vbsp group, as vbsp reads it
		struct Sprite
		{
			/// Its corner and far corner on the sheet, 0 to 1
			float uv[4] = {};
			/// From the spot: left, right, bottom and top, in world units
			float extent[4] = {};
			float scaleDeviation = 0.0f;
			/// Up to and with this one, of the group
			float amount = 0.0f;
			/// detailOrientation: 0 a card at a random yaw, 1 and 2 turned to the eye about the up axis
			int orientation = 0;
			float minCos = -1.0f;
			float maxCos = -1.0f;
		};

		struct Group
		{
			float alpha = 1.0f;
			std::vector<Sprite> sprites;
		};

		struct DetailType
		{
			double density = 0.0;
			std::vector<Group> groups;
		};

		/// A sprite as the vertex shader takes it
		struct Instance
		{
			/// From the cell's corner, and its rank
			float place[4];
			float extent[4];
			float uv[4];
			float colour[4];
			/// The card's yaw as cos and sin, and its orientation
			float turn[4];
		};
		static_assert(sizeof(Instance) == 80);

		struct Cell
		{
			~Cell();

			std::int64_t x = 0;
			std::int64_t y = 0;
			partition::Bounds bounds{};
			std::vector<Instance> instances;
			/// Render thread
			IDirect3DVertexBuffer9* gpu = nullptr;
			bool gpuTried = false;
		};

		/// A ground material's types by its textures, -1 for none, and its blend ramps
		struct GroundDetails
		{
			std::array<int, 4> types{-1, -1, -1, -1};
			std::array<float, 3> blendStart{0.0f, 0.0f, 0.0f};
			std::array<float, 3> blendEnd{1.0f, 1.0f, 1.0f};
		};

		struct Gpu
		{
			bool tried = false;
			bool failed = false;
			IDirect3DVertexShader9* vs = nullptr;
			IDirect3DPixelShader9* ps = nullptr;
			IDirect3DVertexDeclaration9* declaration = nullptr;
			IDirect3DVertexBuffer9* quad = nullptr;
			IDirect3DIndexBuffer9* indices = nullptr;
			IDirect3DTexture9* sheet = nullptr;
		};

		struct State
		{
			const level::Level* level = nullptr;
			std::shared_ptr<const level::Level> held;
			std::vector<DetailType> types;
			std::unordered_map<std::uint32_t, GroundDetails> grounds;
			double mostDensity = 0.0;
			std::shared_ptr<world::Texture> sheet;
			std::map<std::pair<std::int64_t, std::int64_t>, std::shared_ptr<Cell>> cells;
			std::map<std::pair<std::int64_t, std::int64_t>, std::future<std::shared_ptr<Cell>>> making;
			int resets = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// Render thread: the device's objects of cells let go
		std::mutex retiredMutex;
		std::vector<IUnknown*> retired;

		Gpu& GpuNow()
		{
			static Gpu gpu;
			return gpu;
		}

		void Retire(IUnknown* object)
		{
			if (!object)
				return;
			std::scoped_lock lock(retiredMutex);
			retired.push_back(object);
		}

		/// Its buffer goes back on the render thread, whichever thread lets the cell go last
		Cell::~Cell()
		{
			Retire(gpu);
		}

		void RetireCells(State& state)
		{
			state.cells.clear();
			for (auto& [key, future] : state.making)
				future.wait();
			state.making.clear();
		}

		std::string Lower(std::string_view text)
		{
			std::string out(text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		/// detail.vbsp's nested blocks
		struct Node
		{
			std::string key;
			std::string value;
			std::vector<Node> children;
			bool block = false;

			const Node* Child(std::string_view name) const
			{
				for (const auto& child : children)
				{
					if (Lower(child.key) == Lower(name))
						return &child;
				}
				return nullptr;
			}
			std::optional<double> Number(std::string_view name) const
			{
				const auto* child = Child(name);
				if (!child || child->block)
					return std::nullopt;
				auto numbers = world::NumbersIn(child->value);
				return numbers.empty() ? std::nullopt : std::optional<double>(numbers[0]);
			}
		};

		std::vector<std::string> Tokens(std::string_view text)
		{
			std::vector<std::string> tokens;
			std::size_t i = 0;
			while (i < text.size())
			{
				char c = text[i];
				if (std::isspace(static_cast<unsigned char>(c)))
					++i;
				else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/')
				{
					while (i < text.size() && text[i] != '\n')
						++i;
				}
				else if (c == '{' || c == '}')
				{
					tokens.emplace_back(1, c);
					++i;
				}
				else if (c == '"')
				{
					auto end = text.find('"', i + 1);
					if (end == std::string_view::npos)
						end = text.size();
					tokens.emplace_back(text.substr(i + 1, end - i - 1));
					i = end + 1;
				}
				else
				{
					auto start = i;
					while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '{' && text[i] != '}' && text[i] != '"')
						++i;
					tokens.emplace_back(text.substr(start, i - start));
				}
			}
			return tokens;
		}

		void ParseChildren(const std::vector<std::string>& tokens, std::size_t& at, Node& parent)
		{
			while (at < tokens.size() && tokens[at] != "}")
			{
				Node node;
				node.key = tokens[at++];
				if (at < tokens.size() && tokens[at] == "{")
				{
					++at;
					node.block = true;
					ParseChildren(tokens, at, node);
					if (at < tokens.size())
						++at;
				}
				else if (at < tokens.size())
					node.value = tokens[at++];
				parent.children.push_back(std::move(node));
			}
		}

		/// vbsp's ParseDetailGroup for sprites
		Group ReadGroup(const Node& node)
		{
			Group group;
			group.alpha = static_cast<float>(node.Number("alpha").value_or(1.0));
			float total = 0.0f;
			for (const auto& model : node.children)
			{
				if (!model.block)
					continue;
				const auto* sprite = model.Child("sprite");
				if (!sprite)
				{
					// a model detail takes its share and isn't drawn
					total += static_cast<float>(model.Number("amount").value_or(1.0));
					continue;
				}
				auto numbers = world::NumbersIn(sprite->value);
				if (numbers.size() < 5 || numbers[4] == 0.0)
					continue;
				Sprite out;
				double size = numbers[4];
				out.uv[0] = static_cast<float>((numbers[0] + 0.5) / size);
				out.uv[1] = static_cast<float>((numbers[1] + 0.5) / size);
				out.uv[2] = static_cast<float>((numbers[0] + numbers[2] - 0.5) / size);
				out.uv[3] = static_cast<float>((numbers[1] + numbers[3] - 0.5) / size);
				out.extent[0] = -10.0f;
				out.extent[1] = 10.0f;
				out.extent[2] = 0.0f;
				out.extent[3] = 20.0f;
				if (const auto* spriteSize = model.Child("spritesize"))
				{
					auto s = world::NumbersIn(spriteSize->value);
					if (s.size() >= 4)
					{
						float ox = static_cast<float>(s[2] * s[0]), oy = static_cast<float>(s[3] * s[1]);
						out.extent[0] = -ox;
						out.extent[1] = static_cast<float>(s[2]) - ox;
						out.extent[2] = -oy;
						out.extent[3] = static_cast<float>(s[3]) - oy;
					}
				}
				out.scaleDeviation = static_cast<float>(model.Number("spriterandomscale").value_or(0.0));
				out.orientation = static_cast<int>(model.Number("detailorientation").value_or(0.0));
				double minAngle = model.Number("minangle").value_or(180.0), maxAngle = model.Number("maxangle").value_or(180.0);
				out.minCos = static_cast<float>(std::cos(minAngle * std::numbers::pi / 180.0));
				out.maxCos = static_cast<float>(std::cos(maxAngle * std::numbers::pi / 180.0));
				out.minCos = std::max(out.minCos, out.maxCos);
				total += static_cast<float>(model.Number("amount").value_or(1.0));
				out.amount = total;
				group.sprites.push_back(out);
			}
			// renormalized past a total of 1, as vbsp does
			if (total > 1.0f)
			{
				for (auto& sprite : group.sprites)
					sprite.amount /= total;
			}
			return group;
		}

		/// Splitmix64
		struct Random
		{
			std::uint64_t state;

			std::uint64_t Next()
			{
				std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
				z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
				z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
				return z ^ (z >> 31);
			}
			double Unit() { return static_cast<double>(Next() >> 11) * (1.0 / 9007199254740992.0); }
			double Gaussian(double mean, double deviation)
			{
				double u = std::max(Unit(), 1e-12), v = Unit();
				return mean + deviation * std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * std::numbers::pi * v);
			}
		};

		/// vbsp's SelectGroup
		const Group* SelectGroup(const DetailType& type, float alpha, Random& random)
		{
			if (type.groups.empty())
				return nullptr;
			std::size_t start = 0;
			for (; start + 1 < type.groups.size(); ++start)
			{
				if (alpha < type.groups[start + 1].alpha)
					break;
			}
			auto end = std::min(start + 1, type.groups.size() - 1);
			if (start == end)
				return &type.groups[start];
			float span = type.groups[end].alpha - type.groups[start].alpha;
			float along = span != 0.0f ? (alpha - type.groups[start].alpha) / span : 0.0f;
			return random.Unit() > along ? &type.groups[start] : &type.groups[end];
		}

		float Smoothstep(float start, float end, float x)
		{
			if (end <= start)
				return x >= end ? 1.0f : 0.0f;
			float t = std::clamp((x - start) / (end - start), 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}

		/// The ground's light at a point, the column's lightmap read between its luxels, its styles added up
		std::array<float, 3> GroundLight(const level::Level& level, const level::Column& column, double x, double y)
		{
			std::array<float, 3> white{1.0f, 1.0f, 1.0f};
			auto index = static_cast<std::size_t>(&column - level.columns.data());
			if (!level.light.Baked() || index >= level.light.lightmaps.columns.size())
				return white;
			const auto& lightmap = level.light.lightmaps.columns[index];
			if (lightmap.luxels.empty() || !lightmap.width || !lightmap.height)
				return white;
			double spacing = level.world.groundLuxelSize > 0.0f ? level.world.groundLuxelSize : gmxmap::DefaultGroundLuxelSize;
			double u = std::clamp((x - column.record.index[0] * level.TileSize()) / spacing, 0.0, lightmap.width - 1.0);
			double v = std::clamp((y - column.record.index[1] * level.TileSize()) / spacing, 0.0, lightmap.height - 1.0);
			int i = std::min(static_cast<int>(u), std::max(lightmap.width - 2, 0));
			int j = std::min(static_cast<int>(v), std::max(lightmap.height - 2, 0));
			double fu = std::clamp(u - i, 0.0, 1.0), fv = std::clamp(v - j, 0.0, 1.0);
			std::size_t luxels = static_cast<std::size_t>(lightmap.width) * lightmap.height;
			std::array<float, 3> out{};
			for (int style = 0; style < lightmap.StyleCount(); ++style)
			{
				// the first map, a bumped lightmap's flat one
				const auto* map = lightmap.luxels.data() + static_cast<std::size_t>(style) * lightmap.MapCount() * luxels;
				auto at = [&](int a, int b, int channel) {
					const auto& c = map[static_cast<std::size_t>(std::min(b, lightmap.height - 1)) * lightmap.width +
						static_cast<std::size_t>(std::min(a, lightmap.width - 1))];
					std::uint8_t value = channel == 0 ? c.r : channel == 1 ? c.g : c.b;
					return value * std::ldexp(1.0 / 255.0, c.exponent);
				};
				for (int channel = 0; channel < 3; ++channel)
				{
					double bottom = at(i, j, channel) * (1.0 - fu) + at(i + 1, j, channel) * fu;
					double top = at(i, j + 1, channel) * (1.0 - fu) + at(i + 1, j + 1, channel) * fu;
					out[static_cast<std::size_t>(channel)] += static_cast<float>(bottom * (1.0 - fv) + top * fv);
				}
			}
			return out;
		}

		/// How much each of a four-way blend's textures shows at a point, as Lightmapped_4WayBlend lays them over each other
		std::array<float, 4> Coverage(const level::Level& level, const level::Column& column, double x, double y, const GroundDetails& ground)
		{
			if (column.blend.empty())
				return {1.0f, 0.0f, 0.0f, 0.0f};
			const auto& world = level.world;
			double u = (x - column.record.index[0] * world.tileSize) / world.heightSpacing;
			double v = (y - column.record.index[1] * world.tileSize) / world.heightSpacing;
			auto last = static_cast<double>(world.samplesPerColumn - 1);
			u = std::clamp(u, 0.0, last);
			v = std::clamp(v, 0.0, last);
			auto i = std::min(static_cast<std::uint32_t>(u), world.samplesPerColumn - 2);
			auto j = std::min(static_cast<std::uint32_t>(v), world.samplesPerColumn - 2);
			double fu = u - i, fv = v - j;
			std::array<float, 3> weights{};
			for (int k = 0; k < 3; ++k)
			{
				auto at = [&](std::uint32_t a, std::uint32_t b) {
					return column.blend[(static_cast<std::size_t>(b) * world.samplesPerColumn + a) * 3 + static_cast<std::size_t>(k)] / 255.0;
				};
				double value = (at(i, j) * (1.0 - fu) + at(i + 1, j) * fu) * (1.0 - fv) + (at(i, j + 1) * (1.0 - fu) + at(i + 1, j + 1) * fu) * fv;
				weights[static_cast<std::size_t>(k)] =
					Smoothstep(ground.blendStart[static_cast<std::size_t>(k)], ground.blendEnd[static_cast<std::size_t>(k)], static_cast<float>(value));
			}
			std::array<float, 4> shown{1.0f, 0.0f, 0.0f, 0.0f};
			if (column.blend.empty())
				return shown;
			for (int k = 0; k < 3; ++k)
			{
				float w = weights[static_cast<std::size_t>(k)];
				for (int below = 0; below <= k; ++below)
					shown[static_cast<std::size_t>(below)] *= 1.0f - w;
				shown[static_cast<std::size_t>(k + 1)] = w;
			}
			return shown;
		}

		bool UnderSea(const level::Level& level, double x, double y, double z)
		{
			for (const auto& sea : level.seas)
			{
				if (x >= sea.areaMin[0] && x <= sea.areaMax[0] && y >= sea.areaMin[1] && y <= sea.areaMax[1] && z < sea.surface)
					return true;
			}
			return false;
		}

		/// A cell's sprites. Worker thread: everything it reads stays as it is while the level is held
		std::shared_ptr<Cell> MakeCell(std::shared_ptr<const level::Level> level, const std::vector<DetailType>& types,
			const std::unordered_map<std::uint32_t, GroundDetails>& grounds, double mostDensity, std::int64_t cx, std::int64_t cy)
		{
			auto cell = std::make_shared<Cell>();
			cell->x = cx;
			cell->y = cy;
			double x0 = static_cast<double>(cx) * CellSize, y0 = static_cast<double>(cy) * CellSize;
			cell->bounds = {{x0, y0, 1e300}, {x0 + CellSize, y0 + CellSize, -1e300}};
			Random random{static_cast<std::uint64_t>(cx) * 0x9E3779B97F4A7C15ull ^ static_cast<std::uint64_t>(cy) * 0xC2B2AE3D27D4EB4Full ^ 0x5bd1e995u};
			auto spots = static_cast<int>(std::min<double>(MostSpots, mostDensity * CellSize * CellSize * 0.000001));
			double step = level->world.heightSpacing * 0.5;
			for (int s = 0; s < spots; ++s)
			{
				double x = x0 + random.Unit() * CellSize, y = y0 + random.Unit() * CellSize;
				double pick = random.Unit(), keep = random.Unit(), rank = random.Unit(), yaw = random.Unit() * 2.0 * std::numbers::pi;
				const auto* column = level->ColumnAt(level->TileIndexOf(x), level->TileIndexOf(y));
				if (!column)
					continue;
				auto found = grounds.find(column->record.material);
				if (found == grounds.end())
					continue;
				auto height = level->GroundHeight(x, y);
				if (!height)
					continue;
				auto shown = Coverage(*level, *column, x, y, found->second);
				int layer = 0;
				for (float sum = shown[0]; layer < 3 && pick > sum; sum += shown[static_cast<std::size_t>(layer + 1)])
					++layer;
				int typeIndex = found->second.types[static_cast<std::size_t>(layer)];
				if (typeIndex < 0)
					continue;
				const auto& type = types[static_cast<std::size_t>(typeIndex)];
				if (keep * mostDensity > type.density)
					continue;
				const auto* group = SelectGroup(type, layer == 0 ? 1.0f : shown[static_cast<std::size_t>(layer)], random);
				if (!group || group->sprites.empty())
					continue;
				double choice = random.Unit();
				const Sprite* sprite = nullptr;
				for (const auto& candidate : group->sprites)
				{
					if (choice < candidate.amount)
					{
						sprite = &candidate;
						break;
					}
				}
				if (!sprite)
					continue;
				// vbsp's angle test: always below minAngle, never past maxAngle, a falling chance between
				auto east = level->GroundHeight(x + step, y), north = level->GroundHeight(x, y + step);
				double cosAngle = 1.0;
				if (east && north)
					cosAngle = 1.0 / std::sqrt(1.0 + std::pow((*east - *height) / step, 2.0) + std::pow((*north - *height) / step, 2.0));
				if (cosAngle < sprite->maxCos)
					continue;
				if (cosAngle < sprite->minCos && random.Unit() > (cosAngle - sprite->maxCos) / (sprite->minCos - sprite->maxCos))
					continue;
				double z = *height;
				if (UnderSea(*level, x, y, z))
					continue;
				auto cover = level::Trace(*level, {x, y, z + CoverHeight}, {0.0, 0.0, -CoverHeight + 0.5}, {}, SolidMask);
				if (cover.fraction < 1.0 || cover.startSolid)
					continue;
				float scale = sprite->scaleDeviation != 0.0f ? static_cast<float>(std::abs(random.Gaussian(1.0, sprite->scaleDeviation))) : 1.0f;
				auto light = GroundLight(*level, *column, x, y);
				Instance instance{};
				instance.place[0] = static_cast<float>(x - x0);
				instance.place[1] = static_cast<float>(y - y0);
				instance.place[2] = static_cast<float>(z);
				instance.place[3] = static_cast<float>(rank);
				for (int k = 0; k < 4; ++k)
				{
					instance.extent[k] = sprite->extent[k] * scale;
					instance.uv[k] = sprite->uv[k];
				}
				instance.colour[0] = light[0];
				instance.colour[1] = light[1];
				instance.colour[2] = light[2];
				instance.turn[0] = static_cast<float>(std::cos(yaw));
				instance.turn[1] = static_cast<float>(std::sin(yaw));
				instance.turn[2] = static_cast<float>(sprite->orientation);
				cell->instances.push_back(instance);
				cell->bounds.min.z = std::min(cell->bounds.min.z, z + instance.extent[2] * MostGrowth);
				cell->bounds.max.z = std::max(cell->bounds.max.z, z + instance.extent[3] * MostGrowth);
			}
			// as wide as a grown sprite reaches past the cell
			double reach = 0.0;
			for (const auto& instance : cell->instances)
				reach = std::max({reach, static_cast<double>(std::abs(instance.extent[0])), static_cast<double>(std::abs(instance.extent[1]))});
			reach *= MostGrowth;
			cell->bounds.min.x -= reach;
			cell->bounds.min.y -= reach;
			cell->bounds.max.x += reach;
			cell->bounds.max.y += reach;
			return cell;
		}

		/// worldspawn's key, from the stub's entities
		std::optional<std::string> WorldspawnKey(const level::Level& level, std::string_view key)
		{
			for (const auto& block : world::ParseKeyValueBlocks(level.entities))
			{
				if (block.Get("classname") == std::optional<std::string_view>("worldspawn"))
				{
					if (auto value = block.Get(key))
						return std::string(*value);
					return std::nullopt;
				}
			}
			return std::nullopt;
		}

		/// The detail types the ground's materials name, the sprite sheet, and the cells let go
		void Setup(State& state, std::shared_ptr<const level::Level> level)
		{
			RetireCells(state);
			state.types.clear();
			state.grounds.clear();
			state.mostDensity = 0.0;
			state.sheet.reset();
			state.level = level.get();
			state.held = level;
			if (!level || level->columns.empty())
				return;

			auto file = WorldspawnKey(*level, "detailvbsp").value_or("detail.vbsp");
			auto bytes = ReadGameFile(file);
			if (!bytes)
				return;
			auto tokens = Tokens(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
			Node root;
			std::size_t at = 0;
			ParseChildren(tokens, at, root);
			const Node* details = root.children.empty() ? nullptr : &root.children.front();
			if (!details)
				return;

			std::map<std::string, int> typeIndex;
			auto typeNamed = [&](std::string_view name) -> int {
				auto key = Lower(name);
				if (auto found = typeIndex.find(key); found != typeIndex.end())
					return found->second;
				const Node* node = nullptr;
				for (const auto& child : details->children)
				{
					if (child.block && Lower(child.key) == key)
						node = &child;
				}
				int index = -1;
				if (node)
				{
					DetailType type;
					type.density = node->Number("density").value_or(0.0);
					for (const auto& group : node->children)
					{
						if (group.block)
							type.groups.push_back(ReadGroup(group));
					}
					std::ranges::stable_sort(type.groups, {}, &Group::alpha);
					bool sprites = std::ranges::any_of(type.groups, [](const Group& g) { return !g.sprites.empty(); });
					if (type.density > 0.0 && sprites)
					{
						index = static_cast<int>(state.types.size());
						state.mostDensity = std::max(state.mostDensity, type.density);
						state.types.push_back(std::move(type));
					}
				}
				else
					Log::Warning("detail objects: no detail type \"{}\" in {}", name, file);
				typeIndex.emplace(key, index);
				return index;
			};

			for (const auto& column : level->columns)
			{
				auto material = column.record.material;
				if (state.grounds.contains(material))
					continue;
				GroundDetails ground;
				if (auto vmt = LoadVmt("materials/" + level->MaterialName(material) + ".vmt"))
				{
					constexpr const char* Keys[4] = {"%detailtype", "%detailtype2", "%detailtype3", "%detailtype4"};
					for (int k = 0; k < 4; ++k)
					{
						if (auto name = vmt->Get(Keys[k]))
							ground.types[static_cast<std::size_t>(k)] = typeNamed(*name);
					}
					for (int k = 0; k < 3; ++k)
					{
						auto number = std::to_string(k + 2);
						ground.blendStart[static_cast<std::size_t>(k)] =
							static_cast<float>(vmt->Number("$texture" + number + "_blendstart").value_or(0.0));
						ground.blendEnd[static_cast<std::size_t>(k)] = static_cast<float>(vmt->Number("$texture" + number + "_blendend").value_or(1.0));
					}
				}
				state.grounds.emplace(material, ground);
			}
			if (state.types.empty())
				return;

			auto sheetMaterial = WorldspawnKey(*level, "detailmaterial").value_or("detail/detailsprites");
			if (auto vmt = LoadVmt("materials/" + Normalized(sheetMaterial) + ".vmt"))
			{
				if (auto base = vmt->Get("$basetexture"))
				{
					auto vtf = ReadGameFile("materials/" + Normalized(*base) + ".vtf");
					auto image = vtf ? world::ParseVtf(*vtf) : std::unexpected(std::string("not found"));
					if (image)
						state.sheet = std::make_shared<world::Texture>(std::move(*image));
					else
						Log::Warning("detail objects: sprite sheet {}: {}", *base, image.error());
				}
			}
			Log::Info("map {}: {} detail types from {}", level->name, state.types.size(), file);
		}

		constexpr const char* ShaderSource = R"(
float4 viewProjection[4] : register(c0);
// the cell's corner, in the view's frame
float4 cellCorner : register(c4);
// the eye, in the view's frame
float4 eye : register(c5);
// x the distance all are drawn to, y the reach, z the most a sprite grows
float4 lod : register(c8);

struct VsIn
{
	float2 corner : POSITION;
	float4 place : TEXCOORD0;
	float4 extent : TEXCOORD1;
	float4 uv : TEXCOORD2;
	float4 colour : TEXCOORD3;
	float4 turn : TEXCOORD4;
};

struct VsOut
{
	float4 position : POSITION;
	float4 uvFog : TEXCOORD0;
	float4 colourFade : TEXCOORD1;
};

VsOut Vs(VsIn v)
{
	VsOut o;
	float3 base = cellCorner.xyz + v.place.xyz;
	float3 toEye = eye.xyz - base;
	float distance = length(toEye);
	float share = saturate(lod.x * lod.x / max(distance * distance, 1.0)) * saturate((lod.y - distance) / (lod.y * 0.25));
	float fade = saturate((share - v.place.w) * 16.0);
	float grow = min(rsqrt(max(share, 0.0001)), lod.z);
	float2 flat = toEye.xy / max(length(toEye.xy), 0.001);
	float3 right = v.turn.z > 0.5 ? float3(-flat.y, flat.x, 0) : float3(v.turn.x, v.turn.y, 0);
	// far ones grow wider more than taller
	float2 local = float2(lerp(v.extent.x, v.extent.y, v.corner.x) * grow, lerp(v.extent.z, v.extent.w, v.corner.y) * sqrt(grow));
	float4 world = float4(base + right * local.x + float3(0, 0, local.y), 1);
	o.position = float4(dot(viewProjection[0], world), dot(viewProjection[1], world), dot(viewProjection[2], world), dot(viewProjection[3], world));
	// past its share: behind the near plane, clipped away
	if (fade <= 0)
		o.position = float4(0, 0, -1, 1);
	o.uvFog = float4(lerp(v.uv.x, v.uv.z, v.corner.x), lerp(v.uv.w, v.uv.y, v.corner.y), o.position.z, world.z);
	o.colourFade = float4(v.colour.rgb, fade);
	return o;
}

sampler2D sheet : register(s0);
float4 fogParams : register(c2);
float4 fogColour : register(c3);
// x the eye's height, y the tone mapping scale
float4 eyeAndScale : register(c4);

// common_ps_fxc.h's CalcPixelFogFactor and BlendPixelFog
float3 Fogged(float3 colour, float4 uvFog)
{
	float projectedZ = uvFog.z;
	float height = uvFog.w;
	if (fogColour.w > 0)
	{
		float underWater = saturate((fogParams.y - height) / (eyeAndScale.x - height));
		return lerp(colour, fogColour.rgb, saturate(underWater * projectedZ * fogParams.w));
	}
	float fog = saturate(min(fogParams.z, projectedZ * fogParams.w - fogParams.x));
	return lerp(colour, fogColour.rgb, fog * fog);
}

float Dither(float2 pixel)
{
	float2 fine = fmod(floor(pixel), 2.0);
	float2 coarse = fmod(floor(pixel * 0.5), 2.0);
	float rank = 4.0 * fmod(2.0 * fine.x + 3.0 * fine.y, 4.0) + fmod(2.0 * coarse.x + 3.0 * coarse.y, 4.0);
	return (rank + 0.5) / 16.0;
}

float4 Ps(VsOut i, float2 pixel : VPOS) : COLOR
{
	clip(i.colourFade.w - Dither(pixel));
	float4 albedo = tex2D(sheet, i.uvFog.xy);
	clip(albedo.a - 0.5);
	return float4(Fogged(albedo.rgb * i.colourFade.rgb * eyeAndScale.y, i.uvFog), 1.0);
}
)";

		using D3DCompileFn = HRESULT(WINAPI*)(const void*, SIZE_T, const char*, const D3D_SHADER_MACRO*, void*, const char*, const char*, UINT, UINT,
			ID3DBlob**, ID3DBlob**);

		/// Shaders, the quad and the sheet. Render thread
		bool MakeShared(Gpu& gpu, IDirect3DDevice9& device, const world::Texture& sheet)
		{
			if (gpu.tried)
				return !gpu.failed;
			gpu.tried = true;
			gpu.failed = true;
			platform::DeviceMemoryTag tag("detail sprites");
			auto* compiler = LoadLibraryA("d3dcompiler_47.dll");
			auto compile = compiler ? reinterpret_cast<D3DCompileFn>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
			if (!compile)
			{
				Log::Error("detail objects: no d3dcompiler_47.dll, they aren't drawn");
				return false;
			}
			auto shader = [&](const char* entry, const char* profile) -> ID3DBlob* {
				ID3DBlob* code = nullptr;
				ID3DBlob* errors = nullptr;
				HRESULT made = compile(ShaderSource, std::strlen(ShaderSource), "detail_objects", nullptr, nullptr, entry, profile, 0, 0, &code, &errors);
				if (FAILED(made))
					Log::Error("detail objects: {} didn't compile: {}", entry,
						errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : "");
				if (errors)
					errors->Release();
				return SUCCEEDED(made) ? code : nullptr;
			};
			auto* vs = shader("Vs", "vs_3_0");
			auto* ps = shader("Ps", "ps_3_0");
			bool made = vs && ps && SUCCEEDED(device.CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &gpu.vs)) &&
				SUCCEEDED(device.CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &gpu.ps));
			if (vs)
				vs->Release();
			if (ps)
				ps->Release();
			if (!made)
				return false;

			const D3DVERTEXELEMENT9 elements[] = {
				{0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
				{1, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
				{1, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1},
				{1, 32, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2},
				{1, 48, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3},
				{1, 64, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4},
				D3DDECL_END(),
			};
			if (FAILED(device.CreateVertexDeclaration(elements, &gpu.declaration)))
				return false;

			const float corners[8] = {0, 0, 1, 0, 1, 1, 0, 1};
			const std::uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
			void* at = nullptr;
			if (FAILED(device.CreateVertexBuffer(sizeof(corners), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &gpu.quad, nullptr)) ||
				FAILED(gpu.quad->Lock(0, 0, &at, 0)))
				return false;
			std::memcpy(at, corners, sizeof(corners));
			gpu.quad->Unlock();
			if (FAILED(device.CreateIndexBuffer(sizeof(indices), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &gpu.indices, nullptr)) ||
				FAILED(gpu.indices->Lock(0, 0, &at, 0)))
				return false;
			std::memcpy(at, indices, sizeof(indices));
			gpu.indices->Unlock();

			// through a system memory copy, which UpdateTexture moves over
			D3DFORMAT format = D3DFMT_A8R8G8B8;
			switch (sheet.format)
			{
			case world::TexelFormat::Dxt1: format = D3DFMT_DXT1; break;
			case world::TexelFormat::Dxt3: format = D3DFMT_DXT3; break;
			case world::TexelFormat::Dxt5: format = D3DFMT_DXT5; break;
			case world::TexelFormat::Bgra8: break;
			}
			auto levels = static_cast<UINT>(sheet.mips.size());
			IDirect3DTexture9* staging = nullptr;
			if (FAILED(device.CreateTexture(static_cast<UINT>(sheet.width), static_cast<UINT>(sheet.height), levels, 0, format, D3DPOOL_SYSTEMMEM,
					&staging, nullptr)))
				return false;
			for (UINT level = 0; level < levels; ++level)
			{
				D3DLOCKED_RECT rect{};
				if (FAILED(staging->LockRect(level, &rect, nullptr, 0)))
				{
					staging->Release();
					return false;
				}
				int height = std::max(1, sheet.height >> level);
				int rows = sheet.format == world::TexelFormat::Bgra8 ? height : std::max(1, (height + 3) / 4);
				const auto& bytes = sheet.mips[level];
				auto rowBytes = bytes.size() / static_cast<std::size_t>(rows);
				for (int r = 0; r < rows; ++r)
					std::memcpy(static_cast<std::uint8_t*>(rect.pBits) + static_cast<std::size_t>(r) * static_cast<std::size_t>(rect.Pitch),
						bytes.data() + static_cast<std::size_t>(r) * rowBytes, rowBytes);
				staging->UnlockRect(level);
			}
			bool uploaded = SUCCEEDED(device.CreateTexture(static_cast<UINT>(sheet.width), static_cast<UINT>(sheet.height), levels, 0, format,
								D3DPOOL_DEFAULT, &gpu.sheet, nullptr)) &&
				SUCCEEDED(device.UpdateTexture(staging, gpu.sheet));
			staging->Release();
			if (!uploaded)
				return false;
			gpu.failed = false;
			return true;
		}

		void ReleaseShared(Gpu& gpu)
		{
			for (IUnknown* object : std::initializer_list<IUnknown*>{gpu.vs, gpu.ps, gpu.declaration, gpu.quad, gpu.indices, gpu.sheet})
			{
				if (object)
					object->Release();
			}
			gpu = Gpu{};
		}

		/// The cells near the eye there and being made, those far away let go
		void UpdateCells(State& state, const math::Vector3d& eye)
		{
			for (auto it = state.making.begin(); it != state.making.end();)
			{
				if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
				{
					++it;
					continue;
				}
				state.cells[it->first] = it->second.get();
				it = state.making.erase(it);
			}
			double keepReach = DetailReach + CellSize * 2.0;
			for (auto it = state.cells.begin(); it != state.cells.end();)
			{
				const auto& bounds = it->second->bounds;
				double dx = std::max({bounds.min.x - eye.x, 0.0, eye.x - bounds.max.x});
				double dy = std::max({bounds.min.y - eye.y, 0.0, eye.y - bounds.max.y});
				if (dx * dx + dy * dy > keepReach * keepReach)
					it = state.cells.erase(it);
				else
					++it;
			}
			// nearest first
			auto lowX = static_cast<std::int64_t>(std::floor((eye.x - DetailReach) / CellSize));
			auto highX = static_cast<std::int64_t>(std::floor((eye.x + DetailReach) / CellSize));
			auto lowY = static_cast<std::int64_t>(std::floor((eye.y - DetailReach) / CellSize));
			auto highY = static_cast<std::int64_t>(std::floor((eye.y + DetailReach) / CellSize));
			std::vector<std::pair<double, std::pair<std::int64_t, std::int64_t>>> wanted;
			for (auto y = lowY; y <= highY; ++y)
			{
				for (auto x = lowX; x <= highX; ++x)
				{
					auto key = std::pair{x, y};
					if (state.cells.contains(key) || state.making.contains(key))
						continue;
					double cx = std::clamp(eye.x, static_cast<double>(x) * CellSize, static_cast<double>(x + 1) * CellSize);
					double cy = std::clamp(eye.y, static_cast<double>(y) * CellSize, static_cast<double>(y + 1) * CellSize);
					double distance = std::hypot(cx - eye.x, cy - eye.y);
					if (distance <= DetailReach)
						wanted.push_back({distance, key});
				}
			}
			std::ranges::sort(wanted);
			for (const auto& [distance, key] : wanted)
			{
				if (static_cast<int>(state.making.size()) >= CellsInFlight)
					break;
				state.making.emplace(key, std::async(std::launch::async, MakeCell, state.held, std::cref(state.types), std::cref(state.grounds),
					state.mostDensity, key.first, key.second));
			}
		}
	}

	void ReleaseDetailObjects()
	{
		Setup(Current(), nullptr);
	}

	void DrawDetailObjects(const math::Vector3d& frame, const math::Vector3d& eye, const std::function<bool(const partition::Bounds&)>& visible)
	{
		auto& state = Current();
		auto level = level::CurrentLevel();
		if (level.get() != state.level)
			Setup(state, level);
		if (!level || state.types.empty() || !state.sheet)
			return;
		if (int resets = platform::DeviceResets(); resets != state.resets)
		{
			state.resets = resets;
			RetireCells(state);
			OnRenderThread([](IDirect3DDevice9&) { ReleaseShared(GpuNow()); });
		}
		UpdateCells(state, eye);

		std::vector<std::shared_ptr<Cell>> drawn;
		for (const auto& [key, cell] : state.cells)
		{
			if (!cell->instances.empty() && visible(cell->bounds))
				drawn.push_back(cell);
		}
		if (drawn.empty())
			return;
		auto viewProjection = CurrentViewProjection();
		if (!viewProjection)
			return;
		auto fog = ViewFogConstants();
		auto eyeInFrame = (eye - frame).ToFloat();
		OnRenderThread([drawn = std::move(drawn), viewProjection = *viewProjection, fog, eyeInFrame, frame, sheet = state.sheet](IDirect3DDevice9& device) {
			{
				std::vector<IUnknown*> letGo;
				{
					std::scoped_lock lock(retiredMutex);
					letGo.swap(retired);
				}
				for (auto* object : letGo)
					object->Release();
			}
			auto& gpu = GpuNow();
			if (!MakeShared(gpu, device, *sheet))
				return;
			device.SetVertexShader(gpu.vs);
			device.SetPixelShader(gpu.ps);
			device.SetVertexDeclaration(gpu.declaration);
			device.SetStreamSource(0, gpu.quad, 0, sizeof(float) * 2);
			device.SetIndices(gpu.indices);
			device.SetTexture(0, gpu.sheet);
			device.SetVertexShaderConstantF(0, viewProjection.data(), 4);
			const float eyeAt[4] = {eyeInFrame.x, eyeInFrame.y, eyeInFrame.z, 0.0f};
			device.SetVertexShaderConstantF(5, eyeAt, 1);
			const float lod[4] = {static_cast<float>(DetailFullDensity), static_cast<float>(DetailReach), MostGrowth, 0.0f};
			device.SetVertexShaderConstantF(8, lod, 1);
			device.SetPixelShaderConstantF(2, fog.data(), 3);
			device.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
			device.SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
			device.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			device.SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device.SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			device.SetRenderState(D3DRS_STENCILENABLE, FALSE);
			device.SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			device.SetRenderState(D3DRS_FOGENABLE, FALSE);
			device.SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
			device.SetRenderState(D3DRS_DEPTHBIAS, 0);
			device.SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
			device.SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
			device.SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
			device.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
			device.SetSamplerState(0, D3DSAMP_SRGBTEXTURE, TRUE);
			for (const auto& cell : drawn)
			{
				if (!cell->gpu && !cell->gpuTried)
				{
					cell->gpuTried = true;
					platform::DeviceMemoryTag tag("detail sprites");
					auto bytes = static_cast<UINT>(cell->instances.size() * sizeof(Instance));
					void* at = nullptr;
					if (SUCCEEDED(device.CreateVertexBuffer(bytes, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &cell->gpu, nullptr)) &&
						SUCCEEDED(cell->gpu->Lock(0, 0, &at, 0)))
					{
						std::memcpy(at, cell->instances.data(), bytes);
						cell->gpu->Unlock();
					}
				}
				if (!cell->gpu)
					continue;
				const float corner[4] = {static_cast<float>(static_cast<double>(cell->x) * CellSize - frame.x),
					static_cast<float>(static_cast<double>(cell->y) * CellSize - frame.y), static_cast<float>(-frame.z), 0.0f};
				device.SetVertexShaderConstantF(4, corner, 1);
				device.SetStreamSource(1, cell->gpu, 0, sizeof(Instance));
				device.SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | static_cast<UINT>(cell->instances.size()));
				device.SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1u);
				device.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
			}
			device.SetStreamSourceFreq(0, 1);
			device.SetStreamSourceFreq(1, 1);
			device.SetStreamSource(1, nullptr, 0, 0);
		});
	}
}
