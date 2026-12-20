#include "audio/EffectChainManager.h"
#include "audio/AudioGraph.h"
#include "audio/PluginRegistry.h"
#include "audio/XlethFilterEffect.h"

#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// ─── Lifecycle ──────────────────────────────────────────────────────────────

EffectChainManager::EffectChainManager()
    : graph_(std::make_unique<AudioGraph>())
{}

void EffectChainManager::setPluginRegistry(PluginRegistry* registry)
{
    graph_->setPluginRegistry(registry);
}

EffectChainManager::~EffectChainManager() { destroy(); }

void EffectChainManager::init(double sampleRate, int blockSize)
{
    graph_->init(sampleRate, blockSize);
}

void EffectChainManager::destroy()
{
    graph_->destroy();
}

bool EffectChainManager::isInitialized() const
{
    return graph_->isInitialized();
}

void EffectChainManager::reprepare(double sampleRate, int blockSize)
{
    graph_->reprepare(sampleRate, blockSize);
}

void EffectChainManager::setNonRealtime(bool nr)
{
    graph_->setNonRealtime(nr);
}

// ─── Chain mutations ────────────────────────────────────────────────────────

int EffectChainManager::addEffect(const std::string& pluginId, int position)
{
    return graph_->addEffect(pluginId, position);
}

bool EffectChainManager::removeEffect(int nodeId)
{
    return graph_->removeEffect(nodeId);
}

bool EffectChainManager::moveEffect(int nodeId, int newPosition)
{
    return graph_->moveEffect(nodeId, newPosition);
}

bool EffectChainManager::setBypass(int nodeId, bool bypassed)
{
    return graph_->setBypass(nodeId, bypassed);
}

nlohmann::json EffectChainManager::captureEffect(int nodeId) const
{
    return graph_->captureEffect(nodeId);
}

int EffectChainManager::insertEffect(const nlohmann::json& captured)
{
    return graph_->insertEffect(captured);
}

std::string EffectChainManager::getEffectName(int nodeId) const
{
    return graph_->getEffectName(nodeId);
}

bool EffectChainManager::getEffectState(int nodeId, juce::MemoryBlock& out) const
{
    return graph_->getEffectState(nodeId, out);
}

bool EffectChainManager::restoreEffectState(int nodeId, const juce::MemoryBlock& state)
{
    return graph_->restoreEffectState(nodeId, state);
}

// ─── Query ──────────────────────────────────────────────────────────────────

int EffectChainManager::getEffectCount() const
{
    return graph_->getEffectCount();
}

nlohmann::json EffectChainManager::applyChainPreset(const nlohmann::json& effects, bool replace)
{
    nlohmann::json skipped = nlohmann::json::array();
    int added = 0;

    if (!effects.is_array())
        return { { "ok", false }, { "reason", "effects must be an array" },
                 { "added", 0 }, { "skipped", skipped } };

    if (replace)
    {
        // Collect first, then remove: getChainState() is a snapshot, so mutating
        // the graph while iterating its live node table would be undefined.
        const nlohmann::json current = graph_->getChainState();
        std::vector<int> nodeIds;
        if (current.is_array())
            for (const auto& slot : current)
                if (slot.is_object() && slot.contains("nodeId"))
                    nodeIds.push_back(slot["nodeId"].get<int>());
        for (int nodeId : nodeIds)
            graph_->removeEffect(nodeId);
    }

    for (const auto& entry : effects)
    {
        if (!entry.is_object()) continue;
        const std::string pluginId = entry.value("pluginId", std::string{});
        if (pluginId.empty()) continue;

        if (getEffectCount() >= kMaxEffects)
        {
            skipped.push_back(pluginId);
            continue;
        }

        // Always append: the preset array IS the order, so each entry goes on the
        // end of whatever is there (the target's own effects when appending, or
        // the entries already restored when replacing).
        const int nodeId = graph_->addEffect(pluginId, getEffectCount());
        if (nodeId < 0)
        {
            // Almost always a VST3 that is not installed on this machine.
            skipped.push_back(pluginId);
            continue;
        }
        ++added;

        // Parameter state before bypass: setStateInformation on a stock effect
        // restores its whole APVTS, which INCLUDES that effect's own bypass
        // parameter, so applying the saved bypass afterwards is what makes the
        // explicit flag authoritative.
        const std::string state = entry.value("state", std::string{});
        if (!state.empty())
        {
            juce::MemoryOutputStream decoded;
            if (juce::Base64::convertFromBase64(decoded, juce::String(state))
                && decoded.getDataSize() > 0)
            {
                graph_->setEffectStateInformation(nodeId, decoded.getData(),
                                                  static_cast<int>(decoded.getDataSize()));
            }
        }

        graph_->setBypass(nodeId, entry.value("bypassed", false));
    }

    return { { "ok", true }, { "added", added }, { "skipped", skipped } };
}

nlohmann::json EffectChainManager::getChainState() const
{
    return graph_->getChainState();
}

int EffectChainManager::countActiveResonanceSuppressorHighQualityInstances() const
{
    return graph_ ? graph_->countActiveResonanceSuppressorHighQualityInstances() : 0;
}

// ─── Graph-mode APIs ────────────────────────────────────────────────────────

