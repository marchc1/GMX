#include "vrad.h"
#include "gmx_stats.h"
#include <atomic>

bool g_bGmxStats = false;

namespace
{
	// counters spread over slots, a thread takes the next one when it first counts
	const int NUM_SLOTS = 64;
	struct alignas( 64 ) Slot
	{
		std::atomic<int64> m_Count[STATS_COUNTERS];
	};
	Slot s_Slots[NUM_SLOTS];
	std::atomic<int> s_NextSlot( 0 );
	thread_local int t_Slot = -1;

	struct Phase
	{
		char m_Name[48];
		double m_flSeconds;
		int64 m_Count[STATS_COUNTERS];
	};
	CUtlVector<Phase> s_Phases;
	const char *s_pRunning = NULL;
	double s_flStart = 0.0;

	int64 TakeCount( int counter )
	{
		int64 total = 0;
		for ( int i = 0; i < NUM_SLOTS; i++ )
			total += s_Slots[i].m_Count[counter].exchange( 0 );
		return total;
	}
}

void Stats_Count( StatsCounter_t counter, int64 n )
{
	if ( t_Slot < 0 )
		t_Slot = s_NextSlot.fetch_add( 1 ) % NUM_SLOTS;
	s_Slots[t_Slot].m_Count[counter].fetch_add( n, std::memory_order_relaxed );
}

void Stats_Phase( const char *pName )
{
	double now = Plat_FloatTime();
	if ( s_pRunning )
	{
		Phase &p = s_Phases[s_Phases.AddToTail()];
		V_strncpy( p.m_Name, s_pRunning, sizeof( p.m_Name ) );
		p.m_flSeconds = now - s_flStart;
		for ( int c = 0; c < STATS_COUNTERS; c++ )
			p.m_Count[c] = TakeCount( c );
	}
	else
	{
		for ( int c = 0; c < STATS_COUNTERS; c++ )
			TakeCount( c );
	}
	s_pRunning = pName;
	s_flStart = now;
}

void Stats_Print()
{
	if ( !g_bGmxStats )
		return;
	Stats_Phase( NULL );
	double total = 0.0;
	Msg( "GMXSTATS %-20s %10s %14s %14s %12s\n", "phase", "seconds", "rays", "bsp rays", "rays/s" );
	for ( int i = 0; i < s_Phases.Count(); i++ )
	{
		const Phase &p = s_Phases[i];
		total += p.m_flSeconds;
		double rate = p.m_flSeconds > 0.0 ? ( p.m_Count[STATS_RAYS] + p.m_Count[STATS_BSP_RAYS] ) / p.m_flSeconds : 0.0;
		Msg( "GMXSTATS %-20s %10.3f %14lld %14lld %12.0f\n", p.m_Name, p.m_flSeconds, p.m_Count[STATS_RAYS], p.m_Count[STATS_BSP_RAYS], rate );
	}
	Msg( "GMXSTATS %-20s %10.3f\n", "total", total );
}
