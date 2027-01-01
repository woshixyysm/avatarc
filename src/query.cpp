// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/query.hpp"
#include <set>

#include <map>

namespace ysm2f {

namespace {

std::string boolNum(const std::string& cond) { return "(" + cond + " and 1 or 0)"; }

const std::map<std::string, std::string>& simpleQueries() {
    static const std::map<std::string, std::string> m = {
        {"is_moving", boolNum("player:isMoving(true)")},
        {"is_walking", boolNum("player:isMoving(true) and not player:isSprinting()")},
        {"is_sprinting", boolNum("player:isSprinting()")},
        // YSM EntityBuiltins: is_sneaking = entity.onGround() && entity.getPose() == Pose.CROUCHING.
        // Figura isSneaking() maps to entity.isDiscrete() (stays true in mid-air while holding Shift),
        // which causes sneak and jump tracks to fight during crouch-jumps. Use isCrouching() + onGround().
        {"is_sneaking", boolNum("player:isOnGround() and player:isCrouching()")},
        {"is_sneak", boolNum("player:isOnGround() and player:isCrouching()")},
        {"is_crouching", boolNum("player:isCrouching()")},
        {"is_on_ground", boolNum("player:isOnGround()")},
        {"is_on_grounded", boolNum("player:isOnGround()")},
        {"is_in_water", boolNum("player:isInWater()")},
        {"is_in_water_or_rain", boolNum("player:isInWater()")},
        {"is_eating", boolNum("player:isUsingItem()")},
        {"is_using_item", boolNum("player:isUsingItem()")},
        {"is_first_person", "((renderer and renderer:isFirstPerson()) and 1 or 0)"},
        {"is_underwater", boolNum("player:isUnderwater()")},
        {"is_in_lava", boolNum("player:isInLava()")},
        {"is_on_fire", boolNum("player:isOnFire()")},
        {"is_gliding", boolNum("player:isGliding()")},
        {"is_fall_flying", boolNum("player:isGliding()")},
        {"is_falling", boolNum("player:isFalling()")},
        {"is_swimming", boolNum("player:isVisuallySwimming()")},
        {"is_climbing", boolNum("player:isClimbing()")},
        {"is_blocking", boolNum("player:isBlocking()")},
        {"is_fishing", boolNum("player:isFishing()")},
        {"is_alive", boolNum("player:isAlive()")},
        {"is_dead", boolNum("not player:isAlive()")},
        {"health", "player:getHealth()"},
        {"max_health", "player:getMaxHealth()"},
        {"hunger", "player:getFood()"},
        {"food_level", "player:getFood()"},
        {"saturation", "player:getSaturation()"},
        {"armor_value", "player:getArmor()"},
        {"armor", "player:getArmor()"},
        {"absorption", "player:getAbsorptionAmount()"},
        {"experience_level", "player:getExperienceLevel()"},
        {"experience_progress", "player:getExperienceProgress()"},
        {"death_time", "player:getDeathTime()"},
        {"arrow_count", "player:getArrowCount()"},
        {"yaw", "player:getBodyYaw()"},
        {"body_yaw", "player:getBodyYaw()"},
        {"anim_time", "__ysm_smooth_time()"},
        {"life_time", "__ysm_smooth_time()"},
        {"time_of_day", "__ysm.time"},
        {"all_animations_finished", "__ysm_anim_finished()"},
        {"any_animation_finished", "__ysm_any_anim_finished()"},
        // YSM EntityBuiltins maps these legacy names crosswise: head_x_rotation -> headYaw(),
        // head_y_rotation -> headPitch(). Mapping them by the literal axis letter feeds horizontal
        // yaw (which changes with body yaw during A/D strafing) into head pitch tracks.
        {"head_x_rotation", "(player:isLoaded() and ((player:getRot(delta or 1).y - player:getBodyYaw(delta or 1) + 180) % 360 - 180) or 0)"},
        {"head_y_rotation", "-(player:getRot(delta or 1).x)"},
        {"body_x_rotation", "player:getBodyYaw(delta or 1)"},
        {"body_y_rotation", "player:getBodyYaw(delta or 1)"},
        {"is_jumping", boolNum("player:getVelocity().y > 0.05 and not player:isOnGround()")},
        {"is_riding", boolNum("player:getNbt() and player:getNbt().RootVehicle ~= nil")},
        {"pose_name", "player:getPose()"},
        {"model_type", "player:getModelType()"},
    };
    return m;
}

// Extra query builtins resolved by resolveIdentifier/resolveCall beyond simpleQueries().
const std::vector<std::string>& extraBuiltinQueries() {
    static const std::vector<std::string> extra = {
        "ground_speed", "vertical_speed", "speed", "head_pitch", "head_yaw", "yaw_speed",
        "position", "get_body_yaw"
    };
    return extra;
}

// Unified builtin registry: simpleQueries() + extraBuiltinQueries(). Consumed by both
// isKnown() and supportedQueries() so a resolvable builtin can never fail strict checks.
const std::set<std::string>& builtinRegistry() {
    static const std::set<std::string> reg = [] {
        std::set<std::string> r;
        for (const auto& kv : simpleQueries()) r.insert(kv.first);
        for (const auto& e : extraBuiltinQueries()) r.insert(e);
        return r;
    }();
    return reg;
}
} // namespace

QueryLayer::QueryLayer(bool strict) : strict_(strict) {}

std::string QueryLayer::normalize(const std::string& name) {
    if (name.rfind("query.", 0) == 0) return name.substr(6);
    if (name.rfind("q.", 0) == 0) return name.substr(2);
    return name;
}

bool QueryLayer::isKnown(const std::string& rawName) const {
    return builtinRegistry().count(normalize(rawName)) > 0;
}

SemanticOptions QueryLayer::semanticOptions() const {
    SemanticOptions o;
    o.strictQueries = strict_;
    o.allowUnknownFunctions = false;
    o.isKnownQuery = [this](const std::string& n) { return isKnown(n); };
    return o;
}

namespace {
std::string guardEntity(const std::string& expr, const std::string& fallback = "0") {
    // Figura evaluates keyframes as early as ENTITY_INIT; every direct Entity API call
    // must be guarded by player:isLoaded() per Figura's documented requirement.
    return "(player:isLoaded() and (" + expr + ") or " + fallback + ")";
}
}

std::optional<std::string> QueryLayer::resolveIdentifier(const std::string& raw) const {
    if (raw.rfind("ctrl.", 0) == 0) {
        std::string key = raw.substr(5);
        if (key == "loop") return "\"loop\"";
        if (key == "play_once") return "\"play_once\"";
        if (key == "hold_on_last_frame") return "\"hold_on_last_frame\"";
        return "((__ysm_ctrl or {})[" + luaQuote(key) + "] or 0)";
    }
    if (raw.rfind("ysm.", 0) == 0) {
        std::string y = raw.substr(4);
        if (y == "head_pitch") return guardEntity("-(player:getRot(delta or 1).x)"); // YSM convention: positive looks up (-xRot)
        if (y == "head_yaw") return "__ysm_head_yaw()"; // YSM: -clamp(wrapDegrees(headYaw - bodyYaw), -85, 85)
        if (y == "person_view") return "0";
        return "((__ysm_ysm_state or {})[" + luaQuote(y) + "] or 0)";
    }
    if (raw.rfind("query.", 0) != 0 && raw.rfind("q.", 0) != 0) return std::nullopt;
    std::string n = normalize(raw);
    auto it = simpleQueries().find(n);
    if (it != simpleQueries().end()) {
        if (it->second.find("player:") != std::string::npos)
            return guardEntity(it->second, n == "pose_name" ? "'STANDING'" : (n == "model_type" ? "'DEFAULT'" : "0"));
        return it->second;
    }
    if (n == "ground_speed") return guardEntity("(function() local v = player:getVelocity() return math.sqrt(v.x*v.x + v.z*v.z) end)()");
    if (n == "vertical_speed") return guardEntity("player:getVelocity().y");
    if (n == "speed") return guardEntity("(player:getVelocity()):length()");
    if (n == "head_pitch") return guardEntity("player:getRot(delta or 1).x");
    if (n == "head_yaw") return guardEntity("player:getRot(delta or 1).y");
    if (n == "yaw_speed") return "0";
    if (n == "get_body_yaw") return guardEntity("player:getBodyYaw()");
    return "((__ysm_query or {})[" + luaQuote(n) + "] or 0)";
}

std::optional<std::string> QueryLayer::resolveCall(const std::string& callee,
                                                   const std::vector<ExprPtr>& args) const {
    bool isMappedNs = callee.rfind("query.", 0) == 0 || callee.rfind("q.", 0) == 0 ||
                      callee.rfind("ysm.", 0) == 0 || callee.rfind("ctrl.", 0) == 0;
    if (!isMappedNs) return std::nullopt;
    LuaGenerator sub(luaOptions());
    std::vector<std::string> a;
    for (const auto& x : args) a.push_back(sub.generateExpression(x));
    if (auto r = resolveIdentifier(callee)) {
        if (a.empty()) return *r;
    }
    std::string n = normalize(callee);
    if (n == "position") {
        if (a.empty()) return "0";
        // query.position(axis): 0=X, 1=Y, 2=Z. Axis expression is evaluated once; entity access is guarded.
        return "(function() local __a = math.floor(tonumber(" + a[0] + ") or 0); if not player:isLoaded() then return 0 end; "
               "local __p = player:getPos(); if __a == 0 then return (__p and __p.x) or 0 elseif __a == 1 then return (__p and __p.y) or 0 "
               "elseif __a == 2 then return (__p and __p.z) or 0 end; return 0 end)()";
    }
    if (n == "get_body_yaw" && a.size() == 1) return guardEntity("player:getBodyYaw(" + a[0] + ")");
    if (callee.rfind("ysm.", 0) == 0) {
        std::string fn = callee.substr(4);
        auto at = [&](std::size_t i) { return i < a.size() ? a[i] : std::string("nil"); };
        if (fn == "bone_rot" || fn == "bone_pos" || fn == "bone_scale" || fn == "bone_pivot_abs") {
            std::string kind = fn == "bone_rot" ? "rot" : (fn == "bone_pos" ? "pos" : (fn == "bone_scale" ? "scale" : "pivot"));
            return "__ysm_bone_vec(" + luaQuote(kind) + ", " + at(0) + ")";
        }
        if (fn == "second_order") return "__ysm_second_order(" + at(0) + ", function() return " + at(1) + " end, " + at(2) + ", " + at(3) + ", " + at(4) + ")";
        if (fn == "first_order") return "__ysm_first_order(" + at(0) + ", " + at(1) + ", " + at(2) + ")";
        if (fn == "perlin_noise") return "__ysm_perlin_noise(" + at(0) + ", " + at(1) + ", " + at(2) + ", " + at(3) + ")";
        if (fn == "effect_level") return "0";
        if (fn == "play_sound" && a.size() >= 2) {
            std::string sA = a.size() > 1 ? a[1] : "''";
            std::string vA = a.size() > 3 ? a[3] : "1";
            std::string pA = a.size() > 4 ? a[4] : "1";
            return "(function(__s, __v, __p) pcall(function() sounds:playSound(__s, player:getPos(), tonumber(__v) or 1, tonumber(__p) or 1) end); return 1 end)(" + sA + ", " + vA + ", " + pA + ")";
        }
        if (fn == "particle") {
            std::string joined;
            for (const auto& s : a) { if (!joined.empty()) joined += ", "; joined += s; }
            return "(function() local f = rawget(_G, '__ysm_particle'); if f then return f(" + joined + ") end; return 0 end)()";
        }
    }
    if (callee.rfind("ctrl.", 0) == 0) {
        std::string fn = callee.substr(5);
        auto at = [&](std::size_t i) { return i < a.size() ? a[i] : std::string("nil"); };
        if (fn == "hold" || fn == "swing" || fn == "use" || fn == "armor" || fn == "ride")
            return "__ysm_ctrl_item(" + luaQuote(fn) + ", " + at(0) + ", " + at(1) + ")";
    }
    return std::nullopt;
}

LuaGenOptions QueryLayer::luaOptions(LuaGenOptions base) const {
    base.resolveIdentifier = [this](const std::string& n) { return resolveIdentifier(n); };
    base.resolveCall = [this](const std::string& c, const std::vector<ExprPtr>& a) { return resolveCall(c, a); };
    return base;
}

const std::vector<std::string>& QueryLayer::supportedQueries() const {
    static const std::vector<std::string> list = [] {
        std::vector<std::string> r;
        for (const auto& n : builtinRegistry()) r.push_back("query." + n);
        return r;
    }();
    return list;
}

std::string QueryLayer::preludeLua() const {
    return "local v = __ysm_v or {}\n__ysm_v = v\n"
           "local t = {}\n"
           "local __ysm_query = __ysm_query or {}\n";
}

} // namespace ysm2f