bool EffectChainManager::addConnection(int sourceNodeId, int destNodeId)
{
    return graph_->addConnection(sourceNodeId, destNodeId);
}

bool EffectChainManager::removeConnection(int sourceNodeId, int destNodeId)
{
    return graph_->removeConnection(sourceNodeId, destNodeId);
}

bool EffectChainManager::setWireGain(int sourceNodeId, int destNodeId, float gain)
{
    return graph_->setWireGain(sourceNodeId, destNodeId, gain);
}

bool EffectChainManager::setWireMute(int sourceNodeId, int destNodeId, bool muted)
{
    return graph_->setWireMute(sourceNodeId, destNodeId, muted);
}

void EffectChainManager::setNodePosition(int nodeId, float x, float y)
{
    graph_->setNodePosition(nodeId, x, y);
}

nlohmann::json EffectChainManager::getGraphTopology() const
{
    return graph_->getGraphTopology();
}

bool EffectChainManager::isGraphLinear() const
{
    return graph_->isGraphLinear();
}

// ─── Graph-owned effect instance lifecycle (FXG.3-b) ──────────────────────────
//
// Uses the low-level AudioGraph addNode/removeNode (NOT addEffect/removeEffect)
// so graph-owned nodes never touch the linear chain ordering. Nodes are created
// disconnected; graphState edges are not synced into the engine until FXG.3-c.

int EffectChainManager::addGraphNode(const std::string& effectInstanceId,
                                     const std::string& pluginId)
{
    if (!graph_ || effectInstanceId.empty()) return -1;

    // Reject placeholder / data-only instantiation cleanly. The renderer also
    // gates this, but defend the engine boundary too. (createEffect would fail
    // for "placeholder" anyway; rejecting here avoids an empty-name registry
    // lookup and keeps the contract explicit.)
    if (pluginId.empty() || pluginId == "placeholder") return -1;

    // Idempotent: a known effectInstanceId keeps its existing engine node.
    auto existing = graphNodeIds_.find(effectInstanceId);
    if (existing != graphNodeIds_.end()) return existing->second;

    const int nodeId = graph_->addNode(pluginId);
    if (nodeId < 0) return -1;

    // Make the node's own stable identity match the renderer-supplied id so the
    // AudioGraph node metadata, the persisted chain JSON, and graphNode_ map all
    // agree on a single effectInstanceId for graph-owned nodes.
    graph_->setNodeEffectInstanceId(nodeId, effectInstanceId);
    graphNodeIds_[effectInstanceId] = nodeId;
    return nodeId;
}

bool EffectChainManager::removeGraphNode(const std::string& effectInstanceId)
{
    if (!graph_) return false;
    auto it = graphNodeIds_.find(effectInstanceId);
    if (it == graphNodeIds_.end()) return false;

    const bool ok = graph_->removeNode(it->second);
    graphNodeIds_.erase(it);
    return ok;
}

int EffectChainManager::getGraphNodeEngineId(const std::string& effectInstanceId) const
{
    auto it = graphNodeIds_.find(effectInstanceId);
    return it == graphNodeIds_.end() ? -1 : it->second;
}

bool EffectChainManager::hasGraphNode(const std::string& effectInstanceId) const
{
    return graphNodeIds_.count(effectInstanceId) > 0;
}

int EffectChainManager::getNodeIdForEffectInstance(const std::string& effectInstanceId) const
{
    if (effectInstanceId.empty()) return -1;
    // Graph-owned instances take precedence (their runtime map is authoritative).
    auto it = graphNodeIds_.find(effectInstanceId);
    if (it != graphNodeIds_.end()) return it->second;
    // Chain-mode instances live in the AudioGraph node metadata.
    return graph_ ? graph_->getNodeIdForEffectInstance(effectInstanceId) : -1;
}

std::string EffectChainManager::getEffectInstanceIdForNode(int nodeId) const
{
    return graph_ ? graph_->getEffectInstanceIdForNode(nodeId) : std::string{};
}

