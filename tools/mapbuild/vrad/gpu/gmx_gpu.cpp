#include "gmx_gpu.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "gather_spv.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstring>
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
	X( vkCmdPipelineBarrier ) X( vkDeviceWaitIdle )

		struct Vk
		{
			PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
#define GMX_VK_MEMBER( name ) PFN_##name name = nullptr;
			GMX_VK_FUNCTIONS( GMX_VK_MEMBER )
#undef GMX_VK_MEMBER
		};

		// the buffers the gather shader reads and writes, by binding
		enum Binding
		{
			Nodes,
			Tris,
			LookupTriangles,
			Surfaces,
			LookupVertices,
			Light,
			Samples,
			Hemisphere,
			Gathered,
			BindingCount,
		};

		struct Push
		{
			std::uint32_t first;
			std::uint32_t count;
			std::uint32_t rays;
			std::uint32_t lookupCount;
			float nudge;
			float maxDistance;
		};

		struct Buffer
		{
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			VkDeviceSize size = 0;
		};

		// rays a dispatch traces at most
		const std::uint64_t RaysPerDispatch = 1ull << 24;
		const VkDeviceSize StagingSize = 64ull << 20;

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

		// Binned surface area heuristic, a leaf at four triangles or fewer. An inner node's children are next to each other
		std::vector<BuildNode> BuildBvh( const std::vector<Triangle> &triangles, std::vector<std::uint32_t> &order )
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

				float priority = 1.0f;
				VkDeviceQueueCreateInfo queueInfo{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
				queueInfo.queueFamilyIndex = family_;
				queueInfo.queueCount = 1;
				queueInfo.pQueuePriorities = &priority;
				VkDeviceCreateInfo deviceInfo{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
				deviceInfo.queueCreateInfoCount = 1;
				deviceInfo.pQueueCreateInfos = &queueInfo;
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
				VkPushConstantRange pushRange{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( Push ) };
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

				VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
				moduleInfo.codeSize = sizeof( GatherSpv );
				moduleInfo.pCode = reinterpret_cast<const std::uint32_t *>( GatherSpv );
				VkShaderModule module = VK_NULL_HANDLE;
				if ( vk_.vkCreateShaderModule( device_, &moduleInfo, nullptr, &module ) != VK_SUCCESS )
				{
					why = "the gather shader couldn't be loaded";
					return false;
				}
				VkComputePipelineCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
				pipelineInfo.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
				pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
				pipelineInfo.stage.module = module;
				pipelineInfo.stage.pName = "main";
				pipelineInfo.layout = pipelineLayout_;
				VkResult made = vk_.vkCreateComputePipelines( device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline_ );
				vk_.vkDestroyShaderModule( device_, module, nullptr );
				if ( made != VK_SUCCESS )
				{
					why = "the gather pipeline couldn't be made";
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
				const std::vector<LookupSurface> &surfaces, const std::vector<LookupVertex> &vertices ) override
			{
				std::vector<std::uint32_t> order;
				auto nodes = BuildBvh( triangles, order );
				std::vector<float> tris;
				tris.reserve( std::max<std::size_t>( order.size(), 1 ) * 12 );
				for ( auto t : order )
				{
					const auto &tri = triangles[t];
					float id;
					std::memcpy( &id, &tri.id, 4 );
					tris.insert( tris.end(), { tri.a[0], tri.a[1], tri.a[2], id, tri.b[0] - tri.a[0], tri.b[1] - tri.a[1], tri.b[2] - tri.a[2], 0.0f,
						tri.c[0] - tri.a[0], tri.c[1] - tri.a[1], tri.c[2] - tri.a[2], 0.0f } );
				}
				std::vector<float> lookupVertices;
				for ( const auto &v : vertices )
					lookupVertices.insert( lookupVertices.end(), { v.luxel[0], v.luxel[1], 0.0f, 0.0f, v.normal[0], v.normal[1], v.normal[2], 0.0f } );
				Put( Nodes, nodes.data(), nodes.size() * sizeof( BuildNode ) );
				Put( Tris, tris.data(), tris.size() * sizeof( float ) );
				Put( LookupTriangles, lookupTriangles.data(), lookupTriangles.size() * sizeof( LookupTriangle ) );
				Put( Surfaces, surfaces.data(), surfaces.size() * sizeof( LookupSurface ) );
				Put( LookupVertices, lookupVertices.data(), lookupVertices.size() * sizeof( float ) );
				lookupCount_ = (std::uint32_t)lookupTriangles.size();
			}

			void SetLight( const std::vector<float> &light ) override
			{
				Put( Light, light.data(), light.size() * sizeof( float ) );
			}

			std::vector<float> Gather( const std::vector<Sample> &samples, const std::vector<float> &hemisphere, float nudge, float maxDistance ) override
			{
				std::uint32_t rays = (std::uint32_t)( hemisphere.size() / 3 );
				std::vector<float> directions;
				for ( std::uint32_t r = 0; r < rays; r++ )
					directions.insert( directions.end(), { hemisphere[r * 3], hemisphere[r * 3 + 1], hemisphere[r * 3 + 2], 0.0f } );
				std::vector<float> points;
				points.reserve( samples.size() * 8 );
				for ( const auto &s : samples )
					points.insert( points.end(), { s.position[0], s.position[1], s.position[2], 0.0f, s.normal[0], s.normal[1], s.normal[2], 0.0f } );
				Put( Hemisphere, directions.data(), directions.size() * sizeof( float ) );
				Put( Samples, points.data(), points.size() * sizeof( float ) );
				Reserve( Gathered, samples.size() * 16 );
				Bind();

				std::uint32_t chunk = (std::uint32_t)std::max<std::uint64_t>( 1024, RaysPerDispatch / std::max( rays, 1u ) );
				for ( std::uint32_t first = 0; first < samples.size(); first += chunk )
				{
					Push push{ first, (std::uint32_t)std::min<std::size_t>( chunk, samples.size() - first ), rays, lookupCount_, nudge, maxDistance };
					Begin();
					vk_.vkCmdBindPipeline( command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_ );
					vk_.vkCmdBindDescriptorSets( command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &set_, 0, nullptr );
					vk_.vkCmdPushConstants( command_, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof( push ), &push );
					vk_.vkCmdDispatch( command_, ( push.count + 63 ) / 64, 1, 1 );
					Submit();
				}
				std::vector<float> out( samples.size() * 4 );
				Get( Gathered, out.data(), out.size() * sizeof( float ) );
				std::vector<float> light( samples.size() * 3 );
				for ( std::size_t i = 0; i < samples.size(); i++ )
				{
					light[i * 3] = out[i * 4];
					light[i * 3 + 1] = out[i * 4 + 1];
					light[i * 3 + 2] = out[i * 4 + 2];
				}
				return light;
			}

		private:
			std::uint32_t MemoryType( std::uint32_t allowed, VkMemoryPropertyFlags wanted ) const
			{
				for ( std::uint32_t i = 0; i < memory_.memoryTypeCount; i++ )
				{
					if ( ( allowed & ( 1u << i ) ) && ( memory_.memoryTypes[i].propertyFlags & wanted ) == wanted )
						return i;
				}
				return None;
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
				std::uint32_t type = MemoryType( requirements.memoryTypeBits, flags );
				if ( type == None && ( flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ) )
					type = MemoryType( requirements.memoryTypeBits, 0 );
				VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
				allocate.allocationSize = requirements.size;
				allocate.memoryTypeIndex = type;
				if ( type == None || vk_.vkAllocateMemory( device_, &allocate, nullptr, &out.memory ) != VK_SUCCESS )
					throw std::runtime_error( "the GPU has no memory for a buffer" );
				vk_.vkBindBufferMemory( device_, out.buffer, out.memory, 0 );
				return out;
			}

			void Free( Buffer &buffer )
			{
				if ( buffer.buffer )
					vk_.vkDestroyBuffer( device_, buffer.buffer, nullptr );
				if ( buffer.memory )
					vk_.vkFreeMemory( device_, buffer.memory, nullptr );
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
				return buffer;
			}

			void Begin()
			{
				vk_.vkResetCommandBuffer( command_, 0 );
				VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
				begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
				vk_.vkBeginCommandBuffer( command_, &begin );
			}

			void Submit()
			{
				vk_.vkEndCommandBuffer( command_ );
				VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
				submit.commandBufferCount = 1;
				submit.pCommandBuffers = &command_;
				vk_.vkResetFences( device_, 1, &fence_ );
				if ( vk_.vkQueueSubmit( queue_, 1, &submit, fence_ ) != VK_SUCCESS ||
					vk_.vkWaitForFences( device_, 1, &fence_, VK_TRUE, ~0ull ) != VK_SUCCESS )
					throw std::runtime_error( "the GPU stopped" );
			}

			// Through the staging buffer, a piece at a time
			void Put( Binding binding, const void *data, VkDeviceSize size )
			{
				Buffer &buffer = Reserve( binding, size );
				for ( VkDeviceSize at = 0; at < size; at += StagingSize )
				{
					VkDeviceSize piece = std::min( StagingSize, size - at );
					std::memcpy( mapped_, static_cast<const std::uint8_t *>( data ) + at, (std::size_t)piece );
					Begin();
					VkBufferCopy copy{ 0, at, piece };
					vk_.vkCmdCopyBuffer( command_, staging_.buffer, buffer.buffer, 1, &copy );
					Submit();
				}
				bound_ = false;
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
			std::array<Buffer, BindingCount> buffers_;
			Buffer staging_;
			void *mapped_ = nullptr;
			bool bound_ = false;
			std::uint32_t lookupCount_ = 0;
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
