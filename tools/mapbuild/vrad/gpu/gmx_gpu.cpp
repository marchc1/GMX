#include "gmx_gpu.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "ambient_spv.h"
#include "direct_spv.h"
#include "gather_spv.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numeric>
#include <random>
#include <stdexcept>
#include <utility>

namespace gmxgpu
{
	namespace
	{
#define GMX_VK_FUNCTIONS( X ) \
	X( vkDestroyInstance ) X( vkEnumeratePhysicalDevices ) X( vkGetPhysicalDeviceProperties ) \
	X( vkGetPhysicalDeviceQueueFamilyProperties ) X( vkGetPhysicalDeviceMemoryProperties ) X( vkCreateDevice ) \
	X( vkDestroyDevice ) X( vkGetDeviceQueue ) X( vkCreateCommandPool ) X( vkDestroyCommandPool ) \
	X( vkAllocateCommandBuffers ) X( vkBeginCommandBuffer ) X( vkEndCommandBuffer ) X( vkResetCommandBuffer ) \
	X( vkQueueSubmit ) X( vkCreateFence ) X( vkDestroyFence ) X( vkWaitForFences ) X( vkResetFences ) \
	X( vkCreateBuffer ) X( vkDestroyBuffer ) X( vkGetBufferMemoryRequirements ) X( vkAllocateMemory ) X( vkFreeMemory ) \
	X( vkBindBufferMemory ) X( vkMapMemory ) X( vkUnmapMemory ) X( vkCreateShaderModule ) X( vkDestroyShaderModule ) \
	X( vkCreateDescriptorSetLayout ) X( vkDestroyDescriptorSetLayout ) X( vkCreatePipelineLayout ) \
	X( vkDestroyPipelineLayout ) X( vkCreateComputePipelines ) X( vkDestroyPipeline ) X( vkCreateDescriptorPool ) \
	X( vkDestroyDescriptorPool ) X( vkAllocateDescriptorSets ) X( vkUpdateDescriptorSets ) X( vkCmdBindPipeline ) \
	X( vkCmdBindDescriptorSets ) X( vkCmdPushConstants ) X( vkCmdDispatch ) X( vkCmdCopyBuffer ) \
	X( vkCmdPipelineBarrier ) X( vkDeviceWaitIdle ) X( vkGetPhysicalDeviceMemoryProperties2 ) X( vkEnumerateDeviceExtensionProperties )

		struct Vk
		{
			PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
#define GMX_VK_MEMBER( name ) PFN_##name name = nullptr;
			GMX_VK_FUNCTIONS( GMX_VK_MEMBER )
#undef GMX_VK_MEMBER
		};

		// bounce samples go up in blocks of neighbours this big
		constexpr std::size_t SampleBlock = 256;

		// the buffers the shaders read and write, by binding
		enum Binding
		{
			Nodes,
			Tris,
			LookupTriangles,
			Surfaces,
			LookupVertices,
			LightBuffer,
			Samples,
			Hemisphere,
			Gathered,
			DirectSamples,
			Lights,
			Directions,
			Lit,
			TriIds,
			AmbientPoints,
			Cubes,
			Slots,
			BindingCount,
		};

		struct GatherPush
		{
			std::uint32_t first;
			std::uint32_t count;
			std::uint32_t rays;
			std::uint32_t lookupCount;
			float nudge;
			float maxDistance;
		};

		struct DirectPush
		{
			std::uint32_t first;
			std::uint32_t count;
			std::uint32_t lightCount;
			std::uint32_t softenCosine;
			float epsilon;
			float surfaceOffset;
		};

		struct AmbientPush
		{
			std::uint32_t first;
			std::uint32_t count;
			std::uint32_t rays;
			std::uint32_t lookupCount;
			float sky[3];
			float maxDistance;
		};

		const std::uint32_t PushSize = (std::uint32_t)std::max( { sizeof( GatherPush ), sizeof( DirectPush ), sizeof( AmbientPush ) } );

		struct Buffer
		{
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			VkDeviceSize size = 0;
			/// What its memory takes
			VkDeviceSize allocated = 0;
		};

		/// How long a submission is meant to keep the GPU busy. Windows resets a GPU that spends 2 s on one
		const double SubmitSeconds = 0.1;
		/// The rays a second the first submission is sized for, before any have been timed
		const double FirstRaysPerSecond = 16.0e6;
		const VkDeviceSize StagingSize = 64ull << 20;
		/// GPU memory left free past the buffers, for the driver and the rest of the system
		const VkDeviceSize MemorySpare = 512ull << 20;

		// A position as a cell and a float from its corner
		void Split( const double p[3], std::int32_t cell[3], float local[3] )
		{
			for ( int k = 0; k < 3; k++ )
			{
				double c = std::floor( p[k] / CellSize );
				cell[k] = (std::int32_t)c;
				local[k] = (float)( p[k] - c * CellSize );
			}
		}

		template <class T>
		std::uint32_t Bits( T value )
		{
			static_assert( sizeof( T ) == 4 );
			std::uint32_t bits;
			std::memcpy( &bits, &value, 4 );
			return bits;
		}

		// ---- the BVH

		struct BuildNode
		{
			float lo[3];
			std::uint32_t first;
			float hi[3];
			std::uint32_t count;
		};
		static_assert( sizeof( BuildNode ) == 32 );

		struct Box
		{
			float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
			float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };

