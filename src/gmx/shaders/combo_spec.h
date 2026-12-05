#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The STATIC, DYNAMIC and SKIP lines at the top of a Source .fxc, read the way Valve's fxc_prep.pl reads them, which
// is what decides the combos in the game's .vcs files

namespace gmx::shaders
{
	/// Reads a shader source or header by file name
	using SourceReader = std::function<std::optional<std::string>(std::string_view fileName)>;

	struct ComboVar
	{
		std::string name;
		int min = 0;
		int max = 0;

		int Count() const { return max - min + 1; }
	};

	class SkipExpression;

	class ComboSpec
	{
	public:
		/// shaderName picks the lines tagged for its version ("lightmappedgeneric_ps30" keeps [ps30] lines)
		static std::expected<ComboSpec, std::string> Parse(std::string_view shaderName, std::string_view fileName,
			const SourceReader& read);

		ComboSpec(ComboSpec&&) noexcept;
		ComboSpec& operator=(ComboSpec&&) noexcept;
		~ComboSpec();

		const std::vector<ComboVar>& Statics() const { return statics_; }
		const std::vector<ComboVar>& Dynamics() const { return dynamics_; }

		std::int64_t StaticCount() const;
		int DynamicCount() const;

		/// Value of each static, then each dynamic, for a static and a dynamic combo. The first variable steps fastest
		std::vector<int> Values(std::int64_t staticCombo, int dynamicCombo) const;

		bool Skipped(std::int64_t staticCombo, int dynamicCombo) const;

		/// Bit n set for each CENTROID: TEXCOORDn line
		int CentroidMask() const { return centroidMask_; }

	private:
		ComboSpec();

		std::vector<ComboVar> statics_;
		std::vector<ComboVar> dynamics_;
		std::unique_ptr<SkipExpression> skip_;
		int centroidMask_ = 0;
	};
}
