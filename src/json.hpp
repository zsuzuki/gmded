#pragma once

#include <json-c/json.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace gmd::json {
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

inline Json parse(const std::string& data, const std::string& service) {
    Json result(json_tokener_parse(data.c_str()), json_object_put);
    if (!result || !json_object_is_type(result.get(), json_type_object))
        throw std::runtime_error(service + " の応答を読み取れません");
    return result;
}

inline json_object* field(json_object* o, const char* name) {
    json_object* value = nullptr;
    if (o) json_object_object_get_ex(o, name, &value);
    return value;
}

inline std::string str(json_object* o, const char* name) {
    auto* v = field(o, name);
    if (!v || !json_object_is_type(v, json_type_string)) return {};
    return {json_object_get_string(v), static_cast<size_t>(json_object_get_string_len(v))};
}
}