nlohmann::json EffectChainManager::syncGraphTopology(const nlohmann::json& topology)
{
    struct RuntimeNode
    {
        std::string id;
        std::string type;
        std::string effectInstanceId;
        std::string pluginId;
        bool missing = false;
    };

    auto baseResult = [] {
        return nlohmann::json{
            {"ok", false},
            {"phase", "FXG.3-d"},
            {"mode", "none"},
            {"pathEffectCount", 0},
            {"appliedConnectionCount", 0},
            {"fallbackApplied", false},
        };
    };

    // Fail-closed: clear ALL connections so neither stale chain nor stale graph
    // routing can remain audible. With no connections, Track Output has no
    // inputs and the track is silent.
    auto fail = [&](const std::string& reason) {
        nlohmann::json result = baseResult();
        result["reason"] = reason;
        result["fallback"] = "silence";
        const bool fallbackApplied = graph_ ? graph_->clearConnectionsToSilence() : false;
        result["fallbackApplied"] = fallbackApplied;
        return result;
    };

    if (!graph_) return fail("engine_unavailable");
    if (!topology.is_object()) return fail("invalid_topology");
    if (!topology.contains("nodes") || !topology["nodes"].is_array())
        return fail("invalid_nodes");
    if (!topology.contains("edges") || !topology["edges"].is_array())
        return fail("invalid_edges");

    // ── Parse nodes ──────────────────────────────────────────────────────
    std::unordered_map<std::string, RuntimeNode> nodes;
    std::string trackInputId;
    std::string trackOutputId;
    int trackInputCount = 0;
    int trackOutputCount = 0;

    for (const auto& nodeJson : topology["nodes"])
    {
        if (!nodeJson.is_object()) return fail("invalid_node");

        const std::string nodeId =
            nodeJson.contains("nodeId") && nodeJson["nodeId"].is_string()
                ? nodeJson["nodeId"].get<std::string>()
                : std::string{};
        const std::string type =
            nodeJson.contains("type") && nodeJson["type"].is_string()
                ? nodeJson["type"].get<std::string>()
                : std::string{};

        if (nodeId.empty() || type.empty()) return fail("invalid_node");
        if (nodes.count(nodeId) > 0) return fail("duplicate_node_id");

        RuntimeNode node;
        node.id = nodeId;
        node.type = type;
        node.effectInstanceId =
            nodeJson.contains("effectInstanceId") && nodeJson["effectInstanceId"].is_string()
                ? nodeJson["effectInstanceId"].get<std::string>()
                : std::string{};
        node.pluginId =
            nodeJson.contains("pluginId") && nodeJson["pluginId"].is_string()
                ? nodeJson["pluginId"].get<std::string>()
                : std::string{};
        node.missing = nodeJson.value("missing", false);

        if (type == "trackInput")
        {
            ++trackInputCount;
            trackInputId = nodeId;
        }
        else if (type == "trackOutput")
        {
            ++trackOutputCount;
            trackOutputId = nodeId;
        }

        nodes.emplace(nodeId, std::move(node));
    }

    if (trackInputCount != 1 || trackOutputCount != 1)
        return fail("invalid_track_io_multiplicity");

    // ── Parse audio edges (deduped) into adjacency ───────────────────────
    std::unordered_map<std::string, std::vector<std::string>> outgoing;
    std::unordered_map<std::string, std::vector<std::string>> incoming;
    for (const auto& [nodeId, node] : nodes)
    {
        outgoing[nodeId];
        incoming[nodeId];
    }
    std::unordered_set<std::string> seenEdges;
    std::vector<std::pair<std::string, std::string>> audioEdges;

    for (const auto& edgeJson : topology["edges"])
    {
        if (!edgeJson.is_object()) return fail("invalid_edge");

        const std::string edgeType =
            edgeJson.contains("type") && edgeJson["type"].is_string()
                ? edgeJson["type"].get<std::string>()
                : std::string{};
        if (edgeType != "audio") continue;

        const std::string sourceNodeId =
            edgeJson.contains("sourceNodeId") && edgeJson["sourceNodeId"].is_string()
                ? edgeJson["sourceNodeId"].get<std::string>()
                : std::string{};
        const std::string targetNodeId =
            edgeJson.contains("targetNodeId") && edgeJson["targetNodeId"].is_string()
                ? edgeJson["targetNodeId"].get<std::string>()
                : std::string{};

        if (sourceNodeId.empty() || targetNodeId.empty()) return fail("invalid_edge");
        if (nodes.count(sourceNodeId) == 0 || nodes.count(targetNodeId) == 0)
            return fail("invalid_edge_reference");
        if (sourceNodeId == targetNodeId) return fail("cycle_detected");

        const std::string key = sourceNodeId + "\x1f" + targetNodeId;
        if (!seenEdges.insert(key).second) continue;   // dedupe repeated cables

        outgoing[sourceNodeId].push_back(targetNodeId);
        incoming[targetNodeId].push_back(sourceNodeId);
        audioEdges.emplace_back(sourceNodeId, targetNodeId);
    }

    // ── Reject cycles (DFS white/gray/black over the directed audio graph) ─
    {
        std::unordered_map<std::string, int> color;   // 0 white, 1 gray, 2 black
        std::function<bool(const std::string&)> dfs = [&](const std::string& u) -> bool {
            color[u] = 1;
            for (const auto& v : outgoing[u])
            {
                const int c = color[v];
                if (c == 1) return true;                  // back-edge → cycle
                if (c == 0 && dfs(v)) return true;
            }
            color[u] = 2;
            return false;
        };
        for (const auto& [nodeId, node] : nodes)
            if (color[nodeId] == 0 && dfs(nodeId))
                return fail("cycle_detected");
    }

    // ── Active set = nodes on a path Track Input → Track Output ───────────
    auto bfs = [](const std::string& start,
                  const std::unordered_map<std::string, std::vector<std::string>>& adj) {
        std::unordered_set<std::string> seen;
        std::vector<std::string> stack{start};
        seen.insert(start);
        while (!stack.empty())
        {
            const std::string cur = stack.back();
            stack.pop_back();
            auto it = adj.find(cur);
            if (it == adj.end()) continue;
            for (const auto& nxt : it->second)
                if (seen.insert(nxt).second) stack.push_back(nxt);
        }
        return seen;
    };
    const auto reachableFromInput = bfs(trackInputId, outgoing);
    const auto canReachOutput     = bfs(trackOutputId, incoming);

    std::unordered_set<std::string> active;
    for (const auto& [nodeId, node] : nodes)
        if (reachableFromInput.count(nodeId) && canReachOutput.count(nodeId))
            active.insert(nodeId);

    // No complete Input → Output path: intentional silence (valid graph state).
    if (active.count(trackInputId) == 0 || active.count(trackOutputId) == 0)
    {
        graph_->clearConnectionsToSilence();
        nlohmann::json result = baseResult();
        result["ok"] = true;
        result["mode"] = "disconnected";
        result["reason"] = "graph_output_disconnected";
        return result;
    }

    // ── Validate active nodes + resolve effect mappings ──────────────────
    std::unordered_map<std::string, int> graphIdToEngineId;
    graphIdToEngineId[trackInputId]  = graph_->getInputNodeId();
    graphIdToEngineId[trackOutputId] = graph_->getOutputNodeId();
    nlohmann::json activeEffectInstanceIds = nlohmann::json::array();
    int effectCount = 0;

    for (const auto& graphNodeId : active)
    {
        const auto& node = nodes.at(graphNodeId);
        if (node.type == "trackInput" || node.type == "trackOutput") continue;
        if (node.type != "effect") return fail("unsupported_node_type");

        if (node.pluginId.empty() || node.pluginId == "placeholder" || node.missing)
            return fail("effect_not_active");
        if (node.effectInstanceId.empty()) return fail("missing_effect_instance_id");

        auto mapped = graphNodeIds_.find(node.effectInstanceId);
        if (mapped == graphNodeIds_.end() || mapped->second < 0)
            return fail("missing_effect_mapping");

        graphIdToEngineId[graphNodeId] = mapped->second;
        activeEffectInstanceIds.push_back(node.effectInstanceId);
        ++effectCount;
    }

    // ── Build engine edges (active subgraph only) + detect parallelism ────
    std::vector<std::pair<int, int>> engineEdges;
    std::unordered_map<std::string, int> activeOutDeg;
    std::unordered_map<std::string, int> activeInDeg;
    for (const auto& [src, dst] : audioEdges)
    {
        if (active.count(src) == 0 || active.count(dst) == 0) continue;
        engineEdges.emplace_back(graphIdToEngineId.at(src), graphIdToEngineId.at(dst));
        ++activeOutDeg[src];
        ++activeInDeg[dst];
    }

    bool parallel = false;
    for (const auto& [id, deg] : activeOutDeg) if (deg > 1) parallel = true;
    for (const auto& [id, deg] : activeInDeg)  if (deg > 1) parallel = true;

    if (!graph_->replaceConnectionsWithGraph(engineEdges))
        return fail("apply_failed");

    // ── Ordered effect list for the linear/passthrough case ──────────────
    nlohmann::json pathEffectInstanceIds = nlohmann::json::array();
    if (!parallel)
    {
        std::string cursor = trackInputId;
        std::unordered_set<std::string> walked{cursor};
        while (cursor != trackOutputId)
        {
            const std::string* nextActive = nullptr;
            for (const auto& nxt : outgoing[cursor])
                if (active.count(nxt)) { nextActive = &nxt; break; }
            if (!nextActive) break;
            cursor = *nextActive;
            if (!walked.insert(cursor).second) break;
            const auto& node = nodes.at(cursor);
            if (node.type == "effect") pathEffectInstanceIds.push_back(node.effectInstanceId);
        }
    }

    nlohmann::json result = baseResult();
    result["ok"] = true;
    result["mode"] = (effectCount == 0) ? "passthrough" : (parallel ? "parallel" : "linear");
    result["reason"] = parallel ? "parallel_graph_routing_active" : "graph_routing_active";
    result["pathEffectCount"] = effectCount;
    result["appliedConnectionCount"] = static_cast<int>(engineEdges.size());
    result["activeEffectInstanceIds"] = activeEffectInstanceIds;
    if (!parallel) result["pathEffectInstanceIds"] = pathEffectInstanceIds;
    return result;
}

