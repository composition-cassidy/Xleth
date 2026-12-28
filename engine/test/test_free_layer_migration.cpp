// test_free_layer_migration.cpp — a project saved before schema v11 still opens
// and converts to the same free layers.
//
// fixtures/free_layer_migration/<case>/project.json is the old project,
// expected.json what the converter made of it before the grid system was
// removed: the saved gridLayout, the master effects and every track's Roam.
//   snapshots: cells, half cells, gaps, layers behind and in front, three
//              snapshots, cues with and without a transition, every Landing type
//   flat:      the layout before snapshots (half-cell units, chorus + crash)
//
// Run from the repo root. `test_free_layer_migration --write` rewrites
// expected.json: only for a deliberate change to the converter.

#include "project/ProjectManager.h"
#include "model/Timeline.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json   = nlohmann::json;

static json readJson(const fs::path& p) {
    std::ifstream f(p);
    return json::parse(f);
}

// What the converter produces, out of a saved project.json.
static json convertedPart(const json& project) {
    json out;
    out["gridLayout"] = project.at("gridLayout");
    out["masterFx"]   = project.value("masterFx", json::array());
    out["tracks"]     = json::array();
    for (const json& t : project.at("tracks"))
        out["tracks"].push_back({ { "id", t.at("id") }, { "roam", t.at("roam") },
                                  { "videoHoldLastFrame", t.at("videoHoldLastFrame") } });
    // A file from before snapshots gets a random snapshot id.
    json& gl = out["gridLayout"];
    if (gl.at("snapshots").size() == 1 && gl.at("snapshots")[0].at("id") == gl.at("activeSnapshotId")
        && gl.at("activeSnapshotId") == gl.at("defaultSnapshotId"))
        gl["snapshots"][0]["id"] = gl["activeSnapshotId"] = gl["defaultSnapshotId"] = "the-snapshot";
    return out;
}

// Same shape and text; numbers to 1e-9, so another CPU's last-bit rounding passes.
static int compare(const json& got, const json& want, const std::string& at) {
    if (got.is_number() && want.is_number()) {
        const double g = got.get<double>(), w = want.get<double>();
        if (std::abs(g - w) <= 1e-9 * std::max(1.0, std::abs(w))) return 0;
    } else if (got.is_object() && want.is_object()) {
        int bad = 0;
        for (const auto& [k, v] : want.items()) {
            if (got.contains(k)) { bad += compare(got.at(k), v, at + "/" + k); continue; }
            std::cerr << "  FAIL " << at << "/" << k << " is missing\n";
            ++bad;
        }
        for (const auto& [k, v] : got.items())
            if (!want.contains(k)) { std::cerr << "  FAIL " << at << "/" << k << " is new\n"; ++bad; }
        return bad;
    } else if (got.is_array() && want.is_array() && got.size() == want.size()) {
        int bad = 0;
        for (size_t i = 0; i < want.size(); ++i)
            bad += compare(got[i], want[i], at + "/" + std::to_string(i));
        return bad;
    } else if (got == want) {
        return 0;
    }
    std::cerr << "  FAIL " << at << ": got " << got.dump() << ", want " << want.dump() << "\n";
    return 1;
}

int main(int argc, char** argv) {
    const bool     write    = argc > 1 && std::string(argv[1]) == "--write";
    const fs::path fixtures = "engine/test/fixtures/free_layer_migration";
    const fs::path temp     = fs::temp_directory_path() / "xleth_test_free_layer_migration";
    int failures = 0;

    for (const char* name : { "snapshots", "flat" }) {
        std::cout << "[" << name << "]\n";
        const fs::path dir = temp / name;
        fs::remove_all(dir);
        fs::create_directories(dir);
        fs::copy_file(fixtures / name / "project.json", dir / "project.json");

        ProjectManager pm;
        auto timeline = pm.loadProject(dir.string());
        if (!timeline || !pm.saveProject(*timeline)) {
            std::cerr << "FAILED: " << name << " does not load and save\n";
            return 1;
        }
        const json saved = readJson(dir / "project.json");
        const json got   = convertedPart(saved);
        if (write) {
            std::ofstream(fixtures / name / "expected.json", std::ios::binary) << got.dump(1) << "\n";
            continue;
        }
        failures += compare(got, readJson(fixtures / name / "expected.json"), "");
        failures += compare(saved.at("schema_version"), XLETH_PROJECT_SCHEMA_VERSION, "/schema_version");

        // A converted project is an ordinary one: opening and saving it again changes nothing.
        ProjectManager again;
        auto reopened = again.loadProject(dir.string());
        if (!reopened || !again.saveProject(*reopened)) {
            std::cerr << "FAILED: converted " << name << " does not reopen\n";
            return 1;
        }
        failures += compare(convertedPart(readJson(dir / "project.json")), got, "(reopened)");
    }

    fs::remove_all(temp);
    if (failures) {
        std::cerr << "FAILED: " << failures << " difference(s)\n";
        return 1;
    }
    std::cout << "ALL TESTS PASSED\n";
    return 0;
}
