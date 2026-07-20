#pragma once

#include "support/temp_directory.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace elysc::test
{

class TempModuleGraph
{
  public:
    explicit TempModuleGraph(std::string_view label) : directory_{label} {}

    TempModuleGraph(const TempModuleGraph&) = delete;
    TempModuleGraph& operator=(const TempModuleGraph&) = delete;

    void write(std::string_view module_name, std::string_view source)
    {
        std::filesystem::path path = directory_.root();
        std::string component;
        for (const char character : module_name)
        {
            if (character == '.')
            {
                path /= component;
                component.clear();
            }
            else
            {
                component += character;
            }
        }
        path /= component + ".ely";

        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
            throw std::runtime_error{"failed to create module directory: " + error.message()};

        std::ofstream output{path};
        if (!output) throw std::runtime_error{"failed to open module file: " + path.string()};
        output << source;
        if (!output) throw std::runtime_error{"failed to write module file: " + path.string()};
        output.flush();
        if (!output) throw std::runtime_error{"failed to flush module file: " + path.string()};
        output.close();
        if (!output) throw std::runtime_error{"failed to close module file: " + path.string()};
    }

    [[nodiscard]] const std::filesystem::path& root() const { return directory_.root(); }

  private:
    TempDirectory directory_;
};

} // namespace elysc::test
