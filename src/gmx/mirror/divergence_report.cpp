#include "gmx/mirror/divergence_report.h"

#include "gmx/platform/code_address.h"

#include <format>

namespace gmx::mirror
{
	namespace
	{
		std::string Describe(const DivergenceKind& kind)
		{
			if (kind.ownerClass.empty())
				return std::string(kind.field->name);
			return std::format("{} of {}", kind.field->name, kind.ownerClass);
		}
	}

	std::vector<std::string> DescribeDivergences(const DivergenceMonitor& monitor, std::size_t limit)
	{
		std::vector<std::string> lines;
		for (const auto& [kind, count] : monitor.Divergences().Ranked(limit))
			lines.push_back(std::format("{} {}", count, Describe(kind)));
		return lines;
	}

	std::vector<std::string> DescribeWriters(const DivergenceMonitor& monitor, std::size_t limit)
	{
		std::vector<std::string> lines;
		for (const auto& [site, count] : monitor.Writers().Ranked(limit))
			lines.push_back(std::format("{} {}", count, DescribeWriter(site)));
		return lines;
	}

	std::string DescribeWriter(const WriterSite& site)
	{
		auto line = std::format("{}:", Describe({site.field, site.ownerClass}));
		const char* separator = " ";
		for (auto frame : site.frames)
		{
			if (!frame)
				break;
			line += separator + platform::FormatCode(platform::DescribeCode(frame));
			separator = " <- ";
		}
		return line;
	}
}
