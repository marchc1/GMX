#include "gmx/shaders/combo_spec.h"

#include <cctype>
#include <format>
#include <regex>

namespace gmx::shaders
{
	// One SKIP expression tree, with variables resolved to their index in statics then dynamics
	class SkipExpression
	{
	public:
		struct Node
		{
			enum class Kind
			{
				Number,
				Variable,
				Not,
				Binary,
			};

			Kind kind = Kind::Number;
			int value = 0;
			std::string op;
			std::unique_ptr<Node> left;
			std::unique_ptr<Node> right;
		};

		std::unique_ptr<Node> root;

		int Evaluate(const std::vector<int>& values) const { return Evaluate(*root, values); }

	private:
		static int Evaluate(const Node& node, const std::vector<int>& values)
		{
			switch (node.kind)
			{
			case Node::Kind::Number:
				return node.value;
			case Node::Kind::Variable:
				return node.value < 0 ? 0 : values[node.value];
			case Node::Kind::Not:
				return Evaluate(*node.left, values) == 0;
			case Node::Kind::Binary:
				break;
			}

			int a = Evaluate(*node.left, values);
			if (node.op == "||")
				return a != 0 || Evaluate(*node.right, values) != 0;
			if (node.op == "&&")
				return a != 0 && Evaluate(*node.right, values) != 0;
			int b = Evaluate(*node.right, values);
			if (node.op == "==")
				return a == b;
			if (node.op == "!=")
				return a != b;
			if (node.op == ">=")
				return a >= b;
			if (node.op == "<=")
				return a <= b;
			if (node.op == "<")
				return a < b;
			return a > b;
		}
	};

	namespace
	{
		std::string Lower(std::string_view text)
		{
			std::string out(text);
			for (auto& c : out)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return out;
		}

		// fxc_prep's ReadInputFile: the file with every #include "..." line replaced by that file, recursively
		std::expected<void, std::string> ReadLines(std::string_view fileName, const SourceReader& read, std::vector<std::string>& lines,
			int depth)
		{
			if (depth > 32)
				return std::unexpected(std::format("{}: includes nest too deep", fileName));
			auto text = read(fileName);
			if (!text)
				return std::unexpected(std::format("{} not found", fileName));

			static const std::regex include(R"re(#include\s+"(.*)")re", std::regex::icase);
			std::size_t start = 0;
			while (start < text->size())
			{
				auto end = text->find('\n', start);
				if (end == std::string::npos)
					end = text->size();
				std::string line = text->substr(start, end - start);
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				start = end + 1;

				std::smatch match;
				if (std::regex_search(line, match, include))
				{
					if (auto nested = ReadLines(match[1].str(), read, lines, depth + 1); !nested)
						return nested;
				}
				else
					lines.push_back(std::move(line));
			}
			return {};
		}

		std::vector<std::string> Tokens(std::string_view expression)
		{
			static const std::regex token(R"(\$\w+|defined|\d+|&&|\|\||==|!=|>=|<=|[()!<>])");
			std::vector<std::string> out;
			std::string text(expression);
			for (auto it = std::sregex_iterator(text.begin(), text.end(), token); it != std::sregex_iterator(); ++it)
				out.push_back(it->str());
			return out;
		}

		class Parser
		{
		public:
			Parser(std::vector<std::string> tokens, const std::function<int(std::string_view)>& variableIndex)
				: tokens_(std::move(tokens)), variableIndex_(variableIndex)
			{
			}

			std::expected<std::unique_ptr<SkipExpression::Node>, std::string> Parse()
			{
				auto node = Or();
				if (!error_.empty())
					return std::unexpected(error_);
				if (at_ != tokens_.size())
					return std::unexpected(std::format("unexpected '{}' in SKIP", tokens_[at_]));
				return node;
			}

		private:
			using NodePtr = std::unique_ptr<SkipExpression::Node>;

			std::string_view Peek() const { return at_ < tokens_.size() ? std::string_view(tokens_[at_]) : std::string_view(); }

			NodePtr Binary(std::string op, NodePtr left, NodePtr right)
			{
				auto node = std::make_unique<SkipExpression::Node>();
				node->kind = SkipExpression::Node::Kind::Binary;
				node->op = std::move(op);
				node->left = std::move(left);
				node->right = std::move(right);
				return node;
			}

			NodePtr Or()
			{
				auto node = And();
				while (Peek() == "||")
				{
					++at_;
					node = Binary("||", std::move(node), And());
				}
				return node;
			}

