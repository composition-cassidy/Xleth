#pragma once

// JSON readers shared by the Envelope and LFO graphState parsers. Each mirrors
// the tolerance of its counterpart in ui/src/fxgraph/graphState.js.

#include "EnvelopeParameterModulation.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <nlohmann/json.hpp>

namespace xleth::modjson {

using envmod::EdgeSkipReason;
using envmod::MappingCurve;
using envmod::ModulationMapping;

inline bool isFinite(double v) { return std::isfinite(v); }

inline double clamp01(double v, double fallback = 0.0)
{
    if (!isFinite(v)) return fallback;
    return std::min(1.0, std::max(0.0, v));
}

inline double clampSigned(double v, double fallback)
{
    if (!isFinite(v)) return fallback;
    return std::min(1.0, std::max(-1.0, v));
}

// ms fields: finite and >= 0, else the default. Mirrors clampEnvelopeMs.
inline double clampMs(const nlohmann::json& j, const char* key, double fallback)
{
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    const double v = it->get<double>();
    return (isFinite(v) && v >= 0.0) ? v : fallback;
}

inline double clampUnitField(const nlohmann::json& j, const char* key, double fallback)
{
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    return clamp01(it->get<double>(), fallback);
}

inline double clampSignedUnitField(const nlohmann::json& j, const char* key, double fallback)
{
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    return clampSigned(it->get<double>(), fallback);
}

// A boolean field is only true for a literal JSON true (mirrors `=== true`).
inline bool isLiteralTrue(const nlohmann::json& j, const char* key)
{
    if (!j.is_object()) return false;
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}

// A boolean field is only false for a literal JSON false (mirrors `!== false`).
inline bool isNotLiteralFalse(const nlohmann::json& j, const char* key)
{
    if (!j.is_object()) return true;
    auto it = j.find(key);
    if (it == j.end() || !it->is_boolean()) return true;
    return it->get<bool>();
}

inline std::string readString(const nlohmann::json& j, const char* key)
{
    if (!j.is_object()) return {};
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

// normalizeNonEmptyString: trims, and an all-whitespace string is empty.
inline std::string readTrimmedString(const nlohmann::json& j, const char* key)
{
    std::string s = readString(j, key);
    const auto first = s.find_first_not_of(" \t\n\r\f\v");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\n\r\f\v");
    return s.substr(first, last - first + 1);
}

inline const nlohmann::json* findObject(const nlohmann::json& j, const char* key)
{
    if (!j.is_object()) return nullptr;
    auto it = j.find(key);
    if (it == j.end() || !it->is_object()) return nullptr;
    return &(*it);
}

inline const nlohmann::json* findArray(const nlohmann::json& j, const char* key)
{
    if (!j.is_object()) return nullptr;
    auto it = j.find(key);
    if (it == j.end() || !it->is_array()) return nullptr;
    return &(*it);
}

// normalizeMappingCurve — a bezier curve needs exactly 4 finite points; anything
// else falls back to linear. Endpoints are forced to (0,0)/(1,1), so only the two
// interior control points are kept.
inline void readCurve(const nlohmann::json& mappingJson, ModulationMapping& out)
{
    out.curve = MappingCurve::Linear;

    const nlohmann::json* curve = findObject(mappingJson, "curve");
    if (curve == nullptr) return;
    if (readString(*curve, "type") != "bezier") return;

    const nlohmann::json* points = findArray(*curve, "points");
    if (points == nullptr || points->size() != 4) return;

    double xs[4] = {};
    double ys[4] = {};
    for (std::size_t i = 0; i < 4; ++i) {
        const nlohmann::json& p = (*points)[i];
        if (!p.is_object()) return;
        auto xit = p.find("x");
        auto yit = p.find("y");
        if (xit == p.end() || yit == p.end()) return;
        if (!xit->is_number() || !yit->is_number()) return;
        const double x = xit->get<double>();
        const double y = yit->get<double>();
        if (!isFinite(x) || !isFinite(y)) return;
        xs[i] = std::min(1.0, std::max(0.0, x));
        ys[i] = std::min(1.0, std::max(0.0, y));
    }

    out.curve = MappingCurve::Bezier;
    out.cp1x = xs[1];
    out.cp1y = ys[1];
    out.cp2x = xs[2];
    out.cp2y = ys[2];
}

inline ModulationMapping readModulationMapping(const nlohmann::json& mappingJson)
{
    ModulationMapping out;
    out.enabled   = isNotLiteralFalse(mappingJson, "enabled");
    out.base      = clampUnitField(mappingJson, "base", 0.0);
    out.depth     = clampSignedUnitField(mappingJson, "depth", 1.0);
    out.sourceMin = clampUnitField(mappingJson, "sourceMin", 0.0);
    out.sourceMax = clampUnitField(mappingJson, "sourceMax", 1.0);
    readCurve(mappingJson, out);
    return out;
}

// resolveGraphParameterTarget, ported. Returns the skip reason, or nothing on
// success (in which case `readOnly` is filled from the matched exposed port).
struct TargetResolution {
    bool           ok       = false;
    EdgeSkipReason reason   = EdgeSkipReason::InvalidTarget;
    bool           readOnly = false;
};

inline TargetResolution resolveTarget(const nlohmann::json& graphState,
                              const std::string&    graphNodeId,
                              const std::string&    effectInstanceId,
                              const std::string&    parameterId)
{
    TargetResolution res;

    const nlohmann::json* nodes = findArray(graphState, "nodes");
    if (nodes == nullptr) {
        res.reason = EdgeSkipReason::MissingNode;
        return res;
    }

    const nlohmann::json* node = nullptr;
    for (const auto& candidate : *nodes) {
        if (!candidate.is_object()) continue;
        if (readString(candidate, "id") == graphNodeId) { node = &candidate; break; }
    }
    if (node == nullptr) {
        res.reason = EdgeSkipReason::MissingNode;
        return res;
    }

    const nlohmann::json* data = findObject(*node, "data");
    const std::string nodeEffectInstanceId =
        data != nullptr ? readTrimmedString(*data, "effectInstanceId") : std::string();
    if (nodeEffectInstanceId.empty() || nodeEffectInstanceId != effectInstanceId) {
        res.reason = EdgeSkipReason::MissingEffectInstance;
        return res;
    }

    const nlohmann::json* ports =
        data != nullptr ? findArray(*data, "exposedParameterPorts") : nullptr;
    const nlohmann::json* matched = nullptr;
    if (ports != nullptr) {
        for (const auto& port : *ports) {
            if (!port.is_object()) continue;
            if (readString(port, "parameterId") == parameterId) { matched = &port; break; }
        }
    }
    if (matched == nullptr) {
        res.reason = EdgeSkipReason::MissingExposedPort;
        return res;
    }

    // readOnly === true, or automatable === false.
    const bool readOnly = isLiteralTrue(*matched, "readOnly");
    bool automatable = true;
    if (auto it = matched->find("automatable"); it != matched->end() && it->is_boolean())
        automatable = it->get<bool>();

    res.ok       = true;
    res.readOnly = readOnly || !automatable;
    return res;
}

} // namespace xleth::modjson
