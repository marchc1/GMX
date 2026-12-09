#include "gmx/client/bone_setup_patch.h"

#include "gmx/client/client_binary.h"
#include "gmx/client/far_entities.h"
#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/mirror/mirror.h"

#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace gmx::client
{
	namespace
	{
		/// Past this from the frame a float is coarser than stock's at the edge of its map
		constexpr float FarFromFrame = 16384.0f;
		constexpr std::size_t MaxEntities = 4096;
		/// matrix3x4_t: three rows of four, the translation last in each
		constexpr std::size_t BoneFloats = 12;
		/// C_BaseEntity::m_pMoveChild, the handle after m_pMoveParent (client.dll 2026.12.03)
		constexpr std::ptrdiff_t MoveChildAfterParent = 4;
		/// C_BaseAnimating::m_Attachments, a CUtlVector<CAttachmentData> 0x40 after m_CachedBoneData: its memory and
		/// count from the cached bones' count (client.dll 2026.12.03)
		constexpr std::ptrdiff_t AttachmentsAfterBoneCount = 0x30;
		constexpr std::ptrdiff_t AttachmentCountAfterBoneCount = 0x40;
		/// CAttachmentData: m_AttachmentToWorld first
		constexpr std::size_t AttachmentFloats = 19;

		using SetupBonesFn = bool (*)(void* renderable, float* out, int maxBones, int mask, double time);
		using GetAbsOriginFn = const math::Vector3f* (*)(void* entity);
		using GetRefEHandleFn = const std::uint32_t* (*)(void* entity);

		struct Bone
		{
			math::Vector3f floats;
			math::Vector3d world;
			bool kept = false;
		};

		struct Placed
		{
			std::uint32_t handle;
			math::Vector3d origin;
		};

		struct State
		{
			ClientBinary binary;
			std::optional<Detour> detour;
			SetupBonesFn original = nullptr;
			std::mutex mutex;
			std::unordered_map<std::uint32_t, std::vector<Bone>> bones;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		thread_local std::vector<Placed> placed;

		template <class T>
		T& Field(void* object, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<T*>(static_cast<std::byte*>(object) + offset);
		}

		math::Vector3f Translation(const float* bone)
		{
			return {bone[3], bone[7], bone[11]};
		}

		void SetTranslation(float* bone, const math::Vector3f& translation)
		{
			bone[3] = translation.x;
			bone[7] = translation.y;
			bone[11] = translation.z;
		}

		math::Vector3f Marked(math::Vector3f translation)
		{
			std::uint32_t bits;
			std::memcpy(&bits, &translation.x, sizeof(bits));
			bits ^= 1;
			std::memcpy(&translation.x, &bits, sizeof(bits));
			return translation;
		}

		bool Far(const math::Vector3f& v)
		{
			return std::abs(v.x) > FarFromFrame || std::abs(v.y) > FarFromFrame || std::abs(v.z) > FarFromFrame;
		}

		bool SetupBonesHook(void* renderable, float* out, int maxBones, int mask, double time)
		{
			auto& state = Current();
			const auto& b = state.binary;
			auto* entity = static_cast<std::byte*>(renderable) - b.renderable;
			auto frame = engine::ClientFrame();
			if (!frame || Field<std::uint32_t>(entity, b.moveParent) != InvalidHandle ||
				Field<std::uint32_t>(entity, b.moveParent + MoveChildAfterParent) != InvalidHandle || Field<bool>(entity, b.renderOriginSet) ||
				Field<void*>(entity, b.ik))
				return state.original(renderable, out, maxBones, mask, time);
			auto* abs = (*reinterpret_cast<GetAbsOriginFn**>(entity))[GetAbsOriginSlot](entity);
			auto local = *abs;
			if (!Far(local))
				return state.original(renderable, out, maxBones, mask, time);

			auto handle = *(*reinterpret_cast<GetRefEHandleFn**>(entity))[GetRefEHandleSlot](entity);
			// Each bone's x gets its last bit flipped first, a value setting it up won't give. The bones still like that
			// weren't set up, and get theirs back
			std::vector<math::Vector3f> before;
			if (auto* cache = Field<float*>(entity, b.boneCache))
			{
				int count = Field<int>(entity, b.boneCount);
				for (int i = 0; i < count; ++i)
				{
					auto* bone = cache + i * BoneFloats;
					before.push_back(Translation(bone));
					SetTranslation(bone, Marked(before.back()));
				}
			}
			// the attachments, which the same pass works out from the bones, too
			auto* attachments = Field<float*>(entity, b.boneCount + AttachmentsAfterBoneCount);
			int attachmentCount = attachments ? Field<int>(entity, b.boneCount + AttachmentCountAfterBoneCount) : 0;
			std::vector<math::Vector3f> attachmentsBefore;
			for (int i = 0; i < attachmentCount; ++i)
			{
				auto* attachment = attachments + i * AttachmentFloats;
				attachmentsBefore.push_back(Translation(attachment));
				SetTranslation(attachment, Marked(attachmentsBefore.back()));
			}

			auto origin = ExactOrigin(handle, local, *frame);
			// Written as they are, with the transform already worked out. SetLocalOrigin would mark it dirty
			auto& localOrigin = Field<math::Vector3f>(entity, b.localOrigin);
			auto& absOrigin = Field<math::Vector3f>(entity, b.absOrigin);
			auto savedLocal = localOrigin;
			localOrigin = absOrigin = math::Vector3f{};
			placed.push_back({handle, origin});
			bool done = state.original(renderable, out, maxBones, mask, time);
			placed.pop_back();
			localOrigin = savedLocal;
			absOrigin = local;
			for (int i = 0; i < attachmentCount; ++i)
			{
				auto* attachment = attachments + i * AttachmentFloats;
				auto translation = Translation(attachment);
				if (mirror::SameBits(translation, Marked(attachmentsBefore[i])))
					SetTranslation(attachment, attachmentsBefore[i]);
				else
					SetTranslation(attachment, mirror::Narrow(math::Vector3d(local) + math::Vector3d(translation)));
			}

			auto* cache = Field<float*>(entity, b.boneCache);
			int count = cache ? Field<int>(entity, b.boneCount) : 0;
			std::lock_guard lock(state.mutex);
			if (state.bones.size() >= MaxEntities && !state.bones.contains(handle))
				state.bones.clear();
			auto& kept = state.bones[handle];
			kept.resize(count);
			for (int i = 0; i < count; ++i)
			{
				auto* bone = cache + i * BoneFloats;
				auto translation = Translation(bone);
				if (i < static_cast<int>(before.size()) && mirror::SameBits(translation, Marked(before[i])))
				{
					SetTranslation(bone, before[i]);
					continue;
				}
				auto floats = mirror::Narrow(math::Vector3d(local) + math::Vector3d(translation));
				kept[i] = {floats, origin + math::Vector3d(translation), true};
				SetTranslation(bone, floats);
			}
			// the copy SetupBones gave back is of the bones around the origin
			if (done && out && count <= maxBones)
				std::memcpy(out, cache, count * BoneFloats * sizeof(float));
			return done;
		}
	}

	bool Placing()
	{
		return !placed.empty();
	}

	std::optional<math::Vector3d> PlacedOrigin(std::uint32_t handle)
	{
		for (auto at = placed.rbegin(); at != placed.rend(); ++at)
		{
			if (at->handle == handle)
				return at->origin;
		}
		return std::nullopt;
	}

	std::optional<math::Vector3d> ExactBone(std::uint32_t handle, int bone, const math::Vector3f& translation)
	{
		auto& state = Current();
		std::lock_guard lock(state.mutex);
		auto found = state.bones.find(handle);
		if (found == state.bones.end() || bone < 0 || bone >= static_cast<int>(found->second.size()))
			return std::nullopt;
		const auto& kept = found->second[bone];
		if (!kept.kept || !mirror::SameBits(kept.floats, translation))
			return std::nullopt;
		return kept.world;
	}

	std::expected<void, std::string> BoneSetupPatch::Apply(const ModuleImage& image)
	{
		auto binary = ClientBinary::Shared(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto& state = Current();
		state.binary = *binary;
		auto detour = Detour::Create(reinterpret_cast<void*>(binary->setupBones), reinterpret_cast<void*>(&SetupBonesHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<SetupBonesFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
