#include "gmx/platform/rtti.h"

#include <cstring>
#include <format>
#include <span>
#include <vector>
#include <windows.h>

// MSVC x64 RTTI: vtable[-1] points at a complete object locator, which holds image-relative offsets to the
// type descriptor (and to itself). The descriptor's name is ".?AV<class>@@"

namespace gmx::platform
{
	namespace
	{
		struct CompleteObjectLocator
		{
			std::uint32_t signature;
			std::uint32_t offset;
			std::uint32_t constructorDisplacement;
			std::uint32_t typeDescriptor;
			std::uint32_t classDescriptor;
			std::uint32_t self;
		};

		constexpr std::uint32_t LocatorSignature = 1;
		constexpr std::size_t TypeDescriptorName = 16;

		template <class T>
		T Read(std::span<const std::byte> image, std::size_t offset)
		{
			T value;
			std::memcpy(&value, image.data() + offset, sizeof(T));
			return value;
		}

		std::vector<std::size_t> FindAll(std::span<const std::byte> image, std::string_view needle)
		{
			std::vector<std::size_t> found;
			std::string_view haystack(reinterpret_cast<const char*>(image.data()), image.size());
			for (auto at = haystack.find(needle); at != std::string_view::npos; at = haystack.find(needle, at + 1))
				found.push_back(at);
			return found;
		}

		std::expected<std::size_t, std::string> FindTypeDescriptor(std::span<const std::byte> image, std::string_view className)
		{
			for (const char* kind : {".?AV", ".?AU"})
			{
				auto name = std::format("{}{}@@", kind, className);
				auto found = FindAll(image, std::string_view(name.c_str(), name.size() + 1));
				if (found.size() > 1)
					return std::unexpected(std::format("{} type descriptors named {}", found.size(), name));
				if (found.size() == 1 && found.front() >= TypeDescriptorName)
					return found.front() - TypeDescriptorName;
			}
			return std::unexpected(std::format("no type descriptor for {}", className));
		}

		std::vector<std::size_t> FindLocators(std::span<const std::byte> image, std::size_t typeDescriptor, std::uint32_t offset)
		{
			std::vector<std::size_t> found;
			for (std::size_t at = 0; at + sizeof(CompleteObjectLocator) <= image.size(); at += 4)
			{
				if (Read<std::uint32_t>(image, at) != LocatorSignature)
					continue;
				auto locator = Read<CompleteObjectLocator>(image, at);
				if (locator.typeDescriptor == typeDescriptor && locator.self == at && locator.offset == offset)
					found.push_back(at);
			}
			return found;
		}

		std::vector<std::size_t> FindPointersTo(std::span<const std::byte> image, std::uintptr_t target)
		{
			std::vector<std::size_t> found;
			for (std::size_t at = 0; at + sizeof(target) <= image.size(); at += sizeof(target))
			{
				if (Read<std::uintptr_t>(image, at) == target)
					found.push_back(at);
			}
			return found;
		}

		std::span<const std::byte> ImageContaining(const void* address)
		{
			HMODULE module = nullptr;
			if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(address), &module))
				return {};

