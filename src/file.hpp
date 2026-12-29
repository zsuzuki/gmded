#pragma once

#include "text.hpp"
#include <optional>
#include <sys/stat.h>

namespace gmd {
struct PathCompletion {
    std::vector<std::string> items;
    int selected = -1;
    void complete(std::string& path, size_t& cursor, bool backwards);
private:
    size_t start = 0, end = 0;
};

bool isDirectory(const std::string& path);

class File {
    std::string target;
    std::optional<struct stat> original;
    void check() const;
public:
    std::string name;
    explicit File(std::string path = {});
    bool exists() const { return original.has_value(); }
    bool sameTarget(const File& other) const;
    std::string read() const;
    void save(SV contents);
};
}