nlohmann::json EffectChainManager::syncLinearGraphTopology(const nlohmann::json& topology)
{
    return syncGraphTopology(topology);
}

nlohmann::json EffectChainManager::adoptGraphNodes(const nlohmann::json& mapping)
{
    nlohmann::json result = {
        {"ok", true},
        {"adopted", nlohmann::json::object()},
        {"skipped", nlohmann::json::array()},
    };

    if (!graph_)
    {
        result["ok"] = false;
        result["reason"] = "engine_unavailable";
        return result;
    }
    if (!mapping.is_array())
    {
        result["ok"] = false;
        result["reason"] = "invalid_mapping";
        return result;
    }

    for (const auto& entry : mapping)
    {
        if (!entry.is_object())
        {
            result["skipped"].push_back({{"reason", "invalid_entry"}});
            continue;
        }

        const std::string effectInstanceId =
            entry.contains("effectInstanceId") && entry["effectInstanceId"].is_string()
                ? entry["effectInstanceId"].get<std::string>()
                : std::string{};
        // NOTE: accept any JSON number, not just is_number_integer(). The bridge's
        // napiToJson stores every JS number as a double, so a renderer-sent
        // engineNodeId arrives as 3.0 (number_float), which is_number_integer()
        // would reject — silently skipping every adoption.
        const int engineNodeId =
            entry.contains("engineNodeId") && entry["engineNodeId"].is_number()
                ? static_cast<int>(entry["engineNodeId"].get<double>())
                : -1;

        if (effectInstanceId.empty() || engineNodeId < 0)
        {
            result["skipped"].push_back({{"reason", "invalid_entry"},
                                         {"effectInstanceId", effectInstanceId}});
            continue;
        }
        if (!graph_->hasNode(engineNodeId))
        {
            result["skipped"].push_back({{"reason", "unknown_engine_node"},
                                         {"effectInstanceId", effectInstanceId}});
            continue;
        }

        // Idempotent: register (or re-register) the existing processor as
        // graph-owned. Never creates or destroys a processor, so the chain
        // effect's parameter state is preserved.
        graphNodeIds_[effectInstanceId] = engineNodeId;
        result["adopted"][effectInstanceId] = engineNodeId;
    }

    return result;
}

