// --name=value command lines, for the tools.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace me {

class Args {
public:
    Args(int argc, char** argv) : argc_(argc), argv_(argv) {}
    [[nodiscard]] std::string text(std::string_view name, std::string fallback) const {
        const char* v = find(name);
        return v != nullptr ? v : std::move(fallback);
    }
    [[nodiscard]] std::uint64_t number(std::string_view name, std::uint64_t fallback) const {
        const char* v = find(name);
        return v != nullptr ? std::strtoull(v, nullptr, 10) : fallback;
    }
    [[nodiscard]] bool flag(std::string_view name) const {
        for (int i = 1; i < argc_; ++i)
            if (name == argv_[i]) return true;
        return false;
    }
    // First argument that is not an option.
    [[nodiscard]] std::string positional() const {
        for (int i = 1; i < argc_; ++i)
            if (argv_[i][0] != '-') return argv_[i];
        return {};
    }

private:
    [[nodiscard]] const char* find(std::string_view name) const {
        for (int i = 1; i < argc_; ++i) {
            const std::string_view arg = argv_[i];
            if (arg.starts_with(name) && arg.size() > name.size() && arg[name.size()] == '=')
                return argv_[i] + name.size() + 1;
        }
        return nullptr;
    }
    int argc_;
    char** argv_;
};

} // namespace me
