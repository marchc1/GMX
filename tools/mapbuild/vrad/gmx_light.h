// GMX maps (gmxmap.h): their world is in GMX lumps, beside a stub BSP that holds the entities. vrad lights that world
// instead of BSP faces, with the same lights and light math: the ground columns and the meshes' charts get lightmaps,
// the instances light per vertex, ambient samples light models between them, and the lights go out as world lights.
// Bounced light is gathered: rays from each luxel, the light where they land times that surface's reflectivity, a
// bounce at a time. Direct light, bounced light and the ambient samples run on the GPU when there is one
// (gpu/gmx_gpu.h). Instances are lit on the CPU as vrad lights static props. A run writes its LDR or HDR lumps into the
// map and keeps the other ones
#pragma once

// -nogpu: light on the CPU even with a Vulkan GPU
extern bool g_bGmxNoGpu;

// The world of the GMX map at pFilename, read when it is one. False for any other map
bool GmxLoadMap( const char *pFilename );

bool GmxIsMap();

// The world's surfaces and instances into the ray tracer, before its acceleration structure is built
void GmxAddRayTraceGeometry();

// Lights the world and writes the light into the map
void GmxLightAndWrite();