// --- Graph-owned project-load hydration --------------------------------------

nlohmann::json EffectChainManager::hydrateGraphNodes(const nlohmann::json& graphEffectNodes)
{
    nlohmann::json result = {
        {"ok", true},
        {"mapping", nlohmann::json::object()},
        {"skipped", nlohmann::json::array()},
        {"failures", nlohmann::json::array()},
    };

    if (!graphEffectNodes.is_array())
    {
        result["ok"] = false;
        result["reason"] = "invalid_nodes";
        return result;
    }

    auto makeDiag = [](const nlohmann::json& node,
                       const std::string& reason,
                       const std::string& effectInstanceId = {},
                       const std::string& pluginId = {}) {
        nlohmann::json diag;
        diag["reason"] = reason;
        if (!effectInstanceId.empty())
            diag["effectInstanceId"] = effectInstanceId;
        if (!pluginId.empty())
            diag["pluginId"] = pluginId;
        if (node.is_object())
        {
            if (node.contains("graphNodeId") && node["graphNodeId"].is_string())
                diag["graphNodeId"] = node["graphNodeId"].get<std::string>();
            if (node.contains("displayName") && node["displayName"].is_string())
                diag["displayName"] = node["displayName"].get<std::string>();
        }
        return diag;
    };

    for (const auto& node : graphEffectNodes)
    {
        if (!node.is_object())
        {
            result["failures"].push_back(makeDiag(node, "invalid_node"));
            continue;
        }

        const std::string effectInstanceId =
            node.contains("effectInstanceId") && node["effectInstanceId"].is_string()
                ? node["effectInstanceId"].get<std::string>()
                : std::string{};
        const std::string pluginId =
            node.contains("pluginId") && node["pluginId"].is_string()
                ? node["pluginId"].get<std::string>()
                : std::string{};

        if (effectInstanceId.empty())
        {
            result["failures"].push_back(
                makeDiag(node, "invalid_effect_instance_id", effectInstanceId, pluginId));
            continue;
        }
        if (pluginId.empty())
        {
            result["failures"].push_back(
                makeDiag(node, "invalid_plugin_id", effectInstanceId, pluginId));
            continue;
        }
        if (pluginId == "placeholder")
        {
            result["skipped"].push_back(
                makeDiag(node, "placeholder_plugin", effectInstanceId, pluginId));
            continue;
        }

        const int nodeId = addGraphNode(effectInstanceId, pluginId);
        if (nodeId < 0)
        {
            result["failures"].push_back(
                makeDiag(node, "instantiation_failed", effectInstanceId, pluginId));
            continue;
        }

        result["mapping"][effectInstanceId] = nodeId;
    }

    return result;
}

// ─── FXG.4-a graph-owned effect parameter descriptors ───────────────────────

nlohmann::json EffectChainManager::getGraphEffectParameters(const std::string& effectInstanceId) const
{
    const int nodeId = getGraphNodeEngineId(effectInstanceId);
    if (nodeId < 0)
        return { {"ok", false}, {"reason", "unknown_effect_instance"},
                 {"effectInstanceId", effectInstanceId} };
    if (graph_->isNodeMissing(nodeId))
        return { {"ok", false}, {"reason", "plugin_missing"}, {"unavailable", true},
                 {"effectInstanceId", effectInstanceId}, {"engineNodeId", nodeId} };

    nlohmann::json out = graph_->getGraphEffectParameterDescriptors(nodeId);
    out["effectInstanceId"] = effectInstanceId;
    return out;
}

nlohmann::json EffectChainManager::getGraphEffectParameterValue(const std::string& effectInstanceId,
                                                                const std::string& parameterId) const
{
    const int nodeId = getGraphNodeEngineId(effectInstanceId);
    if (nodeId < 0)
        return { {"ok", false}, {"reason", "unknown_effect_instance"},
                 {"effectInstanceId", effectInstanceId} };
    if (graph_->isNodeMissing(nodeId))
        return { {"ok", false}, {"reason", "plugin_missing"}, {"unavailable", true},
                 {"effectInstanceId", effectInstanceId}, {"engineNodeId", nodeId} };

    nlohmann::json out = graph_->getGraphEffectParameterValue(nodeId, parameterId);
    out["effectInstanceId"] = effectInstanceId;
    out["parameterId"]      = parameterId;
    return out;
}

