#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/parser/parser.hpp"
#include "runtime/execution_limits.hpp"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    auto limits = std::make_shared<elysc::ExecutionLimits>();
    limits->source_bytes = 16U * 1024U;
    limits->line_bytes = 4U * 1024U;
    limits->diagnostics = 32U;
    limits->parser_recursion = 64U;
    limits->ast_nodes = 4096U;

    std::string source{reinterpret_cast<const char*>(data), size};
    elysc::SourceManager manager{std::move(source), "<fuzz>", limits};
    elysc::DiagnosticEngine diagnostic{limits};
    elysc::Lexer lexer{manager, diagnostic};
    elysc::Parser parser{lexer, diagnostic, limits};
    (void)parser.parse_program();
    return 0;
}

#ifdef ELYSC_STANDALONE_FUZZ_DRIVER
int main(int argc, char** argv)
{
    for (int index = 1; index < argc; ++index)
    {
        std::ifstream input{argv[index], std::ios::binary};
        std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{input}, {}};
        LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
    }
    return 0;
}
#endif
