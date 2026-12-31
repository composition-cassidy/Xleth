#pragma once

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

// Turns the service's values into what can cross a pipe, and back. JSON text has
// no undefined, NaN, infinity or bytes, so those travel as markers:
//
//   {"$xlethType":"undefined"}
//   {"$xlethType":"number","value":"NaN" | "Infinity" | "-Infinity"}
//   {"$xlethType":"Float32Array","at":<offset in the binary part>,"byteLength":n}
//
// Inside the service a binary value may be a raw memory address instead of bytes
// (XlethServiceJsonApi.h). An address means nothing in another process and must
// never be taken from one: neither direction lets it through.
// The JavaScript side is ui/electron-main/engineWire.js.
namespace wire
{
inline constexpr const char* kType = "$xlethType";

// Prepares `value` for json::dump() and moves its bytes to `binary`. Returns true
// when it left at least one marker, so the client knows to look for them.
inline bool pack(nlohmann::json& value, std::string& binary)
{
    if (value.is_object())
    {
        if (value.contains(kType))
        {
            const auto type = value.value(kType, std::string{});
            if (type == "undefined") return true;
            if (!value.contains("data") || !value["data"].is_binary())
                throw std::runtime_error("this result is shared memory and cannot leave the engine process");
            const auto& bytes = value["data"].get_binary();
            const auto at = binary.size();
            binary.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            value = {{kType, type}, {"at", at}, {"byteLength", bytes.size()}};
            return true;
        }
        bool marked = false;
        for (auto& item : value) marked |= pack(item, binary);
        return marked;
    }
    if (value.is_array())
    {
        bool marked = false;
        for (auto& item : value) marked |= pack(item, binary);
        return marked;
    }
    if (value.is_number_float())
    {
        const double number = value.get<double>();
        if (std::isfinite(number)) return false;
        value = {{kType, "number"},
                 {"value", std::isnan(number) ? "NaN" : number > 0 ? "Infinity" : "-Infinity"}};
        return true;
    }
    return false;
}

// The reverse, for a request from the client. Every number becomes a double, as
// the Node addon delivers them. Throws on a marker it does not know.
inline void unpack(nlohmann::json& value, const std::string& binary)
{
    if (value.is_number())
    {
        value = value.get<double>();
        return;
    }
    if (value.is_object() && value.contains(kType))
    {
        const auto type = value.at(kType).get<std::string>();
        if (type == "undefined")
        {
            value = nlohmann::json::object({{kType, type}});
            return;
        }
        if (type == "number")
        {
            const auto text = value.at("value").get<std::string>();
            constexpr double inf = std::numeric_limits<double>::infinity();
            value = text == "Infinity" ? inf : text == "-Infinity" ? -inf
                                       : std::numeric_limits<double>::quiet_NaN();
            return;
        }
        if (type != "Buffer" && type != "ArrayBuffer" && type != "Uint8Array" && type != "Float32Array")
            throw std::runtime_error("unknown value type in a request: " + type);
        const auto at = value.at("at").get<std::uint64_t>();
        const auto size = value.at("byteLength").get<std::uint64_t>();
        if (at > binary.size() || size > binary.size() - at)
            throw std::runtime_error("binary value outside its message");
        const auto* from = reinterpret_cast<const std::uint8_t*>(binary.data()) + at;
        value = {{kType, type}, {"byteLength", size},
                 {"data", nlohmann::json::binary(std::vector<std::uint8_t>(from, from + size))}};
        return;
    }
    if (value.is_structured())
        for (auto& item : value) unpack(item, binary);
}
} // namespace wire
