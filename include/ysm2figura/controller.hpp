// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>
#include "molang.hpp"
#include "query.hpp"

namespace ysm2f {

struct AnimSlot {
    std::string animation;
    std::string weight = "1"; // Molang expression
    int priority = 0;
};

struct ControllerTransition {
    std::string target;
    std::string condition;
};

struct ControllerState {
    std::string name;
    std::vector<AnimSlot> animations;
    std::vector<ControllerTransition> transitions;
    double blendTransition = 0.0;
    std::vector<std::string> onEntry;
    std::vector<std::string> onExit;
    bool blendViaShortestPath = false;
};

struct AnimationController {
    std::string id;
    std::string initialState = "default";
    std::vector<std::string> stateOrder;
    std::map<std::string, ControllerState> states;

    static std::vector<AnimationController> fromJson(const json& root, std::vector<Diagnostic>& diagnostics);
    json toIr() const;
};

struct ControllerCompileOptions {
    std::string modelName = "main"; // .bbmodel file stem used under Figura's `animations` global
    std::map<std::string, std::string> shortNames; // Molang short name -> full animation name in .bbmodel
    std::set<std::string> zeroBoneAnims; // animation names with zero bone tracks (pose placeholders)
    bool strictMolang = true;
    int optLevel = 2; // Lua codegen optimization tier (-O0..-O3)
};

struct ControllerCompileResult {
    std::string lua;
    json ir;
    std::vector<Diagnostic> diagnostics;
    bool ok() const { return !hasErrors(diagnostics); }
};

class ControllerCompiler {
public:
    explicit ControllerCompiler(ControllerCompileOptions options = {});
    ControllerCompileResult compile(const std::vector<AnimationController>& controllers) const;
private:
    ControllerCompileOptions options_;
};

} // namespace ysm2f
