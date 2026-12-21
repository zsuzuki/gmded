#pragma once

#include "text.hpp"
#include <optional>
#include <sys/stat.h>

namespace gmd {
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
