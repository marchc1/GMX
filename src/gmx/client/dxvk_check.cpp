#include "gmx/client/dxvk_check.h"

#include "gmx/log.h"
#include "gmx/platform/d3d9_device_patch.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <windows.h>
#include <d3d9.h>

#include <array>
#include <chrono>
#include <cmath>

// DXVK's interop interfaces (src/d3d9/d3d9_interfaces.h in DXVK): the same IDs and methods in the same order. Only what
// GMX calls is spelled out

struct D3D9VkExtImageDesc
{
	D3DRESOURCETYPE Type;
	UINT Width;
	UINT Height;
	UINT Depth;
	UINT MipLevels;
	DWORD Usage;
	D3DFORMAT Format;
	D3DPOOL Pool;
	D3DMULTISAMPLE_TYPE MultiSample;
	DWORD MultiSampleQuality;
	bool Discard;
	bool IsAttachmentOnly;
	bool IsLockable;
	VkImageUsageFlags ImageUsage;
};

struct __declspec(uuid("d56344f5-8d35-46fd-806d-94c351b472c1")) __declspec(novtable) ID3D9VkInteropTexture : IUnknown
{
	virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(VkImage* handle, VkImageLayout* layout, VkImageCreateInfo* info) = 0;
};

struct __declspec(uuid("2eaa4b89-0107-4bdb-87f7-0f541c493ce0")) __declspec(novtable) ID3D9VkInteropDevice : IUnknown
{
	virtual void STDMETHODCALLTYPE GetVulkanHandles(VkInstance* instance, VkPhysicalDevice* physical, VkDevice* device) = 0;
	virtual void STDMETHODCALLTYPE GetSubmissionQueue(VkQueue* queue, uint32_t* index, uint32_t* family) = 0;
	virtual void STDMETHODCALLTYPE TransitionTextureLayout(ID3D9VkInteropTexture* texture, const VkImageSubresourceRange* range,
		VkImageLayout from, VkImageLayout to) = 0;
	virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
	virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
	virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
	virtual void STDMETHODCALLTYPE LockDevice() = 0;
	virtual void STDMETHODCALLTYPE UnlockDevice() = 0;
	virtual bool STDMETHODCALLTYPE WaitForResource(IDirect3DResource9* resource, DWORD flags) = 0;
	virtual HRESULT STDMETHODCALLTYPE CreateImage(const D3D9VkExtImageDesc* desc, IDirect3DResource9** result) = 0;
};

namespace gmx::client
{
	namespace
	{
		constexpr UINT Side = 256;
		constexpr std::size_t Slots = 2;
		constexpr int FramesPerLog = 600;

		struct Check
		{
			bool tried = false;
			bool ready = false;
			ID3D9VkInteropDevice* interop = nullptr;
			IDirect3DTexture9* texture = nullptr;
			IDirect3DSurface9* surface = nullptr;
			ID3D9VkInteropTexture* image = nullptr;
			VkImage vkImage = VK_NULL_HANDLE;
			VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
			VkDevice device = VK_NULL_HANDLE;
			VkQueue queue = VK_NULL_HANDLE;
			VkCommandPool pool = VK_NULL_HANDLE;
			std::array<VkCommandBuffer, Slots> commands{};
			std::array<VkFence, Slots> fences{};
			std::size_t slot = 0;
			int frames = 0;
			double cpuMs = 0.0;
			std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

			PFN_vkWaitForFences waitForFences = nullptr;
			PFN_vkResetFences resetFences = nullptr;
			PFN_vkResetCommandBuffer resetCommandBuffer = nullptr;
			PFN_vkBeginCommandBuffer beginCommandBuffer = nullptr;
			PFN_vkEndCommandBuffer endCommandBuffer = nullptr;
			PFN_vkCmdClearColorImage cmdClearColorImage = nullptr;
			PFN_vkCmdPipelineBarrier cmdPipelineBarrier = nullptr;
			PFN_vkQueueSubmit queueSubmit = nullptr;
		};

		Check& Current()
		{
			static Check check;
			return check;
		}

		bool Setup(Check& check, IDirect3DDevice9* d3d)
		{
			if (FAILED(d3d->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&check.interop))))
			{
				Log::Warning("dxvk check: the game's device isn't DXVK's (start with -gmx_dxvk)");
				return false;
			}
			auto* loader = GetModuleHandleW(L"vulkan-1.dll");
			auto getInstanceProc = loader ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr")) : nullptr;
			if (!getInstanceProc)
			{
				Log::Error("dxvk check: vulkan-1.dll isn't loaded");
				return false;
			}
			VkInstance instance = VK_NULL_HANDLE;
			VkPhysicalDevice physical = VK_NULL_HANDLE;
			check.interop->GetVulkanHandles(&instance, &physical, &check.device);
			uint32_t queueIndex = 0, family = 0;
			check.interop->GetSubmissionQueue(&check.queue, &queueIndex, &family);
			auto getDeviceProc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(getInstanceProc(instance, "vkGetDeviceProcAddr"));
			auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(getInstanceProc(instance, "vkGetPhysicalDeviceProperties"));
			if (!getDeviceProc || !properties)
				return false;
			VkPhysicalDeviceProperties described{};
			properties(physical, &described);
			Log::Info("dxvk check: Vulkan {}.{}.{} on {}, queue family {}", VK_API_VERSION_MAJOR(described.apiVersion),
				VK_API_VERSION_MINOR(described.apiVersion), VK_API_VERSION_PATCH(described.apiVersion), described.deviceName, family);

