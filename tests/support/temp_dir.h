#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>

namespace me {

struct TempDir {
    TempDir() {
        std::string pattern = (std::filesystem::temp_directory_path() / "me-XXXXXX").string();
        path = ::mkdtemp(pattern.data());
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] std::string file(const std::string& name) const { return path + "/" + name; }
    std::string path;
};

} // namespace me