			NodePtr And()
			{
				auto node = Compare();
				while (Peek() == "&&")
				{
					++at_;
					node = Binary("&&", std::move(node), Compare());
				}
				return node;
			}

			NodePtr Compare()
			{
				auto node = Unary();
				for (auto op = Peek(); op == "==" || op == "!=" || op == ">=" || op == "<=" || op == "<" || op == ">"; op = Peek())
				{
					++at_;
					node = Binary(std::string(op), std::move(node), Unary());
				}
				return node;
			}

			NodePtr Unary()
			{
				auto node = std::make_unique<SkipExpression::Node>();
				if (at_ >= tokens_.size())
				{
					error_ = "SKIP ends early";
					return node;
				}

				std::string token = tokens_[at_++];
				if (token == "!")
				{
					node->kind = SkipExpression::Node::Kind::Not;
					node->left = Unary();
				}
				else if (token == "defined")
				{
					// defined $X: whether X is one of this shader's combo variables
					std::string name = at_ < tokens_.size() ? tokens_[at_++] : std::string();
					node->value = name.size() > 1 && variableIndex_(std::string_view(name).substr(1)) >= 0;
				}
				else if (token == "(")
				{
					node = Or();
					if (Peek() != ")")
						error_ = "SKIP is missing a ')'";
					else
						++at_;
				}
				else if (token[0] == '$')
				{
					node->kind = SkipExpression::Node::Kind::Variable;
					node->value = variableIndex_(std::string_view(token).substr(1));
				}
				else if (std::isdigit(static_cast<unsigned char>(token[0])))
					node->value = std::stoi(token);
				else
					error_ = std::format("unexpected '{}' in SKIP", token);
				return node;
			}

			std::vector<std::string> tokens_;
			const std::function<int(std::string_view)>& variableIndex_;
			std::size_t at_ = 0;
			std::string error_;
		};
	}

	std::string FxcSourceFor(std::string_view shaderName, const SourceReader& read)
	{
		std::string exact = std::string(shaderName) + ".fxc";
		if (read(exact))
			return exact;

		static const std::regex built(R"((.*)_(ps|vs)(20b|20|30)$)", std::regex::icase);
		std::string name(shaderName);
		std::smatch match;
		if (!std::regex_match(name, match, built))
			return {};
		bool pixel = Lower(match[2].str()) == "ps";
		std::string file = match[1].str() + (pixel ? "_ps2x.fxc" : "_vs20.fxc");
		if (read(file))
			return file;
		// skin_ps20b.fxc is built as skin_ps20b and skin_ps30
		std::string version = Lower(match[3].str());
		if (pixel && (version == "30" || version == "20b") && read(match[1].str() + "_ps20b.fxc"))
			return match[1].str() + "_ps20b.fxc";
		return {};
	}

	ComboSpec::ComboSpec() = default;
	ComboSpec::ComboSpec(ComboSpec&&) noexcept = default;
	ComboSpec& ComboSpec::operator=(ComboSpec&&) noexcept = default;
	ComboSpec::~ComboSpec() = default;