			auto load = [&](auto& function, const char* name) {
				function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(getDeviceProc(check.device, name));
				return function != nullptr;
			};
			PFN_vkCreateCommandPool createCommandPool = nullptr;
			PFN_vkAllocateCommandBuffers allocateCommandBuffers = nullptr;
			PFN_vkCreateFence createFence = nullptr;
			if (!load(createCommandPool, "vkCreateCommandPool") || !load(allocateCommandBuffers, "vkAllocateCommandBuffers") ||
				!load(createFence, "vkCreateFence") || !load(check.waitForFences, "vkWaitForFences") || !load(check.resetFences, "vkResetFences") ||
				!load(check.resetCommandBuffer, "vkResetCommandBuffer") || !load(check.beginCommandBuffer, "vkBeginCommandBuffer") ||
				!load(check.endCommandBuffer, "vkEndCommandBuffer") || !load(check.cmdClearColorImage, "vkCmdClearColorImage") ||
				!load(check.cmdPipelineBarrier, "vkCmdPipelineBarrier") || !load(check.queueSubmit, "vkQueueSubmit"))
			{
				Log::Error("dxvk check: a Vulkan function is missing");
				return false;
			}

			VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
			poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
			poolInfo.queueFamilyIndex = family;
			VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
			allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			allocate.commandBufferCount = static_cast<uint32_t>(Slots);
			if (createCommandPool(check.device, &poolInfo, nullptr, &check.pool) != VK_SUCCESS)
				return false;
			allocate.commandPool = check.pool;
			if (allocateCommandBuffers(check.device, &allocate, check.commands.data()) != VK_SUCCESS)
				return false;
			for (auto& fence : check.fences)
			{
				VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
				fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
				if (createFence(check.device, &fenceInfo, nullptr, &fence) != VK_SUCCESS)
					return false;
			}

			// a texture Vulkan can clear
			D3D9VkExtImageDesc desc{};
			desc.Type = D3DRTYPE_TEXTURE;
			desc.Width = Side;
			desc.Height = Side;
			desc.Depth = 1;
			desc.MipLevels = 1;
			desc.Format = D3DFMT_A8R8G8B8;
			desc.Pool = D3DPOOL_DEFAULT;
			desc.MultiSample = D3DMULTISAMPLE_NONE;
			desc.ImageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			IDirect3DResource9* made = nullptr;
			if (FAILED(check.interop->CreateImage(&desc, &made)) || !made)
			{
				Log::Error("dxvk check: DXVK didn't make the texture");
				return false;
			}
			check.texture = static_cast<IDirect3DTexture9*>(made);
			if (FAILED(check.texture->GetSurfaceLevel(0, &check.surface)) ||
				FAILED(check.texture->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&check.image))) ||
				FAILED(check.image->GetVulkanImageInfo(&check.vkImage, &check.layout, nullptr)))
			{
				Log::Error("dxvk check: no Vulkan image behind the texture");
				return false;
			}
			Log::Info("dxvk check: drawing a {}x{} square cleared by Vulkan each frame", Side, Side);
			return true;
		}

		void Frame(void* raw)
		{
			auto& check = Current();
			auto* d3d = static_cast<IDirect3DDevice9*>(raw);
			if (!check.tried)
			{
				check.tried = true;
				check.ready = Setup(check, d3d);
			}
			if (!check.ready)
				return;
			auto began = std::chrono::steady_clock::now();

			auto command = check.commands[check.slot];
			auto fence = check.fences[check.slot];
			check.slot = (check.slot + 1) % Slots;
			check.waitForFences(check.device, 1, &fence, VK_TRUE, UINT64_MAX);
			check.resetFences(check.device, 1, &fence);
			check.resetCommandBuffer(command, 0);

			VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			check.interop->TransitionTextureLayout(check.image, &range, check.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
			check.interop->FlushRenderingCommands();

			VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
			begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			check.beginCommandBuffer(command, &begin);
			double t = std::chrono::duration<double>(began - check.start).count();
			VkClearColorValue colour{};
			colour.float32[0] = static_cast<float>(0.5 + 0.5 * std::sin(t * 2.0));
			colour.float32[1] = static_cast<float>(0.5 + 0.5 * std::sin(t * 2.0 + 2.1));
			colour.float32[2] = static_cast<float>(0.5 + 0.5 * std::sin(t * 2.0 + 4.2));
			colour.float32[3] = 1.0f;
			check.cmdClearColorImage(command, check.vkImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &colour, 1, &range);
			// the clear done before anything after it reads the image
			VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
			barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = check.vkImage;
			barrier.subresourceRange = range;
			check.cmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
			check.endCommandBuffer(command);

			VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
			submit.commandBufferCount = 1;
			submit.pCommandBuffers = &command;
			check.interop->LockSubmissionQueue();
			check.queueSubmit(check.queue, 1, &submit, fence);
			check.interop->ReleaseSubmissionQueue();
			check.interop->TransitionTextureLayout(check.image, &range, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, check.layout);

			IDirect3DSurface9* back = nullptr;
			if (SUCCEEDED(d3d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)))
			{
				RECT corner{16, 16, 16 + static_cast<LONG>(Side), 16 + static_cast<LONG>(Side)};
				d3d->StretchRect(check.surface, nullptr, back, &corner, D3DTEXF_NONE);
				back->Release();
			}

			check.cpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
			if (++check.frames % FramesPerLog == 0)
			{
				Log::Info("dxvk check: {} frames, {:.3f} ms of the CPU each", FramesPerLog, check.cpuMs / FramesPerLog);
				check.cpuMs = 0.0;
			}
		}
	}

	void StartDxvkCheck()
	{
		platform::BeforePresent(&Frame);
	}
}