nlohmann::json EffectChainManager::setGraphEffectParameterNormalized(const std::string& effectInstanceId,
                                                                     const std::string& parameterId,
                                                                     float normalizedValue)
{
    const int nodeId = getGraphNodeEngineId(effectInstanceId);
    if (nodeId < 0)
        return { {"ok", false}, {"reason", "unknown_effect_instance"},
                 {"effectInstanceId", effectInstanceId} };
    if (graph_->isNodeMissing(nodeId))
        return { {"ok", false}, {"reason", "plugin_missing"}, {"unavailable", true},
                 {"effectInstanceId", effectInstanceId}, {"engineNodeId", nodeId} };

    nlohmann::json out = graph_->setGraphEffectParameterNormalized(nodeId, parameterId, normalizedValue);
    out["effectInstanceId"] = effectInstanceId;
    out["parameterId"]      = parameterId;
    return out;
}

// ─── Automation parameter binding (Phase A) ─────────────────────────────────

EffectChainManager::AutomationParameterHandle
EffectChainManager::resolveAutomationParameter(const std::string& effectInstanceId,
                                               const std::string& parameterId)
{
    AutomationParameterHandle handle;
    if (effectInstanceId.empty() || parameterId.empty()) return handle;

    // Unified chain + graph lookup: automation must reach an ordinary mixer
    // insert, not just an FX Graph node.
    const int nodeId = getNodeIdForEffectInstance(effectInstanceId);
    if (nodeId < 0 || graph_ == nullptr) return handle;
    if (graph_->isNodeMissing(nodeId)) return handle;

    // Stock effects only. A wrapped VST3 returns nullptr here, which is exactly
    // the v1 scope boundary: its clips stay in the project as dead clips.
    XlethEffectBase* effect = graph_->getEffect(nodeId);
    if (effect == nullptr) return handle;

    std::atomic<float>*         raw   = nullptr;
    juce::RangedAudioParameter* param = nullptr;
    if (!effect->resolveAutomationParameter(parameterId, raw, param)) return handle;

    handle.raw   = raw;
    handle.param = param;
    return handle;
}

bool EffectChainManager::canAutomate(const std::string& effectInstanceId,
                                     const std::string& parameterId)
{
    return resolveAutomationParameter(effectInstanceId, parameterId).valid();
}

bool EffectChainManager::getAutomationParameterNormalized(const std::string& effectInstanceId,
                                                          const std::string& parameterId,
                                                          double& outValue)
{
    const auto handle = resolveAutomationParameter(effectInstanceId, parameterId);
    if (!handle.valid()) return false;
    outValue = static_cast<double>(handle.param->getValue());   // already 0..1
    return true;
}

// ─── Effect parameter / meter access ────────────────────────────────────────

std::string EffectChainManager::getEffectParameters(int nodeId) const
{
    return graph_->getEffectParameters(nodeId);
}

bool EffectChainManager::setEffectParameter(int nodeId, const std::string& paramId, float value)
{
    return graph_->setEffectParameter(nodeId, paramId, value);
}

bool EffectChainManager::setEffectProgram(int nodeId, int programIndex)
{
    return graph_->setEffectProgram(nodeId, programIndex);
}

bool EffectChainManager::setEffectStateInformation(int nodeId,
                                                   const void* data,
                                                   int sizeInBytes)
{
    return graph_->setEffectStateInformation(nodeId, data, sizeInBytes);
}

std::string EffectChainManager::getEffectMeter(int nodeId) const
{
    return graph_->getEffectMeter(nodeId);
}

bool EffectChainManager::refreshGuardedPluginLatency(int nodeId)
{
    return graph_ ? graph_->refreshGuardedPluginLatency(nodeId) : false;
}

bool EffectChainManager::refreshGuardedPluginLatency(
    int nodeId,
    std::uint64_t latencyPublishCountBefore)
{
    return graph_
        ? graph_->refreshGuardedPluginLatency(nodeId, latencyPublishCountBefore)
        : false;
}

XlethEffectBase* EffectChainManager::getEffect(int nodeId)
{
    return graph_->getEffect(nodeId);
}

void EffectChainManager::deliverModulationGate(bool valid, std::int64_t gateStartSample,
                                               std::int64_t gateEndSample)
{
    if (graph_) graph_->deliverModulationGate(valid, gateStartSample, gateEndSample);
}

bool EffectChainManager::anyFilterHasActiveEnvelope(bool& wantSlidesOut) const
{
    wantSlidesOut = false;
    if (!graph_) return false;
    bool any = false;
    for (auto* fx : graph_->collectEffects())
    {
        auto* filt = dynamic_cast<XlethFilterEffect*>(fx);
        if (filt == nullptr) continue;
        if (filt->hasActiveEnvelopeModulator())
        {
            any = true;
            if (filt->envelopeWantsSlideNotes()) wantSlidesOut = true;
        }
    }
    return any;
}

juce::AudioProcessor* EffectChainManager::getProcessor(int nodeId)
{
    return graph_->getProcessor(nodeId);
}