			void Grow( const float p[3] )
			{
				for ( int k = 0; k < 3; k++ )
				{
					lo[k] = std::min( lo[k], p[k] );
					hi[k] = std::max( hi[k], p[k] );
				}
			}
			void Grow( const Box &b )
			{
				Grow( b.lo );
				Grow( b.hi );
			}
			float Area() const
			{
				float d[3] = { hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] };
				if ( d[0] < 0.0f )
					return 0.0f;
				return d[0] * d[1] + d[1] * d[2] + d[2] * d[0];
			}
		};

		struct FloatTriangle
		{
			float a[3], b[3], c[3];
		};

		// Binned surface area heuristic, a leaf at four triangles or fewer. An inner node's children are next to each other
		std::vector<BuildNode> BuildBvh( const std::vector<FloatTriangle> &triangles, std::vector<std::uint32_t> &order )
		{
			const int Bins = 16;
			const std::uint32_t LeafSize = 4;
			std::size_t n = triangles.size();
			std::vector<Box> boxes( n );
			std::vector<std::array<float, 3>> centres( n );
			for ( std::size_t i = 0; i < n; i++ )
			{
				boxes[i].Grow( triangles[i].a );
				boxes[i].Grow( triangles[i].b );
				boxes[i].Grow( triangles[i].c );
				for ( int k = 0; k < 3; k++ )
					centres[i][k] = ( boxes[i].lo[k] + boxes[i].hi[k] ) * 0.5f;
			}
			order.resize( n );
			for ( std::size_t i = 0; i < n; i++ )
				order[i] = (std::uint32_t)i;

			std::vector<BuildNode> nodes;
			nodes.reserve( std::max<std::size_t>( 1, n * 2 ) );
			nodes.push_back( {} );
			struct Work
			{
				std::uint32_t node, begin, end;
			};
			std::vector<Work> work = { { 0, 0, (std::uint32_t)n } };
			while ( !work.empty() )
			{
				Work w = work.back();
				work.pop_back();
				Box bounds, centroid;
				for ( std::uint32_t i = w.begin; i < w.end; i++ )
				{
					bounds.Grow( boxes[order[i]] );
					centroid.Grow( centres[order[i]].data() );
				}
				auto setLeaf = [&]() {
					BuildNode &node = nodes[w.node];
					std::memcpy( node.lo, bounds.lo, sizeof( node.lo ) );
					std::memcpy( node.hi, bounds.hi, sizeof( node.hi ) );
					node.first = w.begin;
					node.count = std::max( w.end - w.begin, 1u );
				};
				std::uint32_t count = w.end - w.begin;
				if ( count <= LeafSize )
				{
					setLeaf();
					continue;
				}
				int axis = 0;
				for ( int k = 1; k < 3; k++ )
				{
					if ( centroid.hi[k] - centroid.lo[k] > centroid.hi[axis] - centroid.lo[axis] )
						axis = k;
				}
				float extent = centroid.hi[axis] - centroid.lo[axis];
				std::uint32_t middle = w.begin;
				if ( extent > 0.0f )
				{
					Box binBoxes[Bins];
					std::uint32_t binCounts[Bins] = {};
					auto binOf = [&]( std::uint32_t t ) {
						int b = (int)( ( centres[t][axis] - centroid.lo[axis] ) / extent * Bins );
						return std::clamp( b, 0, Bins - 1 );
					};
					for ( std::uint32_t i = w.begin; i < w.end; i++ )
					{
						int b = binOf( order[i] );
						binBoxes[b].Grow( boxes[order[i]] );
						binCounts[b]++;
					}
					float bestCost = FLT_MAX;
					int bestSplit = -1;
					for ( int split = 1; split < Bins; split++ )
					{
						Box left, right;
						std::uint32_t leftCount = 0, rightCount = 0;
						for ( int b = 0; b < split; b++ )
						{
							if ( binCounts[b] )
								left.Grow( binBoxes[b] );
							leftCount += binCounts[b];
						}
						for ( int b = split; b < Bins; b++ )
						{
							if ( binCounts[b] )
								right.Grow( binBoxes[b] );
							rightCount += binCounts[b];
						}
						if ( !leftCount || !rightCount )
							continue;
						float cost = left.Area() * leftCount + right.Area() * rightCount;
						if ( cost < bestCost )
						{
							bestCost = cost;
							bestSplit = split;
						}
					}
					if ( bestSplit > 0 )
					{
						auto at = std::partition( order.begin() + w.begin, order.begin() + w.end,
							[&]( std::uint32_t t ) { return binOf( t ) < bestSplit; } );
						middle = (std::uint32_t)( at - order.begin() );
					}
				}
				// all in one bin, or all at one point: split by count
				if ( middle == w.begin || middle == w.end )
				{
					middle = w.begin + count / 2;
					std::nth_element( order.begin() + w.begin, order.begin() + middle, order.begin() + w.end,
						[&]( std::uint32_t a, std::uint32_t b ) { return centres[a][axis] < centres[b][axis]; } );
				}
				std::uint32_t left = (std::uint32_t)nodes.size();
				nodes.push_back( {} );
				nodes.push_back( {} );
				BuildNode &node = nodes[w.node];
				std::memcpy( node.lo, bounds.lo, sizeof( node.lo ) );
				std::memcpy( node.hi, bounds.hi, sizeof( node.hi ) );
				node.first = left;
				node.count = 0;
				work.push_back( { left, w.begin, middle } );
				work.push_back( { left + 1, middle, w.end } );
			}
			if ( n == 0 )
			{
				// one empty leaf that nothing enters
				BuildNode &node = nodes[0];
				for ( int k = 0; k < 3; k++ )
				{
					node.lo[k] = 1.0f;
					node.hi[k] = -1.0f;
				}
				node.first = 0;
				node.count = 1;
			}
			// grown by more than the float error in the boxes and in a ray's start
			for ( auto &node : nodes )
			{
				for ( int k = 0; k < 3; k++ )
				{
					if ( node.lo[k] > node.hi[k] )
						continue;
					float margin = 0.01f + 1e-6f * std::max( std::fabs( node.lo[k] ), std::fabs( node.hi[k] ) );
					node.lo[k] -= margin;
					node.hi[k] += margin;
				}
			}
			return nodes;
		}

		class VulkanTracer final : public Tracer
		{
		public:
			~VulkanTracer() override
			{
				if ( !vk_.vkDestroyInstance )
					return;
				if ( device_ )
				{
					vk_.vkDeviceWaitIdle( device_ );
					for ( auto &buffer : buffers_ )
						Free( buffer );
					Free( staging_ );
					if ( pipeline_ )
						vk_.vkDestroyPipeline( device_, pipeline_, nullptr );
					if ( directPipeline_ )
						vk_.vkDestroyPipeline( device_, directPipeline_, nullptr );
					if ( ambientPipeline_ )
						vk_.vkDestroyPipeline( device_, ambientPipeline_, nullptr );
					if ( pipelineLayout_ )
						vk_.vkDestroyPipelineLayout( device_, pipelineLayout_, nullptr );
					if ( descriptorPool_ )
						vk_.vkDestroyDescriptorPool( device_, descriptorPool_, nullptr );
					if ( setLayout_ )
						vk_.vkDestroyDescriptorSetLayout( device_, setLayout_, nullptr );
					if ( fence_ )
						vk_.vkDestroyFence( device_, fence_, nullptr );
					if ( commandPool_ )
						vk_.vkDestroyCommandPool( device_, commandPool_, nullptr );
					vk_.vkDestroyDevice( device_, nullptr );
				}
				if ( instance_ )
					vk_.vkDestroyInstance( instance_, nullptr );
				if ( library_ )
					FreeLibrary( library_ );
			}

			bool Init( std::string &why )
			{
				library_ = LoadLibraryA( "vulkan-1.dll" );
				if ( !library_ )
				{
					why = "no vulkan-1.dll";
					return false;
				}
				vk_.getInstanceProcAddr = (PFN_vkGetInstanceProcAddr)GetProcAddress( library_, "vkGetInstanceProcAddr" );
				auto createInstance = vk_.getInstanceProcAddr ? (PFN_vkCreateInstance)vk_.getInstanceProcAddr( nullptr, "vkCreateInstance" ) : nullptr;
				if ( !createInstance )
				{
					why = "vulkan-1.dll has no vkCreateInstance";
					return false;
				}
				VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
				app.pApplicationName = "vrad";
				app.apiVersion = VK_API_VERSION_1_1;
				VkInstanceCreateInfo instanceInfo{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
				instanceInfo.pApplicationInfo = &app;
				if ( createInstance( &instanceInfo, nullptr, &instance_ ) != VK_SUCCESS )
				{
					why = "vkCreateInstance failed";
					return false;
				}
#define GMX_VK_LOAD( name ) vk_.name = (PFN_##name)vk_.getInstanceProcAddr( instance_, #name );
				GMX_VK_FUNCTIONS( GMX_VK_LOAD )
#undef GMX_VK_LOAD

				std::uint32_t count = 0;
				vk_.vkEnumeratePhysicalDevices( instance_, &count, nullptr );
				std::vector<VkPhysicalDevice> devices( count );
				vk_.vkEnumeratePhysicalDevices( instance_, &count, devices.data() );
				// a discrete GPU first
				int bestScore = -1;
				for ( auto device : devices )
				{
					VkPhysicalDeviceProperties properties;
					vk_.vkGetPhysicalDeviceProperties( device, &properties );
					std::uint32_t families = 0;
					vk_.vkGetPhysicalDeviceQueueFamilyProperties( device, &families, nullptr );
					std::vector<VkQueueFamilyProperties> familyProperties( families );
					vk_.vkGetPhysicalDeviceQueueFamilyProperties( device, &families, familyProperties.data() );
					for ( std::uint32_t f = 0; f < families; f++ )
					{
						if ( !( familyProperties[f].queueFlags & VK_QUEUE_COMPUTE_BIT ) )
							continue;
						int score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2
							: properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 0;
						if ( score > bestScore )
						{
							bestScore = score;
							physical_ = device;
							family_ = f;
							name_ = properties.deviceName;
						}
						break;
					}
				}
				if ( !physical_ )
				{
					why = "no Vulkan device runs compute shaders";
					return false;
				}
				vk_.vkGetPhysicalDeviceMemoryProperties( physical_, &memory_ );
				bool local = false;
				for ( std::uint32_t h = 0; h < memory_.memoryHeapCount; h++ )
				{
					if ( ( memory_.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ) &&
						( !local || memory_.memoryHeaps[h].size > memory_.memoryHeaps[heap_].size ) )
					{
						heap_ = h;
						local = true;
					}
				}
				std::uint32_t extensionCount = 0;
				vk_.vkEnumerateDeviceExtensionProperties( physical_, nullptr, &extensionCount, nullptr );
				std::vector<VkExtensionProperties> extensions( extensionCount );
				vk_.vkEnumerateDeviceExtensionProperties( physical_, nullptr, &extensionCount, extensions.data() );
				for ( const auto &extension : extensions )
					budget_ = budget_ || !strcmp( extension.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME );
				const char *budgetName = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;

				float priority = 1.0f;
				VkDeviceQueueCreateInfo queueInfo{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
				queueInfo.queueFamilyIndex = family_;
				queueInfo.queueCount = 1;
				queueInfo.pQueuePriorities = &priority;
				VkDeviceCreateInfo deviceInfo{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
				deviceInfo.queueCreateInfoCount = 1;
				deviceInfo.pQueueCreateInfos = &queueInfo;
				if ( budget_ )
				{
					deviceInfo.enabledExtensionCount = 1;
					deviceInfo.ppEnabledExtensionNames = &budgetName;
				}
				if ( vk_.vkCreateDevice( physical_, &deviceInfo, nullptr, &device_ ) != VK_SUCCESS )
				{
					why = "vkCreateDevice failed";
					return false;
				}
				vk_.vkGetDeviceQueue( device_, family_, 0, &queue_ );

				VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
				poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
				poolInfo.queueFamilyIndex = family_;
				VkCommandBufferAllocateInfo commandInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
				commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
				commandInfo.commandBufferCount = 1;
				VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
				if ( vk_.vkCreateCommandPool( device_, &poolInfo, nullptr, &commandPool_ ) != VK_SUCCESS ||
					( commandInfo.commandPool = commandPool_, vk_.vkAllocateCommandBuffers( device_, &commandInfo, &command_ ) != VK_SUCCESS ) ||
					vk_.vkCreateFence( device_, &fenceInfo, nullptr, &fence_ ) != VK_SUCCESS )
				{
					why = "Vulkan command buffers couldn't be made";
					return false;
				}

				VkDescriptorSetLayoutBinding bindings[BindingCount];
				for ( std::uint32_t b = 0; b < BindingCount; b++ )
					bindings[b] = { b, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
				VkDescriptorSetLayoutCreateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
				setInfo.bindingCount = BindingCount;
				setInfo.pBindings = bindings;
				VkPushConstantRange pushRange{ VK_SHADER_STAGE_COMPUTE_BIT, 0, PushSize };
				VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
				layoutInfo.setLayoutCount = 1;
				layoutInfo.pushConstantRangeCount = 1;
				layoutInfo.pPushConstantRanges = &pushRange;
				VkDescriptorPoolSize poolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, BindingCount };
				VkDescriptorPoolCreateInfo descriptorPoolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
				descriptorPoolInfo.maxSets = 1;
				descriptorPoolInfo.poolSizeCount = 1;
				descriptorPoolInfo.pPoolSizes = &poolSize;
				if ( vk_.vkCreateDescriptorSetLayout( device_, &setInfo, nullptr, &setLayout_ ) != VK_SUCCESS ||
					( layoutInfo.pSetLayouts = &setLayout_, vk_.vkCreatePipelineLayout( device_, &layoutInfo, nullptr, &pipelineLayout_ ) != VK_SUCCESS ) ||
					vk_.vkCreateDescriptorPool( device_, &descriptorPoolInfo, nullptr, &descriptorPool_ ) != VK_SUCCESS )
				{
					why = "the Vulkan pipeline layout couldn't be made";
					return false;
				}
				VkDescriptorSetAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
				allocateInfo.descriptorPool = descriptorPool_;
				allocateInfo.descriptorSetCount = 1;
				allocateInfo.pSetLayouts = &setLayout_;
				if ( vk_.vkAllocateDescriptorSets( device_, &allocateInfo, &set_ ) != VK_SUCCESS )
				{
					why = "the Vulkan descriptor set couldn't be made";
					return false;
				}

				if ( !MakePipeline( GatherSpv, sizeof( GatherSpv ), pipeline_ ) )
				{
					why = "the gather shader couldn't be loaded";
					return false;
				}
				if ( !MakePipeline( DirectSpv, sizeof( DirectSpv ), directPipeline_ ) )
				{
					why = "the direct light shader couldn't be loaded";
					return false;
				}
				if ( !MakePipeline( AmbientSpv, sizeof( AmbientSpv ), ambientPipeline_ ) )
				{
					why = "the ambient light shader couldn't be loaded";
					return false;
				}
				staging_ = Make( StagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
				if ( !staging_.buffer || vk_.vkMapMemory( device_, staging_.memory, 0, StagingSize, 0, &mapped_ ) != VK_SUCCESS )
				{
					why = "the staging buffer couldn't be made";
					return false;
				}
				return true;
			}

			std::string DeviceName() const override
			{
				return name_;
			}

			void SetScene( const std::vector<Triangle> &triangles, const std::vector<LookupTriangle> &lookupTriangles,
				const std::vector<LookupSurface> &surfaces, const std::vector<LookupVertex> &vertices, const std::vector<std::uint32_t> &slots ) override
			{
				std::vector<FloatTriangle> flat( triangles.size() );
				for ( std::size_t t = 0; t < triangles.size(); t++ )
				{
					for ( int k = 0; k < 3; k++ )
					{
						flat[t].a[k] = (float)triangles[t].a[k];
						flat[t].b[k] = (float)triangles[t].b[k];
						flat[t].c[k] = (float)triangles[t].c[k];
					}
				}
				std::vector<std::uint32_t> order;
				auto nodes = BuildBvh( flat, order );
				flat.clear();
				flat.shrink_to_fit();

				std::vector<std::uint32_t> tris;
				std::vector<std::uint32_t> ids;
				tris.reserve( std::max<std::size_t>( order.size(), 1 ) * 12 );
				for ( auto t : order )
				{
					const auto &tri = triangles[t];
					std::int32_t cell[3];
					float a[3];
					Split( tri.a, cell, a );
					for ( int k = 0; k < 3; k++ )
						tris.push_back( Bits( a[k] ) );
					tris.push_back( Bits( cell[0] ) );
					for ( int k = 0; k < 3; k++ )
						tris.push_back( Bits( (float)( tri.b[k] - tri.a[k] ) ) );
					tris.push_back( Bits( cell[1] ) );
					for ( int k = 0; k < 3; k++ )
						tris.push_back( Bits( (float)( tri.c[k] - tri.a[k] ) ) );
					tris.push_back( Bits( cell[2] ) );
					ids.push_back( tri.id );
				}
				std::vector<std::uint32_t> lookupSurfaces;
				for ( const auto &surface : surfaces )
				{
					std::int32_t cell[3];
					float corner[3];
					Split( surface.corner, cell, corner );
					lookupSurfaces.insert( lookupSurfaces.end(), { surface.slotOffset, surface.width, surface.height, surface.column ? 1u : 0u,
						Bits( corner[0] ), Bits( corner[1] ), Bits( corner[2] ), Bits( surface.luxelSize ),
						Bits( cell[0] ), Bits( cell[1] ), Bits( cell[2] ), 0u,
						Bits( surface.reflectivity[0] ), Bits( surface.reflectivity[1] ), Bits( surface.reflectivity[2] ), 0u } );
				}
				std::vector<float> lookupVertices;
				for ( const auto &v : vertices )
					lookupVertices.insert( lookupVertices.end(), { v.luxel[0], v.luxel[1], 0.0f, 0.0f, v.normal[0], v.normal[1], v.normal[2], 0.0f } );
				Put( Nodes, nodes.data(), nodes.size() * sizeof( BuildNode ) );
				Put( Tris, tris.data(), tris.size() * 4 );
				Put( TriIds, ids.data(), ids.size() * 4 );
				Put( LookupTriangles, lookupTriangles.data(), lookupTriangles.size() * sizeof( LookupTriangle ) );
				Put( Surfaces, lookupSurfaces.data(), lookupSurfaces.size() * 4 );
				Put( LookupVertices, lookupVertices.data(), lookupVertices.size() * sizeof( float ) );
				Put( Slots, slots.data(), slots.size() * 4 );
				lookupCount_ = (std::uint32_t)lookupTriangles.size();
			}

			void SetSamples( std::size_t count, std::function<void( std::size_t, std::size_t, Sample * )> samplesAt ) override
			{
				sampleCount_ = count;
				samplesAt_ = std::move( samplesAt );
			}

			void SetLight( std::size_t count, const std::function<void( std::size_t, std::size_t, float * )> &lightAt ) override
			{
				Reserve( LightBuffer, count * 12 );
				const std::size_t Run = StagingSize / 12;
				std::vector<float> light;
				for ( std::size_t first = 0; first < count; first += Run )
				{
					std::size_t run = std::min( Run, count - first );
					light.resize( run * 3 );
					lightAt( first, run, light.data() );
					PutAt( LightBuffer, first * 12, light.data(), run * 12 );
				}
			}

			void Gather( const std::vector<float> &hemisphere, float nudge, float maxDistance,
				const std::function<void( std::size_t, const float * )> &gathered ) override
			{
				std::uint32_t rays = (std::uint32_t)( hemisphere.size() / 3 );
				std::vector<float> directions;
				for ( std::uint32_t r = 0; r < rays; r++ )
					directions.insert( directions.end(), { hemisphere[r * 3], hemisphere[r * 3 + 1], hemisphere[r * 3 + 2], 0.0f } );
				Put( Hemisphere, directions.data(), directions.size() * sizeof( float ) );

				// the samples go up a segment at a time, so the GPU holds a segment's worth of them and not all
				// a segment's samples and what they gather take 64 bytes each, in a quarter of what's free
				Free( buffers_[Samples] );
				Free( buffers_[Gathered] );
				bound_ = false;
				const std::size_t Segment = std::clamp<std::size_t>( (std::size_t)( Room() / 4 / 64 ), 1 << 16, 1 << 23 );
				std::size_t count = sampleCount_;
				std::vector<Sample> run;
				std::vector<std::uint32_t> blocks;
				std::vector<std::uint32_t> words;
				std::vector<float> out;
				for ( std::size_t start = 0; start < count; start += Segment )
				{
					std::size_t segment = std::min( Segment, count - start );
					run.resize( segment );
					samplesAt_( start, segment, run.data() );
					// in blocks of neighbours, the blocks in no order: each submission gets as much of the slow parts as the rest
					blocks.resize( ( segment + SampleBlock - 1 ) / SampleBlock );
					std::iota( blocks.begin(), blocks.end(), 0u );
					std::mt19937_64 random( 1 );
					std::shuffle( blocks.begin(), blocks.end(), random );
					words.clear();
					words.reserve( segment * 12 );
					for ( auto b : blocks )
					{
						for ( std::size_t i = b * SampleBlock; i < std::min( segment, ( b + 1 ) * SampleBlock ); i++ )
						{
							const Sample &sample = run[i];
							std::int32_t cell[3];
							float local[3];
							Split( sample.position, cell, local );
							words.insert( words.end(), { Bits( local[0] ), Bits( local[1] ), Bits( local[2] ), 0u, Bits( cell[0] ), Bits( cell[1] ),
								Bits( cell[2] ), 0u, Bits( sample.normal[0] ), Bits( sample.normal[1] ), Bits( sample.normal[2] ), 0u } );
						}
					}
					Put( Samples, words.data(), words.size() * 4 );
					Reserve( Gathered, segment * 16 );
					Bind();
					Dispatch( GatherRate, segment, rays, [&]( std::size_t first, std::size_t pieceCount ) {
						GatherPush push{ (std::uint32_t)first, (std::uint32_t)pieceCount, rays, lookupCount_, nudge, maxDistance };
						vk_.vkCmdBindPipeline( command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_ );
						vk_.vkCmdBindDescriptorSets( command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &set_, 0, nullptr );
						vk_.vkCmdPushConstants( command_, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( push ), &push );
						vk_.vkCmdDispatch( command_, ( push.count + 63 ) / 64, 1, 1 );
					} );
					out.resize( segment * 4 );
					Get( Gathered, out.data(), out.size() * sizeof( float ) );
					std::size_t place = 0;
					for ( auto b : blocks )
					{
						for ( std::size_t i = b * SampleBlock; i < std::min( segment, ( b + 1 ) * SampleBlock ); i++ )
							gathered( start + i, &out[place++ * 4] );
					}
				}
			}

			void SetLights( const std::vector<Light> &lights, const std::vector<float> &directions ) override
			{
				std::vector<std::uint32_t> words;
				raysPerSample_ = 0;
				for ( const auto &light : lights )
				{
					std::int32_t cell[3];
					float origin[3];
					Split( light.origin, cell, origin );
					words.insert( words.end(), { (std::uint32_t)light.type, light.directionFirst, light.directionCount, 0u,
						Bits( origin[0] ), Bits( origin[1] ), Bits( origin[2] ), Bits( light.capDistance ),
						Bits( cell[0] ), Bits( cell[1] ), Bits( cell[2] ), 0u,
						Bits( light.normal[0] ), Bits( light.normal[1] ), Bits( light.normal[2] ), Bits( light.exponent ),
						Bits( light.intensity[0] ), Bits( light.intensity[1] ), Bits( light.intensity[2] ), 0u,
						Bits( light.constantAttenuation ), Bits( light.linearAttenuation ), Bits( light.quadraticAttenuation ), Bits( light.stopdot2 ),
						Bits( light.stopdot ), Bits( light.startFade ), Bits( light.endFade ), 0u } );
					// sun and sky lights trace a ray per direction, the others one
					raysPerSample_ += light.type == LightType::Sun || light.type == LightType::SkyAmbient ? light.directionCount : 1;
				}
				Put( Lights, words.data(), words.size() * 4 );
				Put( Directions, directions.data(), directions.size() * sizeof( float ) );
				lightCount_ = (std::uint32_t)lights.size();
			}

			std::vector<float> Direct( const std::vector<DirectSample> &samples, bool softenCosine, float epsilon, float surfaceOffset ) override
			{
				std::vector<std::uint32_t> words;
				words.reserve( samples.size() * 24 );
				for ( const auto &sample : samples )
				{
					std::int32_t cell[3];
					float local[3];
					Split( sample.position, cell, local );
					words.insert( words.end(), { Bits( local[0] ), Bits( local[1] ), Bits( local[2] ), sample.maps, Bits( cell[0] ), Bits( cell[1] ),
						Bits( cell[2] ), 0u } );
					for ( int k = 0; k < 4; k++ )
						words.insert( words.end(), { Bits( sample.normals[k][0] ), Bits( sample.normals[k][1] ), Bits( sample.normals[k][2] ), 0u } );
				}
				Put( DirectSamples, words.data(), words.size() * 4 );
				Reserve( Lit, samples.size() * 64 );
				Bind();

				Dispatch( DirectRate, samples.size(), raysPerSample_, [&]( std::size_t first, std::size_t count ) {
					DirectPush push{ (std::uint32_t)first, (std::uint32_t)count, lightCount_, softenCosine ? 1u : 0u, epsilon, surfaceOffset };
					vk_.vkCmdBindPipeline( command_, VK_PIPELINE_BIND_POINT_COMPUTE, directPipeline_ );
					vk_.vkCmdBindDescriptorSets( command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &set_, 0, nullptr );
					vk_.vkCmdPushConstants( command_, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( push ), &push );
					vk_.vkCmdDispatch( command_, ( push.count + 63 ) / 64, 1, 1 );
				} );
				std::vector<float> out( samples.size() * 16 );
				Get( Lit, out.data(), out.size() * sizeof( float ) );
				std::vector<float> light( samples.size() * 12 );
				for ( std::size_t i = 0; i < samples.size() * 4; i++ )
				{
					light[i * 3] = out[i * 4];
					light[i * 3 + 1] = out[i * 4 + 1];
					light[i * 3 + 2] = out[i * 4 + 2];
				}
				return light;
			}

			std::vector<float> Ambient( const std::vector<std::array<double, 3>> &points, const std::vector<float> &directions, const float sky[3],
				float maxDistance, std::vector<char> &inside ) override
			{
				std::uint32_t rays = (std::uint32_t)( directions.size() / 3 );
				std::vector<float> ways;
				for ( std::uint32_t r = 0; r < rays; r++ )
					ways.insert( ways.end(), { directions[r * 3], directions[r * 3 + 1], directions[r * 3 + 2], 0.0f } );
				std::vector<std::uint32_t> words;
				words.reserve( points.size() * 8 );
				for ( const auto &point : points )
				{
					std::int32_t cell[3];
					float local[3];
					Split( point.data(), cell, local );
					words.insert( words.end(), { Bits( local[0] ), Bits( local[1] ), Bits( local[2] ), 0u, Bits( cell[0] ), Bits( cell[1] ), Bits( cell[2] ),
						0u } );
				}
				Put( Hemisphere, ways.data(), ways.size() * sizeof( float ) );
				Put( AmbientPoints, words.data(), words.size() * 4 );
				Reserve( Cubes, points.size() * 96 );
				Bind();

				Dispatch( AmbientRate, points.size(), rays, [&]( std::size_t first, std::size_t count ) {
					AmbientPush push{ (std::uint32_t)first, (std::uint32_t)count, rays, lookupCount_, { sky[0], sky[1], sky[2] }, maxDistance };
					vk_.vkCmdBindPipeline( command_, VK_PIPELINE_BIND_POINT_COMPUTE, ambientPipeline_ );
					vk_.vkCmdBindDescriptorSets( command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &set_, 0, nullptr );
					vk_.vkCmdPushConstants( command_, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( push ), &push );
					vk_.vkCmdDispatch( command_, ( push.count + 63 ) / 64, 1, 1 );
				} );
				std::vector<float> out( points.size() * 24 );
				Get( Cubes, out.data(), out.size() * sizeof( float ) );
				std::vector<float> cubes( points.size() * 18 );
				for ( std::size_t i = 0; i < points.size() * 6; i++ )
				{
					cubes[i * 3] = out[i * 4];
					cubes[i * 3 + 1] = out[i * 4 + 1];
					cubes[i * 3 + 2] = out[i * 4 + 2];
				}
				inside.resize( points.size() );
				for ( std::size_t i = 0; i < points.size(); i++ )
					inside[i] = out[i * 24 + 3] != 0.0f;
				return cubes;
			}

		private:
			bool MakePipeline( const unsigned char *code, std::size_t size, VkPipeline &pipeline )
			{
				VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
				moduleInfo.codeSize = size;
				moduleInfo.pCode = reinterpret_cast<const std::uint32_t *>( code );
				VkShaderModule module = VK_NULL_HANDLE;
				if ( vk_.vkCreateShaderModule( device_, &moduleInfo, nullptr, &module ) != VK_SUCCESS )
					return false;
				VkComputePipelineCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
				pipelineInfo.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
				pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
				pipelineInfo.stage.module = module;
				pipelineInfo.stage.pName = "main";
				pipelineInfo.layout = pipelineLayout_;
				VkResult made = vk_.vkCreateComputePipelines( device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline );
				vk_.vkDestroyShaderModule( device_, module, nullptr );
				return made == VK_SUCCESS;
			}

			std::uint32_t MemoryType( std::uint32_t allowed, VkMemoryPropertyFlags wanted ) const
			{
				for ( std::uint32_t i = 0; i < memory_.memoryTypeCount; i++ )
				{
					if ( ( allowed & ( 1u << i ) ) && ( memory_.memoryTypes[i].propertyFlags & wanted ) == wanted )
						return i;
				}
				return None;
			}

			// The device's memory this process can still take: the driver's budget for it less what it uses, or without
			// VK_EXT_memory_budget the heap less what this has made
			VkDeviceSize Room()
			{
				if ( budget_ )
				{
					VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
					VkPhysicalDeviceMemoryProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
					properties.pNext = &budget;
					vk_.vkGetPhysicalDeviceMemoryProperties2( physical_, &properties );
					VkDeviceSize used = budget.heapUsage[heap_], allowed = budget.heapBudget[heap_];
					return allowed > used ? allowed - used : 0;
				}
				VkDeviceSize heap = memory_.memoryHeaps[heap_].size;
				return heap > allocated_ ? heap - allocated_ : 0;
			}

			Buffer Make( VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags )
			{
				Buffer out;
				out.size = std::max<VkDeviceSize>( size, 16 );
				VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
				info.size = out.size;
				info.usage = usage;
				info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
				if ( vk_.vkCreateBuffer( device_, &info, nullptr, &out.buffer ) != VK_SUCCESS )
					throw std::runtime_error( "vkCreateBuffer failed" );
				VkMemoryRequirements requirements;
				vk_.vkGetBufferMemoryRequirements( device_, out.buffer, &requirements );
				// past what the GPU has free, Windows moves memory in and out under a dispatch, and resets the GPU when that
				// keeps it waiting
				if ( ( flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ) && requirements.size + MemorySpare > Room() )
				{
					vk_.vkDestroyBuffer( device_, out.buffer, nullptr );
					throw std::runtime_error( "the GPU has too little memory free" );
				}
				std::uint32_t type = MemoryType( requirements.memoryTypeBits, flags );
				if ( type == None && ( flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ) )
					type = MemoryType( requirements.memoryTypeBits, 0 );
				VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
				allocate.allocationSize = requirements.size;
				allocate.memoryTypeIndex = type;
				if ( type == None || vk_.vkAllocateMemory( device_, &allocate, nullptr, &out.memory ) != VK_SUCCESS )
					throw std::runtime_error( "the GPU has no memory for a buffer" );
				out.allocated = requirements.size;
				allocated_ += out.allocated;
				vk_.vkBindBufferMemory( device_, out.buffer, out.memory, 0 );
				return out;
			}

			void Free( Buffer &buffer )
			{
				if ( buffer.buffer )
					vk_.vkDestroyBuffer( device_, buffer.buffer, nullptr );
				if ( buffer.memory )
					vk_.vkFreeMemory( device_, buffer.memory, nullptr );
				allocated_ -= buffer.allocated;
				buffer = {};
			}

			// A binding's buffer, made again when it's too small
			Buffer &Reserve( Binding binding, VkDeviceSize size )
			{
				Buffer &buffer = buffers_[binding];
				if ( buffer.buffer && buffer.size >= size )
					return buffer;
				Free( buffer );
				buffer = Make( size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
				bound_ = false;
				return buffer;
			}

			void Begin()
			{
				vk_.vkResetCommandBuffer( command_, 0 );
				VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
				begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
				vk_.vkBeginCommandBuffer( command_, &begin );
				// what earlier submissions wrote
				VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
				barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
				vk_.vkCmdPipelineBarrier( command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0,
					nullptr );
			}

			void Submit()
			{
				// for the host to read
				VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
				barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
				vk_.vkCmdPipelineBarrier( command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr );
				vk_.vkEndCommandBuffer( command_ );
				VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
				submit.commandBufferCount = 1;
				submit.pCommandBuffers = &command_;
				vk_.vkResetFences( device_, 1, &fence_ );
				if ( vk_.vkQueueSubmit( queue_, 1, &submit, fence_ ) != VK_SUCCESS ||
					vk_.vkWaitForFences( device_, 1, &fence_, VK_TRUE, ~0ull ) != VK_SUCCESS )
					throw std::runtime_error( "the GPU stopped" );
			}

			// count items of rays each, recorded a piece at a time and each piece submitted, the pieces sized from the rays a
			// second the pass has traced so far to take about SubmitSeconds
			template <class Record>
			void Dispatch( int pass, std::size_t count, std::uint64_t rays, Record record )
			{
				double &raysPerSecond = raysPerSecond_[pass];
				double perItem = (double)std::max<std::uint64_t>( rays, 1 );
				for ( std::size_t first = 0; first < count; )
				{
					auto chunk = (std::size_t)std::max( 64.0, raysPerSecond * SubmitSeconds / perItem );
					chunk = std::min( chunk, count - first );
					auto start = std::chrono::steady_clock::now();
					Begin();
					record( first, chunk );
					Submit();
					double seconds = std::chrono::duration<double>( std::chrono::steady_clock::now() - start ).count();
					// up slowly, down at once
					raysPerSecond = std::min( (double)chunk * perItem / std::max( seconds, 1e-4 ), raysPerSecond * 2.0 );
					first += chunk;
				}
			}

			void Put( Binding binding, const void *data, VkDeviceSize size )
			{
				Reserve( binding, size );
				PutAt( binding, 0, data, size );
			}

			// Into a buffer made big enough already, through the staging buffer a piece at a time
			void PutAt( Binding binding, VkDeviceSize offset, const void *data, VkDeviceSize size )
			{
				Buffer &buffer = buffers_[binding];
				for ( VkDeviceSize at = 0; at < size; at += StagingSize )
				{
					VkDeviceSize piece = std::min( StagingSize, size - at );
					std::memcpy( mapped_, static_cast<const std::uint8_t *>( data ) + at, (std::size_t)piece );
					Begin();
					VkBufferCopy copy{ 0, offset + at, piece };
					vk_.vkCmdCopyBuffer( command_, staging_.buffer, buffer.buffer, 1, &copy );
					Submit();
				}
			}

			void Get( Binding binding, void *data, VkDeviceSize size )
			{
				Buffer &buffer = buffers_[binding];
				for ( VkDeviceSize at = 0; at < size; at += StagingSize )
				{
					VkDeviceSize piece = std::min( StagingSize, size - at );
					Begin();
					VkBufferCopy copy{ at, 0, piece };
					vk_.vkCmdCopyBuffer( command_, buffer.buffer, staging_.buffer, 1, &copy );
					Submit();
					std::memcpy( static_cast<std::uint8_t *>( data ) + at, mapped_, (std::size_t)piece );
				}
			}

			// The buffers into the descriptor set, once they've all been made
			void Bind()
			{
				if ( bound_ )
					return;
				VkDescriptorBufferInfo infos[BindingCount];
				VkWriteDescriptorSet writes[BindingCount];
				for ( std::uint32_t b = 0; b < BindingCount; b++ )
				{
					Buffer &buffer = Reserve( (Binding)b, 16 );
					infos[b] = { buffer.buffer, 0, VK_WHOLE_SIZE };
					writes[b] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
					writes[b].dstSet = set_;
					writes[b].dstBinding = b;
					writes[b].descriptorCount = 1;
					writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
					writes[b].pBufferInfo = &infos[b];
				}
				vk_.vkUpdateDescriptorSets( device_, BindingCount, writes, 0, nullptr );
				bound_ = true;
			}

			Vk vk_;
			HMODULE library_ = nullptr;
			VkInstance instance_ = VK_NULL_HANDLE;
			VkPhysicalDevice physical_ = VK_NULL_HANDLE;
			VkPhysicalDeviceMemoryProperties memory_{};
			/// The device local heap buffers go in, whether the driver reports its budget, and what this has taken of it
			std::uint32_t heap_ = 0;
			bool budget_ = false;
			VkDeviceSize allocated_ = 0;
			std::uint32_t family_ = 0;
			std::string name_;
			VkDevice device_ = VK_NULL_HANDLE;
			VkQueue queue_ = VK_NULL_HANDLE;
			VkCommandPool commandPool_ = VK_NULL_HANDLE;
			VkCommandBuffer command_ = VK_NULL_HANDLE;
			VkFence fence_ = VK_NULL_HANDLE;
			VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
			VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
			VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
			VkDescriptorSet set_ = VK_NULL_HANDLE;
			VkPipeline pipeline_ = VK_NULL_HANDLE;
			VkPipeline directPipeline_ = VK_NULL_HANDLE;
			VkPipeline ambientPipeline_ = VK_NULL_HANDLE;
			std::array<Buffer, BindingCount> buffers_;
			Buffer staging_;
			void *mapped_ = nullptr;
			bool bound_ = false;
			std::uint32_t lookupCount_ = 0;
			/// The bounce's samples, asked for a segment at a time as they're sent up
			std::size_t sampleCount_ = 0;
			std::function<void( std::size_t, std::size_t, Sample * )> samplesAt_;
			std::uint32_t lightCount_ = 0;
			std::uint64_t raysPerSample_ = 0;
			/// By pass: gather, direct, ambient
			enum { GatherRate, DirectRate, AmbientRate };
			double raysPerSecond_[3] = { FirstRaysPerSecond, FirstRaysPerSecond, FirstRaysPerSecond };
		};
	}

	std::unique_ptr<Tracer> Tracer::Create( std::string &why )
	{
		auto tracer = std::make_unique<VulkanTracer>();
		try
		{
			if ( !tracer->Init( why ) )
				return nullptr;
		}
		catch ( const std::exception &e )
		{
			why = e.what();
			return nullptr;
		}
		return tracer;
	}
}
