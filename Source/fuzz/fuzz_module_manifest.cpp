#include "lang/module/module_registry.hpp"
#include "runtime/execution_limits.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>
#include <unistd.h>

namespace
{
class FuzzTempDirectory
{
  public:
    FuzzTempDirectory()
    {
        auto pattern = (std::filesystem::temp_directory_path() / "elysc_fuzz_manifest_XXXXXX").string();
        char* created = mkdtemp(pattern.data());
        if (created != nullptr)
        {
            root = created;
        }
    }

    ~FuzzTempDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    std::filesystem::path root;
};
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    FuzzTempDirectory temp;
    if (temp.root.empty())
    {
        return 0;
    }

    const auto manifest = temp.root / "package.lang";
    std::ofstream output{manifest};
    output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    output.close();

    auto limits = std::make_shared<elysc::ExecutionLimits>();
    limits->source_bytes = 16U * 1024U;
    limits->line_bytes = 4U * 1024U;
    std::string error;
    (void)elysc::ModuleRegistry::package_info_for_root(temp.root.string(), &error, limits);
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
