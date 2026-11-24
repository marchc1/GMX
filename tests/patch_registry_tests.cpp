#include "gmx/patching/patch_registry.h"

#include <gtest/gtest.h>

namespace
{
	class FakePatch final : public gmx::Patch
	{
	public:
		FakePatch(std::string name, std::string module, bool succeeds, int& applied)
			: name_(std::move(name)), module_(std::move(module)), succeeds_(succeeds), applied_(applied)
		{
		}

		std::string_view Name() const override { return name_; }
		std::string_view Module() const override { return module_; }

		std::expected<void, std::string> Apply(const gmx::ModuleImage&) override
		{
			++applied_;
			if (succeeds_)
				return {};
			return std::unexpected("signature not found");
		}

	private:
		std::string name_;
		std::string module_;
		bool succeeds_;
		int& applied_;
	};

	gmx::ModuleImage Image(std::string name)
	{
		return {.name = std::move(name)};
	}
}

TEST(PatchRegistry, OnlyAppliesToMatchingModule)
{
	int engine = 0;
	int server = 0;

	gmx::PatchRegistry registry;
	registry.Add(std::make_unique<FakePatch>("engine patch", "engine.dll", true, engine));
	registry.Add(std::make_unique<FakePatch>("server patch", "server.dll", true, server));

	auto report = registry.ApplyFor(Image("engine.dll"));
	EXPECT_TRUE(report.failures.empty());
	EXPECT_EQ(report.applied, (std::vector<std::string>{"engine patch"}));
	EXPECT_EQ(engine, 1);
	EXPECT_EQ(server, 0);
}

TEST(PatchRegistry, ReportsEveryFailure)
{
	int applied = 0;

	gmx::PatchRegistry registry;
	registry.Add(std::make_unique<FakePatch>("first", "engine.dll", false, applied));
	registry.Add(std::make_unique<FakePatch>("second", "engine.dll", true, applied));
	registry.Add(std::make_unique<FakePatch>("third", "engine.dll", false, applied));

	auto report = registry.ApplyFor(Image("engine.dll"));
	const auto& failures = report.failures;

	EXPECT_EQ(applied, 3);
	EXPECT_EQ(report.applied, (std::vector<std::string>{"second"}));
	ASSERT_EQ(failures.size(), 2u);
	EXPECT_EQ(failures[0].patch, "first");
	EXPECT_EQ(failures[1].patch, "third");
	EXPECT_EQ(failures[0].reason, "signature not found");
}

TEST(PatchRegistry, UnknownModuleIsIgnored)
{
	int applied = 0;

	gmx::PatchRegistry registry;
	registry.Add(std::make_unique<FakePatch>("engine patch", "engine.dll", false, applied));

	auto report = registry.ApplyFor(Image("kernel32.dll"));
	EXPECT_TRUE(report.applied.empty());
	EXPECT_TRUE(report.failures.empty());
	EXPECT_EQ(applied, 0);
}
