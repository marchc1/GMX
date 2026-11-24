#pragma once

#include "gmx/mirror/divergence_monitor.h"

#include <cstddef>
#include <string>
#include <vector>

namespace gmx::mirror
{
	/// "1234 m_vecAbsOrigin of CPhysicsProp", most frequent first
	std::vector<std::string> DescribeDivergences(const DivergenceMonitor& monitor, std::size_t limit);

	/// "56 m_vecAbsOrigin of CPhysicsProp: server.dll+0x... in +0x... <- ...", most frequent first
	std::vector<std::string> DescribeWriters(const DivergenceMonitor& monitor, std::size_t limit);

	std::string DescribeWriter(const WriterSite& site);
}
