#include "gmx/shaders/shader_compiler.h"

#include <windows.h>

#include <d3dcompiler.h>

#include <format>

namespace gmx::shaders
{
	namespace
	{
		using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID data, SIZE_T size, LPCSTR sourceName, const D3D_SHADER_MACRO* defines,
			ID3DInclude* include, LPCSTR entryPoint, LPCSTR target, UINT flags1, UINT flags2, ID3DBlob** code, ID3DBlob** errors);

		D3DCompileFn Compiler()
		{
			static D3DCompileFn compile = [] {
				HMODULE module = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
				return module ? reinterpret_cast<D3DCompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
			}();
			return compile;
		}

		class Includes final : public ID3DInclude
		{
		public:
			explicit Includes(const SourceReader& read) : read_(read) {}

			HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE, LPCSTR fileName, LPCVOID, LPCVOID* data, UINT* bytes) override
			{
				auto text = read_(fileName);
				if (!text)
					return E_FAIL;
				auto* copy = new std::string(std::move(*text));
				*data = copy->data();
				*bytes = static_cast<UINT>(copy->size());
				open_.push_back(copy);
				return S_OK;
			}

			HRESULT STDMETHODCALLTYPE Close(LPCVOID data) override
			{
				for (auto it = open_.begin(); it != open_.end(); ++it)
				{
					if ((*it)->data() != data)
						continue;
					delete *it;
					open_.erase(it);
					break;
				}
				return S_OK;
			}

			~Includes()
			{
				for (auto* text : open_)
					delete text;
			}

		private:
			const SourceReader& read_;
			std::vector<std::string*> open_;
		};

		bool EndsWith(std::string_view text, std::string_view end)
		{
			return text.size() >= end.size() && text.substr(text.size() - end.size()) == end;
		}

		std::string_view Profile(std::string_view shaderName)
		{
			if (EndsWith(shaderName, "_ps30"))
				return "ps_3_0";
			if (EndsWith(shaderName, "_vs30"))
				return "vs_3_0";
			return {};
		}
	}

	ShaderCompiler::ShaderCompiler(SourceReader read) : read_(std::move(read)) {}

	std::expected<std::string, std::string> ShaderCompiler::SourceFile(std::string_view shaderName) const
	{
		std::string exact = std::string(shaderName) + ".fxc";
		if (read_(exact))
			return exact;

		std::string base(shaderName.substr(0, shaderName.size() - 5));
		std::string built = EndsWith(shaderName, "_ps30") ? base + "_ps2x.fxc" : base + "_vs20.fxc";
		if (read_(built))
			return built;
		return std::unexpected(std::format("no source for {} ({} or {})", shaderName, exact, built));
	}

	std::expected<ShaderCompiler::Shader*, std::string> ShaderCompiler::Find(std::string_view shaderName)
	{
		if (auto it = shaders_.find(shaderName); it != shaders_.end())
			return &it->second;

		auto profile = Profile(shaderName);
		if (profile.empty())
			return std::unexpected(std::format("{}: only ps30 and vs30 shaders compile at run time", shaderName));
		auto file = SourceFile(shaderName);
		if (!file)
			return std::unexpected(file.error());
		auto spec = ComboSpec::Parse(shaderName, *file, read_);
		if (!spec)
			return std::unexpected(spec.error());

		auto [it, added] = shaders_.emplace(std::string(shaderName), Shader{*file, std::string(profile), std::move(*spec)});
		return &it->second;
	}

	std::expected<CompiledStatic, std::string> ShaderCompiler::CompileStatic(std::string_view shaderName, std::int64_t staticIndex)
	{
		auto compile = Compiler();
		if (!compile)
			return std::unexpected("d3dcompiler_47.dll isn't available");

		std::scoped_lock lock(mutex_);
		auto found = Find(shaderName);
		if (!found)
			return std::unexpected(found.error());
		Shader& shader = **found;

		int dynamicCount = shader.spec.DynamicCount();
		std::int64_t staticCombo = staticIndex / dynamicCount;
		if (staticIndex % dynamicCount != 0 || staticCombo < 0 || staticCombo >= shader.spec.StaticCount())
			return std::unexpected(std::format("{}: static index {} isn't a static combo", shaderName, staticIndex));

		auto source = read_(shader.file);
		if (!source)
			return std::unexpected(std::format("{} not found", shader.file));

		bool vertex = shader.profile[0] == 'v';
		CompiledStatic compiled;
		compiled.dynamics.resize(dynamicCount);
		Includes includes(read_);
		for (int dynamic = 0; dynamic < dynamicCount; dynamic++)
		{
			if (shader.spec.Skipped(staticCombo, dynamic))
				continue;

			// the defines Valve's shader compilers pass, by fxc_prep's names
			std::vector<std::pair<std::string, std::string>> defines;
			auto values = shader.spec.Values(staticCombo, dynamic);
			std::size_t at = 0;
			for (const auto& var : shader.spec.Statics())
				defines.emplace_back(var.name, std::to_string(values[at++]));
			for (const auto& var : shader.spec.Dynamics())
				defines.emplace_back(var.name, std::to_string(values[at++]));
			defines.emplace_back("SHADERCOMBO", std::to_string(staticIndex + dynamic));
			defines.emplace_back("CENTROIDMASK", std::to_string(shader.spec.CentroidMask()));
			defines.emplace_back(vertex ? "SHADER_MODEL_VS_3_0" : "SHADER_MODEL_PS_3_0", "1");
			// register( D3DVERTEXTEXTURESAMPLER0, s0 ) in Valve's vertex shaders, which d3dcompiler_47 takes as register( vs, s0 )
			if (vertex)
				defines.emplace_back("D3DVERTEXTEXTURESAMPLER0", "vs");

			std::vector<D3D_SHADER_MACRO> macros;
			for (const auto& [name, value] : defines)
				macros.push_back({name.c_str(), value.c_str()});
			macros.push_back({nullptr, nullptr});

			ID3DBlob* code = nullptr;
			ID3DBlob* errors = nullptr;
			HRESULT result = compile(source->data(), source->size(), shader.file.c_str(), macros.data(), &includes, "main",
				shader.profile.c_str(), 0, 0, &code, &errors);
			std::string message = errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : "";
			if (errors)
				errors->Release();
			if (FAILED(result) || !code)
				return std::unexpected(std::format("{} static {} dynamic {}: {}", shaderName, staticCombo, dynamic, message));

			auto* bytes = static_cast<const std::uint8_t*>(code->GetBufferPointer());
			compiled.dynamics[dynamic].assign(bytes, bytes + code->GetBufferSize());
			code->Release();
		}
		return compiled;
	}
}