juce::String EffectChainManager::getPluginFilePath(int nodeId) const
{
    return graph_->getPluginFilePath(nodeId);
}

bool EffectChainManager::getPluginDescription(int nodeId, juce::PluginDescription& out) const
{
    return graph_->getPluginDescription(nodeId, out);
}

// ─── Missing-plugin support ─────────────────────────────────────────────────

bool EffectChainManager::isNodeMissing(int nodeId) const
{
    return graph_->isNodeMissing(nodeId);
}

bool EffectChainManager::tryResolvePlugin(int nodeId, PluginRegistry& registry)
{
    return graph_->tryResolvePlugin(nodeId, registry);
}

bool EffectChainManager::isNodeCrashed(int nodeId) const
{
    return graph_->isNodeCrashed(nodeId);
}

bool EffectChainManager::resetCrashedPlugin(int nodeId)
{
    return graph_->resetCrashedPlugin(nodeId);
}

nlohmann::json EffectChainManager::getMissingNodesJSON() const
{
    nlohmann::json arr = nlohmann::json::array();
    const auto chainState = graph_->getChainState();
    for (const auto& node : chainState)
    {
        if (node.value("missing", false))
            arr.push_back(node);
    }
    return arr;
}

// ─── Serialization ──────────────────────────────────────────────────────────

nlohmann::json EffectChainManager::graphToJSON() const
{
    nlohmann::json out = graph_->toJSON();
    if (!out.contains("nodes") || !out["nodes"].is_array())
        return out;

    std::unordered_map<int, std::string> engineNodeToEffectInstance;
    for (const auto& [effectInstanceId, engineNodeId] : graphNodeIds_)
        engineNodeToEffectInstance[engineNodeId] = effectInstanceId;

    // Mark every node's ownership explicitly. AudioGraph::toJSON now emits an
    // effectInstanceId for ALL nodes (chain-mode included), so presence of the
    // field alone can no longer signal graph ownership. The "graphOwned" flag is
    // the authoritative signal consumed by graphFromJSON to rebuild graphNodeIds_
    // without pulling chain-mode nodes into the graph-owned map.
    for (auto& node : out["nodes"])
    {
        if (!node.is_object()) continue;
        const int engineNodeId = node.value("nodeId", -1);
        auto it = engineNodeToEffectInstance.find(engineNodeId);
        const bool graphOwned = (it != engineNodeToEffectInstance.end());
        node["graphOwned"] = graphOwned;
        if (graphOwned)
            node["effectInstanceId"] = it->second;
    }

    return out;
}

bool EffectChainManager::graphFromJSON(const nlohmann::json& j)
{
    graphNodeIds_.clear();

    std::unordered_map<int, int> oldToNewNodeIds;
    const bool ok = graph_->fromJSON(j, &oldToNewNodeIds);
    if (!ok) return false;

    if (!j.contains("nodes") || !j["nodes"].is_array())
        return true;

    for (const auto& node : j["nodes"])
    {
        if (!node.is_object()) continue;
        const std::string effectInstanceId =
            node.contains("effectInstanceId") && node["effectInstanceId"].is_string()
                ? node["effectInstanceId"].get<std::string>()
                : std::string{};
        if (effectInstanceId.empty() || graphNodeIds_.count(effectInstanceId) > 0)
            continue;

        // Only graph-owned nodes belong in graphNodeIds_. Newer saves carry an
        // explicit "graphOwned" flag (false for chain-mode nodes, which now also
        // serialize an effectInstanceId). Older saves predate the flag and the
        // chain-mode id, so absence of the flag falls back to "graph-owned"
        // (their only nodes with an effectInstanceId were graph-owned).
        const bool graphOwned = node.contains("graphOwned")
            ? node.value("graphOwned", false)
            : true;
        if (!graphOwned) continue;

        const int oldNodeId = node.value("nodeId", -1);
        auto mapped = oldToNewNodeIds.find(oldNodeId);
        if (mapped != oldToNewNodeIds.end() && mapped->second >= 0)
            graphNodeIds_[effectInstanceId] = mapped->second;
    }

    return true;
}

// ─── Audio thread ───────────────────────────────────────────────────────────

void EffectChainManager::processBlock(juce::AudioBuffer<float>& buffer, int numSamples,
                                      juce::MidiBuffer& midi)
{
    graph_->processBlock(buffer, numSamples, midi);
}

std::shared_ptr<const EffectChainManager::RealtimeView>
EffectChainManager::realtimeView() const noexcept
{
    return graph_ ? graph_->realtimeView()
                  : std::shared_ptr<const RealtimeView>{};
}

void EffectChainManager::refreshRealtimeView()
{
    if (graph_) graph_->publishRealtimeView();
}

bool EffectChainManager::hasSidechainCapableNode() const
{
    return graph_ && graph_->hasSidechainCapableNode();
}

void EffectChainManager::visitEffectsInChainOrder(
    void* context, void (*visit)(void* context, int nodeId, XlethEffectBase* effect)) const
{
    if (graph_) graph_->visitEffectsInChainOrder(context, visit);
}

std::uint64_t EffectChainManager::graphSerial() const noexcept
{
    return graph_ ? graph_->graphSerial() : 0;
}

