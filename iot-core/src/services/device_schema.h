#pragma once

#include <json/json.h>
#include <cctype>
#include <set>
#include <string>

namespace device_schema
{
inline bool validFields(const Json::Value &fields)
{
    if (!fields.isArray() || fields.size() > 32) return false;
    std::set<std::string> names;
    for (const auto &field : fields)
    {
        if (!field.isObject() || !field["name"].isString() || !field["type"].isString()) return false;
        const auto name = field["name"].asString();
        if (name.empty() || name.size() > 64 ||
            !(std::isalpha(static_cast<unsigned char>(name[0])) || name[0] == '_')) return false;
        for (unsigned char ch : name)
            if (!(std::isalnum(ch) || ch == '_')) return false;
        if (!names.insert(name).second) return false;
        const auto type = field["type"].asString();
        if (type != "number" && type != "string" && type != "boolean" && type != "object") return false;
        if (field.isMember("unit") && (!field["unit"].isString() || field["unit"].asString().size() > 32)) return false;
        if (field.isMember("required") && !field["required"].isBool()) return false;
    }
    return true;
}

inline std::string validate(const Json::Value &fields, const Json::Value &data)
{
    if (fields.empty()) return {};
    std::set<std::string> accepted;
    for (const auto &field : fields)
    {
        const auto name = field["name"].asString();
        accepted.insert(name);
        if (!data.isMember(name))
        {
            if (field.get("required", true).asBool()) return "required telemetry field: " + name;
            continue;
        }
        const auto &value = data[name];
        const auto type = field["type"].asString();
        if (!((type == "number" && value.isNumeric()) || (type == "string" && value.isString()) ||
              (type == "boolean" && value.isBool()) || (type == "object" && value.isObject())))
            return "invalid telemetry type for " + name + "; expected " + type;
    }
    for (const auto &name : data.getMemberNames())
        if (!accepted.count(name)) return "unknown telemetry field: " + name;
    return {};
}
}