	std::expected<ComboSpec, std::string> ComboSpec::Parse(std::string_view shaderName, std::string_view fileName,
		const SourceReader& read)
	{
		std::vector<std::string> lines;
		if (auto loaded = ReadLines(fileName, read, lines, 0); !loaded)
			return std::unexpected(loaded.error());

		// a line tagged for another compiler version is dropped, so [ps20b] lines don't count for ps30
		std::string name = Lower(shaderName);
		std::smatch version;
		std::string psVersion, vsVersion;
		static const std::regex psName(R"(_ps(\d+\w?)$)");
		static const std::regex vsName(R"(_vs(\d+\w?)$)");
		if (std::regex_search(name, version, psName))
			psVersion = version[1].str();
		if (std::regex_search(name, version, vsName))
			vsVersion = version[1].str();

		static const std::regex psTag(R"(\[ps\d+\w?\])", std::regex::icase);
		static const std::regex vsTag(R"(\[vs\d+\w?\])", std::regex::icase);
		static const std::regex firstTag(R"(\[[^\[\]]*\])");
		static const std::regex initTag(R"(\[=([^\]]+)\])");
		static const std::regex staticLine(R"re(^\s*//\s*STATIC\s*:\s*"(.*)"\s+"(\d+)\.\.(\d+)")re");
		static const std::regex dynamicLine(R"re(^\s*//\s*DYNAMIC\s*:\s*"(.*)"\s+"(\d+)\.\.(\d+)")re");
		static const std::regex skipLine(R"(^\s*//\s*SKIP\s*:\s*(.*)$)");
		static const std::regex centroidLine(R"(^\s*//\s*CENTROID\s*:\s*TEXCOORD(\d+)\s*$)");

		ComboSpec spec;
		std::string skipText;
		for (auto& line : lines)
		{
			if (line.find("[XBOX]") != std::string::npos)
				line.clear();
			if (!psVersion.empty() && std::regex_search(line, psTag) &&
				!std::regex_search(line, std::regex("\\[ps" + psVersion + "\\]", std::regex::icase)))
				line.clear();
			if (!vsVersion.empty() && std::regex_search(line, vsTag) &&
				!std::regex_search(line, std::regex("\\[vs" + vsVersion + "\\]", std::regex::icase)))
				line.clear();
			std::smatch match;
			std::string init;
			if (std::regex_search(line, match, initTag))
				init = match[1].str();
			line = std::regex_replace(line, firstTag, "", std::regex_constants::format_first_only);

			if (std::regex_search(line, match, staticLine))
				spec.statics_.push_back({match[1].str(), std::stoi(match[2].str()), std::stoi(match[3].str()), init});
			else if (std::regex_search(line, match, dynamicLine))
				spec.dynamics_.push_back({match[1].str(), std::stoi(match[2].str()), std::stoi(match[3].str()), ""});
			else if (std::regex_search(line, match, skipLine))
				skipText += "(" + match[1].str() + ")||";
			else if (std::regex_search(line, match, centroidLine))
				spec.centroidMask_ |= 1 << std::stoi(match[1].str());
		}
		skipText += "0";

		std::function<int(std::string_view)> variableIndex = [&spec](std::string_view variable) {
			for (std::size_t i = 0; i < spec.statics_.size(); i++)
				if (spec.statics_[i].name == variable)
					return static_cast<int>(i);
			for (std::size_t i = 0; i < spec.dynamics_.size(); i++)
				if (spec.dynamics_[i].name == variable)
					return static_cast<int>(spec.statics_.size() + i);
			return -1;
		};
		auto root = Parser(Tokens(skipText), variableIndex).Parse();
		if (!root)
			return std::unexpected(std::format("{}: {}", fileName, root.error()));
		spec.skip_ = std::make_unique<SkipExpression>();
		spec.skip_->root = std::move(*root);
		return spec;
	}

	ComboSpec ComboSpec::ParseAsm(std::string_view text)
	{
		static const std::regex varLine(R"re(^\s*#\s*(STATIC|DYNAMIC)\s*:\s*"(.*)"\s+"(\d+)\.\.(\d+)")re");
		ComboSpec spec;
		std::string all(text);
		std::size_t start = 0;
		while (start < all.size())
		{
			auto end = all.find('\n', start);
			if (end == std::string::npos)
				end = all.size();
			std::string line = all.substr(start, end - start);
			start = end + 1;

			std::smatch match;
			if (!std::regex_search(line, match, varLine))
				continue;
			ComboVar var{match[2].str(), std::stoi(match[3].str()), std::stoi(match[4].str()), ""};
			(match[1].str() == "STATIC" ? spec.statics_ : spec.dynamics_).push_back(std::move(var));
		}

		auto never = std::make_unique<SkipExpression::Node>();
		spec.skip_ = std::make_unique<SkipExpression>();
		spec.skip_->root = std::move(never);
		return spec;
	}

	std::int64_t ComboSpec::StaticCount() const
	{
		std::int64_t count = 1;
		for (const auto& var : statics_)
			count *= var.Count();
		return count;
	}

	int ComboSpec::DynamicCount() const
	{
		int count = 1;
		for (const auto& var : dynamics_)
			count *= var.Count();
		return count;
	}

	std::vector<int> ComboSpec::Values(std::int64_t staticCombo, int dynamicCombo) const
	{
		std::vector<int> values;
		values.reserve(statics_.size() + dynamics_.size());
		for (const auto& var : statics_)
		{
			values.push_back(var.min + static_cast<int>(staticCombo % var.Count()));
			staticCombo /= var.Count();
		}
		for (const auto& var : dynamics_)
		{
			values.push_back(var.min + dynamicCombo % var.Count());
			dynamicCombo /= var.Count();
		}
		return values;
	}

	bool ComboSpec::Skipped(std::int64_t staticCombo, int dynamicCombo) const
	{
		return skip_->Evaluate(Values(staticCombo, dynamicCombo)) != 0;
	}
}
