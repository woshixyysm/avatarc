// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/path_safety.hpp"
#include "test_common.hpp"

void testMolang() {
    {
        auto nc = compileMolang("v.HairNoise ?? 123");
        CHECK(nc.ok());
        CHECK(nc.lua.find("__l = v[\"hairnoise\"];") != std::string::npos);
        auto lt = compileMolang("query.life_time + query.anim_time");
        CHECK(lt.ok() && lt.lua.find("__ysm_smooth_time()") != std::string::npos);
    }
    {
        auto py = compileMolang("query.head_y_rotation");
        auto px = compileMolang("query.head_x_rotation");
        CHECK(py.ok() && px.ok());
        CHECK(py.lua.find("getRot(delta or 1).x") != std::string::npos && py.lua.find("BodyYaw") == std::string::npos);
        CHECK(px.lua.find("getRot(delta or 1).y") != std::string::npos);
    }
    {
        auto a = compileMolang("v.FooBar = v.LeftEyebrow + t.MyTmp");
        auto b = compileMolang("V.foobar = v.lefteyebrow + T.mytmp");
        CHECK(a.ok() && b.ok());
        CHECK(a.lua == b.lua);
        CHECK(a.lua.find("v[\"lefteyebrow\"]") != std::string::npos);
    }
    {
        auto r = compileMolang("Math.Sin(v.angle) + math.cos(v.other) * 2");
        CHECK(r.ok()); CHECK(r.lua.find("math.rad(") != std::string::npos);
        CHECK(r.lua.find("math.cos") != std::string::npos);
    }
    {
        // Numeric 1/0 Molang semantics, short-circuit conditions, ternary right associativity.
        auto r = compileMolang("q.is_on_ground ? v.x ?? 4 : 1 ? 2 : 3");
        CHECK(r.ok());
        CHECK(r.lua.find("~= 0") != std::string::npos);
        CHECK(r.lua.find("__l ~= nil") != std::string::npos);
        CHECK(r.lua.find("player:isOnGround()") != std::string::npos);
        CHECK(r.lua.find("player:isLoaded()") != std::string::npos);
    }
    {
        // Multi-statement YSM style script, struct-like member write and temp scope.
        auto r = compileMolang("v.location.x = 1; t.sum = 0; loop(10, { t.sum = t.sum + 1; (t.sum > 3) ? break; }); return t.sum", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(r.ok());
        CHECK(r.lua.find("v[\"location.x\"]") == std::string::npos && r.lua.find("__o[\"location\"]") != std::string::npos);
        CHECK(r.lua.find("math.min(1024") != std::string::npos);
        CHECK(r.lua.find("goto __ysm_break_") != std::string::npos);
    }
    {
        auto r = compileMolang("t.acc = 0; for_each(t.item, args, { t.acc = t.acc + t.item; (t.acc > 10) ? continue; }); return t.acc", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(r.ok()); CHECK(r.lua.find("for _, __val in ipairs(__arr)") != std::string::npos);
        CHECK(r.lua.find("t[\"item\"] = __val;") != std::string::npos);
        CHECK(r.lua.find("(t[\"item\"] or 0) =") == std::string::npos);
        auto feV = compileMolang("for_each(v.it, args, { v.acc = v.acc + v.it; })", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(feV.ok()); CHECK(feV.lua.find("v[\"it\"] = __val;") != std::string::npos);
        auto feBad = compileMolang("for_each(query.item, args, { t.a = 1; })", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(!feBad.ok());
        auto feNonVar = compileMolang("for_each(foo, args, { t.a = 1; })", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(!feNonVar.ok());
    }
    {
        // YSM custom function call uses 0-based args table and fn namespace.
        auto r = compileMolang("fn.add_one(4)", {false, false}, LuaGenOptions{});
        CHECK(r.ok()); CHECK(r.lua.find("__fn[\"add_one\"]({[0]=4})") != std::string::npos);
    }
    {
        auto r = compileMolang("math.hermite_blend(0.5) + math.min_angle(540) + math.ease_in_out_cubic(0, 10, 0.5)");
        CHECK(r.ok());
        auto bad = compileMolang("math.sin(1, 2)");
        CHECK(!bad.ok());
        auto assignQ = compileMolang("query.health = 5");
        CHECK(!assignQ.ok());
        auto breakOut = compileMolang("break");
        CHECK(!breakOut.ok());
        auto blockCond = compileMolang("v.a ? { v.b = 2; }; return v.b");
        CHECK(blockCond.ok());
        std::string chain;
        for (int i = 0; i < 40; ++i) { if (i) chain += " && "; chain += "q.is_on_ground"; }
        auto longAnd = compileMolang(chain + " ? 1 : 0");
        CHECK(longAnd.ok());
        CHECK(longAnd.lua.size() < 200000);
        auto neq = compileMolang("v.gun != 'tacz:minigun'");
        CHECK(neq.ok() && neq.lua.find("~=") != std::string::npos && neq.lua.find("!=") == std::string::npos);
    }
    {
        QueryLayer q(true);
        auto badQ = compileMolang("query.not_a_real_query_xyz", q.semanticOptions(), q.luaOptions());
        CHECK(!badQ.ok());
        auto good = compileMolang("q.ground_speed > 0.1 && q.is_sprinting", q.semanticOptions(), q.luaOptions());
        CHECK(good.ok());
        auto secondOrder = compileMolang("ysm.second_order('hair', q.ground_speed + v.speed, 2, 0.6, 0)", q.semanticOptions(), q.luaOptions());
        CHECK(secondOrder.ok());
        CHECK(secondOrder.lua.find("__ysm_second_order(\"hair\", function() return ") != std::string::npos);
        CHECK(secondOrder.lua.find("end, 2, ") != std::string::npos);
    }
}


void testMolangAuditSemantics() {
    // atan2 uses Lua 5.2 math.atan2(y, x)
    {
        auto r = compileMolang("math.atan2(v.y, v.x)");
        CHECK(r.ok() && r.lua.find("math.atan2(") != std::string::npos && r.lua.find("math.atan(") == std::string::npos);
    }
    // Bounce easing must not use old broken sine-abs formula; emits Penner curve marker
    for (const char* fn : {"math.ease_in_bounce(0, 1, 0.5)", "math.ease_out_bounce(0, 1, 0.5)", "math.ease_in_out_bounce(0, 1, 0.5)"}) {
        auto r = compileMolang(fn);
        CHECK(r.ok() && r.lua.find("7.5625") != std::string::npos && r.lua.find("math.abs(math.sin") == std::string::npos && r.lua.find("math.clamp") == std::string::npos);
    }
    // Arrow precedence AST checks: (a -> b) && c and a && (b -> c)
    {
        auto r1 = compileMolang("t.a -> t.b && t.c");
        CHECK(r1.ok());
        auto root1 = r1.program.statements.at(0)->rhs;
        CHECK(root1->kind == ExprKind::Binary && root1->text == "&&");
        CHECK(root1->children[0]->kind == ExprKind::Binary && root1->children[0]->text == "->");
        CHECK(root1->children[1]->kind == ExprKind::Identifier && root1->children[1]->text == "t.c");

        auto r2 = compileMolang("t.a && t.b -> t.c");
        CHECK(r2.ok());
        auto root2 = r2.program.statements.at(0)->rhs;
        CHECK(root2->kind == ExprKind::Binary && root2->text == "&&");
        CHECK(root2->children[1]->kind == ExprKind::Binary && root2->children[1]->text == "->");

        // Chained unparenthesized arrows rejected explicitly
        auto r3 = compileMolang("t.a -> t.b -> t.c");
        CHECK(!r3.ok());
        // Explicit parenthesization is allowed
        auto r4 = compileMolang("(t.a -> t.b) -> t.c");
        CHECK(r4.ok());
    }
    // Binary conditional assignment branch (yes and compound) -> AST Assign inside Ternary branch, valid Lua codegen
    {
        auto r = compileMolang("t.cond ? v.hidden = 1;", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(r.ok());
        CHECK(r.lua.find("v[\"hidden\"] = __av") != std::string::npos);
        CHECK(r.lua.find("if ") != std::string::npos);
        auto e = r.program.statements.at(0)->rhs;
        CHECK(e->kind == ExprKind::Ternary && e->children.size() == 2);
        CHECK(e->children[1]->kind == ExprKind::Assign);

        auto r2 = compileMolang("t.cond ? t.x += 2;", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(r2.ok() && r2.lua.find("t[\"x\"] = (tonumber(") != std::string::npos);
        // Normal value ternary unaffected
        auto r3 = compileMolang("t.cond ? 10 : 20");
        CHECK(r3.ok() && r3.lua.find(" and ") != std::string::npos && r3.lua.find(" or ") != std::string::npos && r3.lua.find("(function()") == std::string::npos);
        // Value-position shorthand `cond ? value` (implicit else 0) must return branch value, not discard it.
        auto r4 = compileMolang("t.cond ? -167.20517", {}, {}, MolangOutputMode::Expression);
        CHECK(r4.ok());
        if (r4.ok()) {
            CHECK(r4.lua.find("return -167.20517") != std::string::npos || r4.lua.find("return (-167.20517)") != std::string::npos);
            CHECK(r4.lua.find("local _ = -167.20517") == std::string::npos);
        }
    }
    // Incomplete numeric literals rejected; valid hex/scientific accepted with correct value
    {
        CHECK(!compileMolang("1e+").ok());
        CHECK(!compileMolang("0x").ok());
        CHECK(!compileMolang("1e").ok());
        auto hx = compileMolang("0x1F");
        CHECK(hx.ok() && std::abs(hx.program.statements.at(0)->rhs->number - 31.0) < 1e-12);
        auto sc = compileMolang("1.5e2");
        CHECK(sc.ok() && std::abs(sc.program.statements.at(0)->rhs->number - 150.0) < 1e-12);
    }
    // Unclosed block comment reports molang.lex error at comment start
    {
        auto bad = compileMolang("t.x = 1; /* unfinished comment");
        CHECK(!bad.ok());
        bool sawCommentErr = false;
        for (const auto& d : bad.diagnostics) if (d.stage == "molang.lex" && d.message.find("unterminated block comment") != std::string::npos) sawCommentErr = true;
        CHECK(sawCommentErr);
        CHECK(compileMolang("/* closed */ t.x = 2;").ok());
    }
    // luaQuote uses unambiguous 3-digit decimal escapes for control characters
    {
        std::string raw; raw += static_cast<char>(0x1F); raw += 'f'; raw += static_cast<char>(0);
        const std::string q = luaQuote(raw);
        CHECK(q.find(R"(\031f)") != std::string::npos);
        CHECK(q.find(R"(\000)") != std::string::npos);
        CHECK(q.find(R"(\1f)") == std::string::npos);
    }
}


void testMolangRuntimeContracts() {
    {
        auto r = compileMolang("v.missing -> query.health");
        CHECK(r.ok());
        bool sawWarn = false;
        for (const auto& d : r.diagnostics) {
            if (d.severity == Severity::Warning && d.message.find("Actor Reference") != std::string::npos) {
                sawWarn = true;
                CHECK(d.fidelity == ConversionFidelity::Approximate);
                CHECK(d.format().find("fidelity=approximate") != std::string::npos);
            }
        }
        CHECK(sawWarn);
        CHECK(r.lua.find("__lhs == 0") != std::string::npos && r.lua.find("type(__lhs)") != std::string::npos);
    }
    {
        SemanticOptions so; so.strictMolang = true;
        auto r = compileMolang("v.missing -> query.health", so);
        CHECK(!r.ok());
        bool sawErr = false;
        for (const auto& d : r.diagnostics) if (d.severity == Severity::Error && d.message.find("Actor Reference") != std::string::npos) sawErr = true;
        CHECK(sawErr);
    }
    {
        auto idx = compileMolang("v.arr[4]");
        CHECK(idx.ok() && idx.lua.find("% __n") != std::string::npos);
        auto fe = compileMolang("for_each(t.item, v.arr, { t.acc = t.acc + 1; })", {}, {}, MolangOutputMode::StatementBlock);
        CHECK(fe.ok() && fe.lua.find("ipairs(__arr)") != std::string::npos && fe.lua.find("in pairs(__arr") == std::string::npos);
        auto st = compileMolang("v.location.x = 1");
        CHECK(st.ok() && st.lua.find("v[\"location.x\"]") == std::string::npos);

        auto eNum = std::make_shared<Expr>(); eNum->kind = ExprKind::Number;
        auto eStr = std::make_shared<Expr>(); eStr->kind = ExprKind::String;
        auto eBool = std::make_shared<Expr>(); eBool->kind = ExprKind::Identifier; eBool->text = "true";
        auto eArr = std::make_shared<Expr>(); eArr->kind = ExprKind::Identifier; eArr->text = "args";
        CHECK(classifyExprType(eNum) == MolangValueType::Number);
        CHECK(classifyExprType(eStr) == MolangValueType::String);
        CHECK(classifyExprType(eBool) == MolangValueType::Boolean);
        CHECK(classifyExprType(eArr) == MolangValueType::Array);
    }
    {
        std::vector<Diagnostic> ds(4);
        ds[0].stage = "figura2ysm.keyframe"; ds[0].severity = Severity::Warning;
        ds[1].stage = "figura2ysm"; ds[1].severity = Severity::Warning; ds[1].message = "synthesized 1 motion(s)";
        ds[2].stage = "figura2ysm"; ds[2].severity = Severity::Warning; ds[2].message = "preserve-labels note";
        applyConversionFidelityTags(ds);
        CHECK(ds[0].fidelity == ConversionFidelity::Lossy);
        CHECK(ds[1].fidelity == ConversionFidelity::Approximate);
        CHECK(ds[2].fidelity == ConversionFidelity::Preserved);
        CHECK(ds[3].fidelity == ConversionFidelity::Exact);
        CHECK(ds[0].format().find("[fidelity=lossy]") != std::string::npos);
        CHECK(ds[3].format().find("fidelity=") == std::string::npos);
        CHECK(isSafeRelativeResourcePath("tex's 1.png")); // single-quote legal filename (passed via argv on POSIX)
    }
}


#ifdef _WIN32
#include <windows.h>
#include <thread>
#endif

void testReview6Boundaries() {
    auto ri = compileMolang("math.random_integer(t.a, t.b)");
    CHECK(ri.ok() && ri.lua.find("tonumber") != std::string::npos &&
          ri.lua.find("math.min(1073741822") != std::string::npos && ri.lua.find("a_raw ~= a_raw") != std::string::npos);
    auto lp = compileMolang("loop(t.n, { t.c = t.c + 1; });", {}, {}, MolangOutputMode::StatementBlock);
    CHECK(lp.ok() && lp.lua.find("math.min(1024") != std::string::npos && lp.lua.find("__ysm_n1_raw ~= __ysm_n1_raw") != std::string::npos);
    auto asg = compileMolang("v.a.b = 1 + 2;", {}, {}, MolangOutputMode::StatementBlock);
    CHECK(asg.ok() && asg.lua.find("do (function()") != std::string::npos && asg.lua.find("end;") != std::string::npos);
    {
        auto lg = compileMolang("(v.a || v.b) && (v.c || !(v.d && v.e))");
        CHECK(lg.ok());
        const std::string marker = "and 1 or 0";
        auto firstM = lg.lua.find(marker);
        CHECK(firstM != std::string::npos && lg.lua.find(marker, firstM + marker.size()) == std::string::npos);
        auto fpq = compileMolang("query.is_first_person");
        CHECK(fpq.ok() && fpq.lua.find("renderer:isFirstPerson()") != std::string::npos && fpq.lua.find("__ysm_first_person") == std::string::npos);
        // P0: numeric-only ternaries lower to closure-free short-circuit Lua; string branches keep safe block form.
        auto tn = compileMolang("v.a > 0 ? 1 + 2 : 3 * 4");
        CHECK(tn.ok() && tn.lua.find("(function()") == std::string::npos && tn.lua.find(" and ") != std::string::npos && tn.lua.find(" or ") != std::string::npos);
        auto ts = compileMolang("v.a > 0 ? 'left' : 'right'");
        CHECK(ts.ok() && ts.lua.find("(function()") != std::string::npos && ts.lua.find("left") != std::string::npos);
        auto tc = compileMolang("(1 + 2) * (0.3 - 0.1)");
        CHECK(tc.ok() && tc.lua.find("tonumber") == std::string::npos && std::stod(tc.lua) > 0.59 && std::stod(tc.lua) < 0.61);
        auto tv = compileMolang("v.a * 2");
        CHECK(tv.ok() && tv.lua.find("tonumber(") != std::string::npos);
        // Optimization tiers: O0 keeps classic wrappers and IIFE ternaries; O1 folds constants but keeps if-then IIFE.
        LuaGenOptions g0; g0.optLevel = 0;
        auto t0 = compileMolang("v.a > 0 ? 1 + 2 : 3 * 4", {}, g0);
        CHECK(t0.ok() && t0.lua.find("(function()") != std::string::npos && t0.lua.find("tonumber(") != std::string::npos);
        auto cf1 = compileMolang("math.sin(30) * 2 + math.sqrt(16)");
        CHECK(cf1.ok() && cf1.lua.find("math.") == std::string::npos && cf1.lua.find("tonumber") == std::string::npos);
        auto cf2 = compileMolang("0.5 + 0.5 > 0 ? 'yes' : 'no'");
        CHECK(cf2.ok() && cf2.lua == "\"yes\"");
        auto cfr = compileMolang("math.random(1, 2)");
        CHECK(cfr.ok() && cfr.lua.find("math.random") != std::string::npos);
        auto l0 = compileMolang("!(v.a && v.b) || v.c == 0", {}, g0);
        CHECK(l0.ok() && l0.lua.find("~= 0") != std::string::npos);
        LuaGenOptions g1; g1.optLevel = 1;
        auto t1 = compileMolang("(1 + 2) * (0.3 - 0.1)", {}, g1);
        CHECK(t1.ok() && t1.lua.find("tonumber") == std::string::npos);
        auto t1t = compileMolang("v.a > 0 ? 1 + 2 : 3 * 4", {}, g1);
        CHECK(t1t.ok() && t1t.lua.find("(function()") != std::string::npos);
    }
    {
        json root = json::parse(R"({"animation_controllers":{"player.t":{"initial_state":"s0","states":{"s0":{"animations":"a","blend_transition":-5},"s1":{"animations":"a","blend_transition":0}}}}})");
        std::vector<Diagnostic> ds;
        auto ctrls = AnimationController::fromJson(root, ds);
        CHECK(ctrls.size() == 1 && ctrls[0].states.at("s0").blendTransition == 0.0 && ctrls[0].states.at("s1").blendTransition == 0.0);
    }
#ifdef _WIN32
    // Preview COM balance in an STA thread + WIC dimension budget rejection on huge IHDR.
    auto dir = std::filesystem::temp_directory_path() / "avatarc_preview_r6_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    const std::string b64 = "iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAYAAAAf8/9hAAAAJUlEQVR4nGO8o2Hzn4ECwESJ5lEDIICJgULANGoAw2gYMFAeBgBfqwJfRSguBAAAAABJRU5ErkJggg==";
    std::string bin;
    unsigned val = 0; int bits = -8;
    const std::string tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (char c : b64) {
        if (c == '=') break;
        auto p = tbl.find(c);
        if (p == std::string::npos) continue;
        val = (val << 6) | static_cast<unsigned>(p); bits += 6;
        if (bits >= 0) { bin.push_back(static_cast<char>((val >> bits) & 0xFF)); bits -= 8; }
    }
    writeFile(dir / "ok.png", bin);
    writeFile(dir / "geo.json", sampleGeometry().dump());
    // Corrupt IHDR dimensions to 500000 x 500000 and recompute CRC32 so WIC sees huge dims without big allocation.
    std::string huge = bin;
    auto putBE32 = [](std::string& s, size_t off, unsigned v) {
        s[off] = static_cast<char>((v >> 24) & 255); s[off+1] = static_cast<char>((v >> 16) & 255);
        s[off+2] = static_cast<char>((v >> 8) & 255); s[off+3] = static_cast<char>(v & 255);
    };
    putBE32(huge, 16, 500000); putBE32(huge, 20, 500000);
    unsigned crc = 0xFFFFFFFFu;
    for (size_t i = 12; i < 29; ++i) {
        crc ^= static_cast<unsigned char>(huge[i]);
        for (int b = 0; b < 8; ++b) crc = (crc & 1) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
    }
    putBE32(huge, 29, crc ^ 0xFFFFFFFFu);
    writeFile(dir / "huge.png", huge);

    bool threadOk = false;
    std::thread th([&]() {
        const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hrInit != S_OK && hrInit != S_FALSE) return;
        bool localOk = (CoInitializeEx(nullptr, COINIT_MULTITHREADED) == RPC_E_CHANGED_MODE);
        PreviewOptions po;
        po.geometryFile = dir / "geo.json"; po.textureFile = dir / "ok.png"; po.output = dir / "out.png";
        po.cellW = 64; po.cellH = 64;
        std::vector<Diagnostic> ds;
        localOk = localOk && renderPreviewImage(po, ds);
        localOk = localOk && (CoInitializeEx(nullptr, COINIT_MULTITHREADED) == RPC_E_CHANGED_MODE);
        PreviewOptions ph = po; ph.textureFile = dir / "huge.png"; ph.output = dir / "out_huge.png";
        ds.clear();
        localOk = localOk && !renderPreviewImage(ph, ds);
        CoUninitialize(); // release our own STA init; only succeeds cleanly if avatarc did not over-release it
        const HRESULT hrAfter = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        localOk = localOk && (hrAfter == S_OK);
        if (hrAfter == S_OK) CoUninitialize();
        threadOk = localOk;
    });
    th.join();
    CHECK(threadOk);
    std::filesystem::remove_all(dir, ec);
#endif
}
