#include "gmx/shaders/shader_compiler.h"

#include <windows.h>

#include <d3dcompiler.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <thread>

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

		struct Target
		{
			std::string_view suffix;
			std::string_view profile;
			std::string_view define;
		};

		// the targets Valve's .fxc build makes, and the SHADER_MODEL_* each one defines
		constexpr Target Targets[] = {
			{"_ps30", "ps_3_0", "SHADER_MODEL_PS_3_0"},
			{"_vs30", "vs_3_0", "SHADER_MODEL_VS_3_0"},
			{"_ps20b", "ps_2_b", "SHADER_MODEL_PS_2_B"},
			{"_ps20", "ps_2_0", "SHADER_MODEL_PS_2_0"},
			{"_vs20", "vs_2_0", "SHADER_MODEL_VS_2_0"},
		};

		const Target* TargetOf(std::string_view shaderName)
		{
			for (const auto& target : Targets)
				if (EndsWith(shaderName, target.suffix))
					return &target;
			return nullptr;
		}
	}

	std::uint64_t ShaderCompiler::CompilerVersion()
	{
		if (!Compiler())
			return 0;
		auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(L"d3dcompiler_47.dll"));
		auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
		auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
		return (static_cast<std::uint64_t>(nt->FileHeader.TimeDateStamp) << 32) | nt->OptionalHeader.SizeOfImage;
	}

	ShaderCompiler::ShaderCompiler(SourceReader read, ExtraDefines extra) : read_(std::move(read)), extra_(std::move(extra)) {}

	std::expected<std::string, std::string> ShaderCompiler::SourceFile(std::string_view shaderName) const
	{
		auto file = FxcSourceFor(shaderName, read_);
		if (file.empty())
			return std::unexpected(std::format("no .fxc for {}", shaderName));
		return file;
	}

	std::expected<ShaderCompiler::Shader*, std::string> ShaderCompiler::Find(std::string_view shaderName)
	{
		if (auto it = shaders_.find(shaderName); it != shaders_.end())
			return &it->second;

		const Target* target = TargetOf(shaderName);
		if (!target)
			return std::unexpected(std::format("{}: only ps20, ps20b, ps30, vs20 and vs30 shaders compile at run time", shaderName));
		auto file = SourceFile(shaderName);
		if (!file)
			return std::unexpected(file.error());
		auto spec = ComboSpec::Parse(shaderName, *file, read_);
		if (!spec)
			return std::unexpected(spec.error());

		auto [it, added] = shaders_.emplace(std::string(shaderName), Shader{*file, std::string(target->profile), std::string(target->define), std::move(*spec)});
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
		auto extra = extra_ ? extra_(shaderName) : std::vector<std::pair<std::string, std::string>>{};
		CompiledStatic compiled;
		compiled.dynamics.resize(dynamicCount);
		std::vector<int> pending;
		for (int dynamic = 0; dynamic < dynamicCount; dynamic++)
			if (!shader.spec.Skipped(staticCombo, dynamic))
				pending.push_back(dynamic);

		// one combo per task, on every core: d3dcompiler_47 compiles in parallel
		std::atomic<std::size_t> next = 0;
		std::mutex errorMutex;
		std::string error;
		auto work = [&] {
			Includes includes(read_);
			for (std::size_t i = next++; i < pending.size(); i = next++)
			{
				int dynamic = pending[i];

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
				defines.emplace_back(shader.define, "1");
				defines.insert(defines.end(), extra.begin(), extra.end());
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
				{
					std::scoped_lock errorLock(errorMutex);
					if (error.empty())
						error = std::format("{} static {} dynamic {}: {}", shaderName, staticCombo, dynamic, message);
					continue;
				}

				auto* bytes = static_cast<const std::uint8_t*>(code->GetBufferPointer());
				compiled.dynamics[dynamic].assign(bytes, bytes + code->GetBufferSize());
				code->Release();
			}
		};

		std::size_t threads = std::min<std::size_t>(pending.size(), std::max(1u, std::thread::hardware_concurrency()));
		std::vector<std::jthread> workers;
		for (std::size_t i = 1; i < threads; i++)
			workers.emplace_back(work);
		work();
		workers.clear();

		if (!error.empty())
			return std::unexpected(error);
		return compiled;
	}
}
