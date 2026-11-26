// -gmx_stats: wall time and ray counts per phase, printed at the end
#pragma once

#include "tier0/platform.h"

extern bool g_bGmxStats;

// ends the running phase and starts this one. NULL just ends it
void Stats_Phase( const char *pName );
void Stats_Print();

enum StatsCounter_t
{
	STATS_RAYS,			// rays through the ray tracer (CTraceWorld or the transfer ray stream)
	STATS_BSP_RAYS,		// BSP walks: leaf ambient, detail prop and static prop bounce surfaces
	STATS_COUNTERS
};

void Stats_Count( StatsCounter_t counter, int64 n );