			auto base = reinterpret_cast<const std::byte*>(module);
			auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			return {base, nt->OptionalHeader.SizeOfImage};
		}

		bool Contains(std::span<const std::byte> image, std::uintptr_t address, std::size_t size)
		{
			auto begin = reinterpret_cast<std::uintptr_t>(image.data());
			return address >= begin && address + size <= begin + image.size();
		}
	}

	std::expected<const std::uintptr_t*, std::string> FindVTable(const ModuleImage& image, std::string_view className)
	{
		return FindVTable(image, className, 0);
	}

	std::expected<const std::uintptr_t*, std::string> FindVTable(const ModuleImage& image, std::string_view className,
		std::uint32_t baseOffset)
	{
		auto typeDescriptor = FindTypeDescriptor(image.image, className);
		if (!typeDescriptor)
			return std::unexpected(typeDescriptor.error());

		auto locators = FindLocators(image.image, *typeDescriptor, baseOffset);
		if (locators.size() != 1)
			return std::unexpected(std::format("{} object locators for {}, expected one", locators.size(), className));

		auto references = FindPointersTo(image.image, image.base + locators.front());
		if (references.size() != 1)
			return std::unexpected(std::format("{} vtables for {}, expected one", references.size(), className));

		return reinterpret_cast<const std::uintptr_t*>(image.base + references.front() + sizeof(std::uintptr_t));
	}

	bool DerivesFrom(const void* object, std::string_view className)
	{
		struct HierarchyDescriptor
		{
			std::uint32_t signature;
			std::uint32_t attributes;
			std::uint32_t baseCount;
			std::uint32_t bases;
		};
		struct BaseDescriptor
		{
			std::uint32_t typeDescriptor;
		};

		auto vtable = *static_cast<const std::uintptr_t* const*>(object);
		auto image = ImageContaining(vtable);
		if (!Contains(image, reinterpret_cast<std::uintptr_t>(vtable - 1), sizeof(std::uintptr_t)))
			return false;
		auto locatorAddress = vtable[-1];
		if (!Contains(image, locatorAddress, sizeof(CompleteObjectLocator)))
			return false;
		auto locator = *reinterpret_cast<const CompleteObjectLocator*>(locatorAddress);
		auto base = reinterpret_cast<std::uintptr_t>(image.data());
		if (locator.signature != LocatorSignature || !Contains(image, base + locator.classDescriptor, sizeof(HierarchyDescriptor)))
			return false;

		auto hierarchy = *reinterpret_cast<const HierarchyDescriptor*>(base + locator.classDescriptor);
		if (!Contains(image, base + hierarchy.bases, hierarchy.baseCount * sizeof(std::uint32_t)))
			return false;
		auto* bases = reinterpret_cast<const std::uint32_t*>(base + hierarchy.bases);
		for (std::uint32_t i = 0; i < hierarchy.baseCount; ++i)
		{
			if (!Contains(image, base + bases[i], sizeof(BaseDescriptor)))
				return false;
			auto typeDescriptor = reinterpret_cast<const BaseDescriptor*>(base + bases[i])->typeDescriptor;
			auto name = base + typeDescriptor + TypeDescriptorName;
			if (!Contains(image, name, 1))
				continue;
			std::string_view decorated(reinterpret_cast<const char*>(name), strnlen(reinterpret_cast<const char*>(name), 256));
			if (decorated.size() == className.size() + 6 && decorated.substr(4, className.size()) == className && decorated.ends_with("@@"))
				return true;
		}
		return false;
	}

	const void* CompleteObject(const void* object)
	{
		auto vtable = *static_cast<const std::uintptr_t* const*>(object);
		auto image = ImageContaining(vtable);
		if (!Contains(image, reinterpret_cast<std::uintptr_t>(vtable - 1), sizeof(std::uintptr_t)))
			return nullptr;
		auto locatorAddress = vtable[-1];
		if (!Contains(image, locatorAddress, sizeof(CompleteObjectLocator)))
			return nullptr;
		auto locator = *reinterpret_cast<const CompleteObjectLocator*>(locatorAddress);
		if (locator.signature != LocatorSignature)
			return nullptr;
		return static_cast<const std::byte*>(object) - locator.offset;
	}

	std::string_view ClassNameOf(const void* object)
	{
		auto vtable = *static_cast<const std::uintptr_t* const*>(object);
		auto image = ImageContaining(vtable);
		if (!Contains(image, reinterpret_cast<std::uintptr_t>(vtable - 1), sizeof(std::uintptr_t)))
			return {};

		auto locatorAddress = vtable[-1];
		if (!Contains(image, locatorAddress, sizeof(CompleteObjectLocator)))
			return {};

		auto locator = *reinterpret_cast<const CompleteObjectLocator*>(locatorAddress);
		auto base = reinterpret_cast<std::uintptr_t>(image.data());
		auto name = base + locator.typeDescriptor + TypeDescriptorName;
		if (locator.signature != LocatorSignature || !Contains(image, name, 1))
			return {};

		std::string_view decorated(reinterpret_cast<const char*>(name), strnlen(reinterpret_cast<const char*>(name), 256));
		if (decorated.starts_with(".?AV") || decorated.starts_with(".?AU"))
			decorated.remove_prefix(4);
		if (decorated.ends_with("@@"))
			decorated.remove_suffix(2);
		return decorated;
	}
}
