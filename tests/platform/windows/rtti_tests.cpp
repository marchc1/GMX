#include "gmx/platform/module.h"
#include "gmx/platform/rtti.h"

#include <gtest/gtest.h>

class GmxRttiProbe
{
public:
	virtual ~GmxRttiProbe() = default;
	virtual int Value() const { return 1; }
};

struct GmxRttiDerivedProbe : GmxRttiProbe
{
	int Value() const override { return 2; }
};

namespace
{
	gmx::ModuleImage ThisImage()
	{
		auto image = gmx::platform::ModuleContaining(reinterpret_cast<const void*>(&ThisImage));
		EXPECT_TRUE(image);
		return image ? *image : gmx::ModuleImage{};
	}
}

TEST(Rtti, FindsAClassVTableByName)
{
	GmxRttiProbe probe;
	auto vtable = gmx::platform::FindVTable(ThisImage(), "GmxRttiProbe");
	ASSERT_TRUE(vtable) << vtable.error();
	EXPECT_EQ(*vtable, *reinterpret_cast<const std::uintptr_t* const*>(&probe));
}

TEST(Rtti, FindsStructsToo)
{
	GmxRttiDerivedProbe probe;
	auto vtable = gmx::platform::FindVTable(ThisImage(), "GmxRttiDerivedProbe");
	ASSERT_TRUE(vtable) << vtable.error();
	EXPECT_EQ(*vtable, *reinterpret_cast<const std::uintptr_t* const*>(&probe));
}

TEST(Rtti, UnknownClassFails)
{
	EXPECT_FALSE(gmx::platform::FindVTable(ThisImage(), "GmxNoSuchClass"));
}

TEST(Rtti, NamesTheMostDerivedClass)
{
	GmxRttiDerivedProbe derived;
	const GmxRttiProbe& base = derived;
	EXPECT_EQ(gmx::platform::ClassNameOf(&base), "GmxRttiDerivedProbe");
}
