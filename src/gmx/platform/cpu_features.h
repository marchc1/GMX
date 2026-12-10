#pragma once

#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#include <immintrin.h>
#endif

namespace gmx::platform
{
	/// AVX2 + FMA, and the OS saving YMM registers.
	/// NOTE: Only include this from code built without AVX, or the check itself can crash
	inline bool CpuHasAvx2()
	{
		int leaf1[4] = {};
		int leaf7[4] = {};
#if defined(_MSC_VER)
		__cpuid(leaf1, 1);
		__cpuidex(leaf7, 7, 0);
#else
		__cpuid(1, leaf1[0], leaf1[1], leaf1[2], leaf1[3]);
		__cpuid_count(7, 0, leaf7[0], leaf7[1], leaf7[2], leaf7[3]);
#endif

		bool osxsave = leaf1[2] & (1 << 27);
		bool avx = leaf1[2] & (1 << 28);
		bool fma = leaf1[2] & (1 << 12);
		bool avx2 = leaf7[1] & (1 << 5);
		if (!osxsave || !avx || !fma || !avx2)
			return false;

#if defined(_MSC_VER)
		return (_xgetbv(0) & 0x6) == 0x6;
#else
		// _xgetbv wants the xsave target; the instruction itself is fine once OSXSAVE is set
		unsigned low = 0, high = 0;
		__asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
		return (low & 0x6) == 0x6;
#endif
	}
}