void EffectChainManager::setSidechainKeyBuffer(const float* left, const float* right,
                                               int numSamples) noexcept
{
    if (graph_)
        graph_->setSidechainKey(left, right, numSamples);
}

void EffectChainManager::clearSidechainKeyBuffer() noexcept
{
    if (graph_)
        graph_->clearSidechainKey();
}

bool EffectChainManager::applySidechainTargetInstances(
    const std::set<std::string>& enabledInstanceIds)
{
    // VST-SC.3: production route sync now includes sidechain-capable wrapped
    // plugins (includeWrappedPlugins=true). Only probed-capable wrapped nodes are
    // enabled; stock and unsupported nodes are unaffected.
    return graph_ && graph_->applySidechainTargetInstances(enabledInstanceIds,
                                                           /*includeWrappedPlugins*/ true);
}

bool EffectChainManager::isEffectInstanceSidechainCapable(
    const std::string& effectInstanceId) const
{
    if (!graph_) return false;
    const int nodeId = getNodeIdForEffectInstance(effectInstanceId);
    if (nodeId < 0) return false;
    return graph_->getSidechainCapability(nodeId).supported;
}

void EffectChainManager::resetProcessors()
{
    if (graph_)
        graph_->resetProcessors();
}

bool EffectChainManager::beginRealtimeUse() noexcept
{
    realtimeInUse_.store(true, std::memory_order_seq_cst);
    if (resetInProgress_.load(std::memory_order_seq_cst))
    {
        realtimeInUse_.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void EffectChainManager::endRealtimeUse() noexcept
{
    realtimeInUse_.store(false, std::memory_order_release);
}

bool EffectChainManager::tryResetProcessorsOffThread()
{
    resetInProgress_.store(true, std::memory_order_seq_cst);
    if (realtimeInUse_.load(std::memory_order_seq_cst))
    {
        resetInProgress_.store(false, std::memory_order_release);
        return false;
    }

    // The same processor set the audio thread used to reset in-block: the
    // realtime view's effects plus its helper (wire gain / PDC delay) nodes.
    // A full reset covers anything a jump reset left pending.
    deferredResetPending_.store(false, std::memory_order_relaxed);
    fullResetPending_.store(false, std::memory_order_relaxed);
    if (const auto view = realtimeView())
        AudioGraph::resetProcessors(*view);

    resetInProgress_.store(false, std::memory_order_release);
    return true;
}

bool EffectChainManager::resetOnAudioThread() noexcept
{
    if (! beginRealtimeUse())
    {
        // The worker is inside this chain. Too late to reset it in this block;
        // have the worker reset all of it once it is done.
        fullResetPending_.store(true, std::memory_order_release);
        return false;
    }

    bool complete = true;
    if (const auto view = realtimeView())
        complete = AudioGraph::resetProcessorsOnAudioThread(*view);
    if (! complete)
        deferredResetPending_.store(true, std::memory_order_release);

    endRealtimeUse();
    return complete;
}

bool EffectChainManager::tryResetDeferredOffThread()
{
    if (! deferredResetPending_.load(std::memory_order_acquire)
        && ! fullResetPending_.load(std::memory_order_acquire))
        return true;

    resetInProgress_.store(true, std::memory_order_seq_cst);
    if (realtimeInUse_.load(std::memory_order_seq_cst))
    {
        resetInProgress_.store(false, std::memory_order_release);
        return false;
    }

    // Cleared before resetting, under the claim: the audio thread can only set
    // them again from a later jump, which then gets its own pass.
    const bool full = fullResetPending_.exchange(false, std::memory_order_acq_rel);
    deferredResetPending_.store(false, std::memory_order_relaxed);
    if (const auto view = realtimeView())
    {
        if (full) AudioGraph::resetProcessors(*view);
        else      AudioGraph::resetDeferredProcessors(*view);
    }

    resetInProgress_.store(false, std::memory_order_release);
    return true;
}

void EffectChainManager::primeDeferredReset()
{
    if (const auto view = realtimeView())
        AudioGraph::primeDeferredResets(*view);
}

double EffectChainManager::getMaxTailLengthSeconds() const
{
    return graph_ ? graph_->getMaxTailLengthSeconds() : 0.0;
}

int EffectChainManager::getOutputLatencySamples() const
{
    return graph_ ? graph_->getOutputLatencySamples() : 0;
}

std::uint64_t EffectChainManager::getLatencyEpoch() const
{
    return graph_ ? graph_->getLatencyEpoch() : 0;
}

void EffectChainManager::refreshLatencyDiagnostics()
{
    if (graph_)
        graph_->refreshLatencyDiagnostics();
}

bool EffectChainManager::hasPendingLatencyChange() const
{
    return graph_ != nullptr && graph_->hasPendingLatencyChange();
}

bool EffectChainManager::servicePendingLatencyChange()
{
    return graph_ != nullptr && graph_->servicePendingLatencyChange();
}

int EffectChainManager::addProcessorForTesting(const std::string& pluginId,
                                               std::unique_ptr<juce::AudioProcessor> proc,
                                               int position)
{
    return graph_ ? graph_->addProcessorForTesting(pluginId, std::move(proc), position) : -1;
}
