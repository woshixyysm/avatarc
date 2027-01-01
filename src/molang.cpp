// SPDX-License-Identifier: AGPL-3.0-only
#include "ysm2figura/molang.hpp"
#include "ysm2figura/query.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <map>
#include <set>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace ysm2f {

namespace {

bool isIdentStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}
bool isIdentPart(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}
bool isNamespace(const std::string& ns, std::initializer_list<const char*> names) {
    for (const char* n : names) if (ns == n) return true;
    return false;
}

std::vector<std::string> splitLowerKeyParts(const std::string& rawKey) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= rawKey.size()) {
        std::size_t end = rawKey.find('.', start);
        if (end == std::string::npos) end = rawKey.size();
        std::string part = rawKey.substr(start, end - start);
        std::transform(part.begin(), part.end(), part.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        parts.push_back(part);
        if (end == rawKey.size()) break;
        start = end + 1;
    }
    return parts;
}

// Safe nested Struct/field read: returns 0 on non-table intermediate or nil final member.
std::string nestedFieldReadLua(const std::string& baseLua, const std::vector<std::string>& parts) {
    std::string out = "(function() local __o = " + baseLua + "; ";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        out += "if type(__o) ~= \"table\" then return 0 end; ";
        if (i + 1 < parts.size()) out += "__o = __o[" + luaQuote(parts[i]) + "]; ";
        else out += "local __r = __o[" + luaQuote(parts[i]) + "]; if __r == nil then return 0 end; return __r end)()";
    }
    return out;
}

struct BuiltinInfo { int minArgs; int maxArgs; };
const std::map<std::string, BuiltinInfo>& mathBuiltins() {
    static const std::map<std::string, BuiltinInfo> fns = [] {
        std::map<std::string, BuiltinInfo> m = {
            {"abs",{1,1}}, {"acos",{1,1}}, {"asin",{1,1}}, {"atan",{1,1}}, {"atan2",{2,2}},
            {"ceil",{1,1}}, {"clamp",{3,3}}, {"cos",{1,1}}, {"die_roll",{3,3}},
            {"die_roll_integer",{3,3}}, {"exp",{1,1}}, {"floor",{1,1}}, {"ln",{1,1}},
            {"lerp",{3,3}}, {"lerprotate",{3,3}}, {"lerprotatee",{3,3}}, {"max",{2,2}}, {"min",{2,2}},
            {"min_angle",{1,1}}, {"mod",{2,2}}, {"pow",{2,2}}, {"random",{2,2}},
            {"random_integer",{2,2}}, {"round",{1,1}}, {"sin",{1,1}}, {"sqrt",{1,1}},
            {"tan",{1,1}}, {"hermite_blend",{1,1}}, {"hermite",{1,1}}, {"trunc",{1,1}},
            {"sign",{1,1}}, {"copy_sign",{2,2}}, {"inverse_lerp",{3,3}}, {"randomi",{2,2}},
            {"roll",{3,3}}, {"rolli",{3,3}}
        };
        for (const char* kind : {"back","bounce","circ","cubic","elastic","expo","quad","quart","quint","sine"}) {
            m[std::string("ease_in_") + kind] = {3,3};
            m[std::string("ease_out_") + kind] = {3,3};
            m[std::string("ease_in_out_") + kind] = {3,3};
        }
        return m;
    }();
    return fns;
}

std::string numberToString(double v, bool compact = true) {
    if (std::isfinite(v) && std::floor(v) == v && std::abs(v) < 1e15)
        return std::to_string(static_cast<long long>(v));
    if (!std::isfinite(v)) return "0";
    if (!compact) { std::ostringstream os; os << std::setprecision(17) << v; return os.str(); }
    // Shortest round-trip decimal (15..17 significant digits): avoids strings like 0.29999999999999999
    // without losing the exact double value.
    char buf[64];
    for (int prec = 15; prec <= 17; ++prec) {
        std::snprintf(buf, sizeof(buf), "%.*g", prec, v);
        if (std::strtod(buf, nullptr) == v) return std::string(buf);
    }
    return std::string(buf);
}

constexpr double kPiConst = 3.14159265358979323846;
inline double luaFloorMod(double a, double b) { return a - std::floor(a / b) * b; }

// Pure compile-time Molang numeric evaluator. Mirrors LuaGenerator::emit / emitCall runtime formulas exactly
// (degree-based trig, Lua floor-modulo, Molang numeric logical results). Never executes randomness, variables,
// queries, assignments, or user functions. Returns false for non-constant or non-finite results.
bool evalConstNumber(const ExprPtr& e, double& out, int depth = 0) {
    if (!e || depth > 64) return false;
    switch (e->kind) {
        case ExprKind::Number: out = e->number; return std::isfinite(out);
        case ExprKind::Identifier:
            if (e->text == "true") { out = 1; return true; }
            if (e->text == "false") { out = 0; return true; }
            if (e->text == "math.pi") { out = kPiConst; return true; }
            if (e->text == "math.e") { out = 2.71828182845904523536; return true; }
            return false;
        case ExprKind::Unary: {
            double a = 0;
            if (e->children.size() != 1 || !evalConstNumber(e->children[0], a, depth + 1)) return false;
            if (e->text == "-") { out = -a; return std::isfinite(out); }
            if (e->text == "!") { out = (a != 0.0) ? 0.0 : 1.0; return true; }
            return false;
        }
        case ExprKind::Binary: {
            if (e->children.size() != 2) return false;
            const std::string& op = e->text;
            if (op == "??" || op == "->") return false;
            double a = 0, b = 0;
            if (!evalConstNumber(e->children[0], a, depth + 1)) return false;
            if (!evalConstNumber(e->children[1], b, depth + 1)) return false;
            if (op == "+") out = a + b;
            else if (op == "-") out = a - b;
            else if (op == "*") out = a * b;
            else if (op == "/") { if (b == 0.0) return false; out = a / b; }
            else if (op == "%") { if (b == 0.0) return false; out = luaFloorMod(a, b); }
            else if (op == "**") out = std::pow(a, b);
            else if (op == "==") out = (a == b) ? 1.0 : 0.0;
            else if (op == "!=") out = (a != b) ? 1.0 : 0.0;
            else if (op == "<") out = (a < b) ? 1.0 : 0.0;
            else if (op == ">") out = (a > b) ? 1.0 : 0.0;
            else if (op == "<=") out = (a <= b) ? 1.0 : 0.0;
            else if (op == ">=") out = (a >= b) ? 1.0 : 0.0;
            else if (op == "&&") out = (a != 0.0 && b != 0.0) ? 1.0 : 0.0;
            else if (op == "||") out = (a != 0.0 || b != 0.0) ? 1.0 : 0.0;
            else return false;
            return std::isfinite(out);
        }
        case ExprKind::Ternary: {
            if (e->children.size() != 3) return false;
            double c = 0;
            if (!evalConstNumber(e->children[0], c, depth + 1)) return false;
            return evalConstNumber(e->children[c != 0.0 ? 1 : 2], out, depth + 1);
        }
        case ExprKind::Call: {
            if (e->children.empty() || !e->children[0] || e->children[0]->kind != ExprKind::Identifier) return false;
            const std::string name = e->children[0]->text;
            if (name == "math.pi") { out = kPiConst; return true; }
            const std::string::size_type dot = name.find('.');
            if (dot == std::string::npos || name.substr(0, dot) != "math") return false;
            const std::string fn = name.substr(dot + 1);
            if (fn.find("random") != std::string::npos || fn.find("roll") != std::string::npos) return false;
            std::vector<double> a;
            for (std::size_t i = 1; i < e->children.size(); ++i) {
                double v = 0;
                if (!evalConstNumber(e->children[i], v, depth + 1)) return false;
                a.push_back(v);
            }
            auto rad = [](double d) { return d * kPiConst / 180.0; };
            auto deg = [](double r) { return r * 180.0 / kPiConst; };
            if (fn == "sin" && a.size() == 1) out = std::sin(rad(a[0]));
            else if (fn == "cos" && a.size() == 1) out = std::cos(rad(a[0]));
            else if (fn == "tan" && a.size() == 1) out = std::tan(rad(a[0]));
            else if (fn == "asin" && a.size() == 1) out = deg(std::asin(a[0]));
            else if (fn == "acos" && a.size() == 1) out = deg(std::acos(a[0]));
            else if (fn == "atan" && a.size() == 1) out = deg(std::atan(a[0]));
            else if (fn == "atan2" && a.size() == 2) out = deg(std::atan2(a[0], a[1]));
            else if (fn == "abs" && a.size() == 1) out = std::fabs(a[0]);
            else if (fn == "ceil" && a.size() == 1) out = std::ceil(a[0]);
            else if (fn == "floor" && a.size() == 1) out = std::floor(a[0]);
            else if (fn == "exp" && a.size() == 1) out = std::exp(a[0]);
            else if (fn == "sqrt" && a.size() == 1 && a[0] >= 0) out = std::sqrt(a[0]);
            else if (fn == "ln" && a.size() == 1 && a[0] > 0) out = std::log(a[0]);
            else if (fn == "pow" && a.size() == 2) out = std::pow(a[0], a[1]);
            else if ((fn == "min" || fn == "max") && !a.empty()) {
                out = a[0];
                for (double v : a) out = (fn == "min") ? std::min(out, v) : std::max(out, v);
            }
            else if (fn == "clamp" && a.size() == 3) out = std::min(std::max(a[0], a[1]), a[2]);
            else if (fn == "lerp" && a.size() == 3) out = a[0] + (a[1] - a[0]) * a[2];
            else if ((fn == "lerprotate" || fn == "lerprotatee") && a.size() == 3)
                out = a[0] + (luaFloorMod(a[1] - a[0] + 180.0, 360.0) - 180.0) * a[2];
            else if (fn == "min_angle" && a.size() == 1) out = luaFloorMod(a[0] + 180.0, 360.0) - 180.0;
            else if (fn == "round" && a.size() == 1) out = std::floor(a[0] + 0.5);
            else if (fn == "trunc" && a.size() == 1) out = (a[0] >= 0) ? std::floor(a[0]) : std::ceil(a[0]);
            else if (fn == "sign" && a.size() == 1) out = (a[0] > 0) ? 1.0 : (a[0] < 0 ? -1.0 : 0.0);
            else if (fn == "copy_sign" && a.size() == 2) out = std::fabs(a[0]) * (a[1] < 0 ? -1.0 : 1.0);
            else if (fn == "mod" && a.size() == 2 && a[1] != 0) out = luaFloorMod(a[0], a[1]);
            else if (fn == "inverse_lerp" && a.size() == 3 && a[1] != a[0]) out = (a[2] - a[0]) / (a[1] - a[0]);
            else if ((fn == "hermite" || fn == "hermite_blend") && a.size() == 1) out = 3 * a[0] * a[0] - 2 * a[0] * a[0] * a[0];
            else return false;
            return std::isfinite(out);
        }
        default:
            return false;
    }
}

// Conservative predicate: emit(child) always evaluates to a Lua number (never nil/false/string).
// Used to skip redundant tonumber() wrappers and to lower numeric-only ternaries without per-call IIFE closures.
bool isKnownNumeric(const ExprPtr& e) {
    if (!e) return false;
    { double cv = 0; if (evalConstNumber(e, cv)) return true; }
    switch (e->kind) {
        case ExprKind::Number: return true;
        case ExprKind::Identifier:
            return e->text == "true" || e->text == "false" || e->text == "math.pi" || e->text == "math.e";
        case ExprKind::Unary:
            return e->text == "-" || e->text == "!";
        case ExprKind::Binary:
            return e->text == "+" || e->text == "-" || e->text == "*" || e->text == "/" ||
                   e->text == "%" || e->text == "**" || e->text == "==" || e->text == "!=" ||
                   e->text == "<" || e->text == ">" || e->text == "<=" || e->text == ">=" ||
                   e->text == "&&" || e->text == "||";
        case ExprKind::Ternary:
            return e->children.size() == 3 && isKnownNumeric(e->children[1]) && isKnownNumeric(e->children[2]);
        default:
            return false;
    }
}

// Shared Lua numeric->integer normalization: evaluate input ONCE via tonumber (nil/non-numeric -> 0),
// map NaN to 0, clamp to [minB, maxB] BEFORE math.floor (so +/-inf never reaches math.floor), floor result.
// Range bound +/-1073741822 keeps math.random width+1 <= 2147483645 (< INT32_MAX) safe in LuaJ.
std::string luaIntNormalizeStmt(const std::string& valueLua, const std::string& outVar,
                                const std::string& minB, const std::string& maxB) {
    const std::string tmp = outVar + "_raw";
    return "local " + tmp + " = tonumber(" + valueLua + ") or 0; if " + tmp + " ~= " + tmp + " then " + tmp + " = 0 end; " +
           tmp + " = math.min(" + maxB + ", math.max(" + minB + ", " + tmp + ")); local " + outVar + " = math.floor(" + tmp + "); ";
}

int luaPrecedence(const std::string& op) {
    if (op == "||") return 1;
    if (op == "&&") return 2;
    if (op == "==" || op == "!=" || op == "<" || op == ">" || op == "<=" || op == ">=") return 3;
    if (op == "+" || op == "-") return 4;
    if (op == "*" || op == "/" || op == "%") return 5;
    if (op == "**" || op == "^") return 7;
    return 0;
}

} // namespace

Lexer::Lexer(std::string_view source) : source_(source) {}
char Lexer::peek(std::size_t n) const { return pos_ + n < source_.size() ? source_[pos_ + n] : '\0'; }
char Lexer::advance() {
    char c = peek();
    if (c == '\0') return c;
    ++pos_;
    if (c == '\n') { ++line_; col_ = 1; } else { ++col_; }
    return c;
}

void Lexer::skipWhitespaceAndComments(std::vector<Diagnostic>& diagnostics) {
    while (true) {
        while (std::isspace(static_cast<unsigned char>(peek()))) advance();
        if (peek() == '/' && peek(1) == '/') {
            while (peek() && peek() != '\n') advance();
        } else if (peek() == '/' && peek(1) == '*') {
            SourcePos start{line_, col_, pos_};
            advance(); advance();
            bool closed = false;
            while (peek()) {
                if (peek() == '*' && peek(1) == '/') { closed = true; advance(); advance(); break; }
                advance();
            }
            if (!closed) diagnostics.push_back({Severity::Error, "molang.lex", "unterminated block comment", start, {}});
        } else break;
    }
}

std::vector<Token> Lexer::tokenize(std::vector<Diagnostic>& diagnostics) {
    std::vector<Token> out;
    auto add = [&](TokenKind kind, std::string text, SourcePos p) {
        Token t; t.kind = kind; t.text = std::move(text); t.pos = p; out.push_back(std::move(t));
    };
    while (true) {
        skipWhitespaceAndComments(diagnostics);
        SourcePos start{line_, col_, pos_};
        char c = peek();
        if (!c) { add(TokenKind::End, "", start); break; }
        if (isIdentStart(c)) {
            std::string s;
            while (isIdentPart(peek())) s += advance();
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            add(TokenKind::Identifier, s, start);
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && std::isdigit(static_cast<unsigned char>(peek(1))))) {
            std::string s;
            bool hexMode = false;
            if (c == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
                hexMode = true;
                s += advance(); s += advance();
                while (std::isxdigit(static_cast<unsigned char>(peek()))) s += advance();
            } else {
                while (std::isdigit(static_cast<unsigned char>(peek()))) s += advance();
                if (peek() == '.') { s += advance(); while (std::isdigit(static_cast<unsigned char>(peek()))) s += advance(); }
                if (peek() == 'e' || peek() == 'E') {
                    s += advance(); if (peek() == '+' || peek() == '-') s += advance();
                    while (std::isdigit(static_cast<unsigned char>(peek()))) s += advance();
                }
            }
            Token t; t.kind = TokenKind::Number; t.text = s; t.pos = start; t.number = 0.0;
            bool validNum = true;
            std::size_t consumed = 0;
            try { t.number = std::stod(s, &consumed); } catch (...) { validNum = false; }
            if (!validNum || consumed != s.size() || (hexMode && s.size() <= 2)) {
                t.number = 0.0;
                diagnostics.push_back({Severity::Error, "molang.lex", "invalid number literal '" + s + "'", start, {}});
            }
            out.push_back(std::move(t));
            continue;
        }
        if (c == '\'' || c == '"') {
            char quote = advance();
            std::string value;
            bool closed = false;
            while (peek()) {
                char ch = advance();
                if (ch == quote) { closed = true; break; }
                if (ch == '\\' && peek()) {
                    char e = advance();
                    switch (e) { case 'n': value += '\n'; break; case 'r': value += '\r'; break;
                        case 't': value += '\t'; break; default: value += e; }
                } else value += ch;
            }
            if (!closed) diagnostics.push_back({Severity::Error, "molang.lex", "unterminated string literal", start, {}});
            add(TokenKind::String, value, start);
            continue;
        }
        advance();
        const std::string two = std::string(1, c) + peek();
        if (two == "**") { advance(); add(TokenKind::Power, "**", start); continue; }
        if (two == "??") { advance(); add(TokenKind::Nullish, "??", start); continue; }
        if (two == "==") { advance(); add(TokenKind::Eq, "==", start); continue; }
        if (two == "!=") { advance(); add(TokenKind::NotEq, "!=", start); continue; }
        if (two == "<=") { advance(); add(TokenKind::LessEq, "<=", start); continue; }
        if (two == ">=") { advance(); add(TokenKind::GreaterEq, ">=", start); continue; }
        if (two == "&&") { advance(); add(TokenKind::And, "&&", start); continue; }
        if (two == "||") { advance(); add(TokenKind::Or, "||", start); continue; }
        if (two == "+=") { advance(); add(TokenKind::PlusEq, "+=", start); continue; }
        if (two == "-=") { advance(); add(TokenKind::MinusEq, "-=", start); continue; }
        if (two == "*=") { advance(); add(TokenKind::MulEq, "*=", start); continue; }
        if (two == "/=") { advance(); add(TokenKind::DivEq, "/=", start); continue; }
        if (two == "->") { advance(); add(TokenKind::Arrow, two, start); continue; }
        switch (c) {
            case '(': add(TokenKind::LParen, "(", start); break;
            case ')': add(TokenKind::RParen, ")", start); break;
            case '[': add(TokenKind::LBracket, "[", start); break;
            case ']': add(TokenKind::RBracket, "]", start); break;
            case '{': add(TokenKind::LBrace, "{", start); break;
            case '}': add(TokenKind::RBrace, "}", start); break;
            case ',': add(TokenKind::Comma, ",", start); break;
            case ';': add(TokenKind::Semicolon, ";", start); break;
            case '.': add(TokenKind::Dot, ".", start); break;
            case '+': add(TokenKind::Plus, "+", start); break;
            case '-': add(TokenKind::Minus, "-", start); break;
            case '*': add(TokenKind::Star, "*", start); break;
            case '/': add(TokenKind::Slash, "/", start); break;
            case '%': add(TokenKind::Percent, "%", start); break;
            case '!': add(TokenKind::Bang, "!", start); break;
            case '<': add(TokenKind::Less, "<", start); break;
            case '>': add(TokenKind::Greater, ">", start); break;
            case '?': add(TokenKind::Question, "?", start); break;
            case ':': add(TokenKind::Colon, ":", start); break;
            case '=': add(TokenKind::Assign, "=", start); break;
            default:
                diagnostics.push_back({Severity::Error, "molang.lex", std::string("unexpected character '") + c + "'", start, {}});
        }
    }
    return out;
}

Parser::Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}
const Token& Parser::peek(std::size_t n) const { return tokens_[std::min(pos_ + n, tokens_.size() - 1)]; }
bool Parser::match(TokenKind kind) { if (peek().kind == kind) { ++pos_; return true; } return false; }
Token Parser::consume(TokenKind kind, const char* what, std::vector<Diagnostic>& diags) {
    if (peek().kind == kind) return tokens_[pos_++];
    diags.push_back({Severity::Error, "molang.parse", std::string("expected ") + what + " before '" + peek().text + "'", peek().pos, {}});
    Token t; t.kind = kind; return t;
}

Program Parser::parse(std::vector<Diagnostic>& diags) {
    Program p;
    while (peek().kind != TokenKind::End) {
        while (match(TokenKind::Semicolon) || match(TokenKind::Comma)) {}
        if (peek().kind == TokenKind::End) break;
        std::size_t before = pos_;
        auto s = parseStatement(diags);
        if (s) p.statements.push_back(s);
        if (pos_ == before) { ++pos_; }
        if (peek().kind == TokenKind::RBrace) break;
        if (peek().kind != TokenKind::End && !match(TokenKind::Semicolon) && !match(TokenKind::Comma)) {
            if (peek().kind != TokenKind::RBrace) {
                diags.push_back({Severity::Error, "molang.parse", "expected ';' between statements, got '" + peek().text + "'", peek().pos, {}});
                while (peek().kind != TokenKind::End && peek().kind != TokenKind::Semicolon) ++pos_;
            }
        }
    }
    return p;
}

StmtPtr Parser::parseStatement(std::vector<Diagnostic>& diags) {
    SourcePos p = peek().pos;
    if (peek().kind == TokenKind::Identifier && (peek().text == "break" || peek().text == "continue")) {
        bool isBreak = peek().text == "break"; ++pos_;
        auto s = std::make_shared<Stmt>(); s->kind = isBreak ? StmtKind::Break : StmtKind::Continue; s->pos = p; return s;
    }
    if (peek().kind == TokenKind::Identifier && peek().text == "return") {
        ++pos_;
        auto s = std::make_shared<Stmt>(); s->kind = StmtKind::Return; s->pos = p;
        s->rhs = parseExpression(diags); return s;
    }
    auto expr = parseExpression(diags);
    TokenKind k = peek().kind;
    if (k == TokenKind::Assign || k == TokenKind::PlusEq || k == TokenKind::MinusEq || k == TokenKind::MulEq || k == TokenKind::DivEq) {
        std::string op = tokens_[pos_++].text;
        auto s = std::make_shared<Stmt>(); s->kind = StmtKind::Assign; s->pos = expr->pos; s->lhs = expr; s->op = op;
        s->rhs = parseExpression(diags);
        return s;
    }
    auto s = std::make_shared<Stmt>(); s->kind = StmtKind::Expr; s->pos = p; s->rhs = expr;
    return s;
}

ExprPtr Parser::parseExpression(std::vector<Diagnostic>& diags) { return parseNullish(diags); }
ExprPtr Parser::parseNullish(std::vector<Diagnostic>& diags) {
    auto lhs = parseTernary(diags);
    if (peek().kind == TokenKind::Nullish) {
        Token op = tokens_[pos_++];
        return makeBinary(op, lhs, parseNullish(diags));
    }
    return lhs;
}
ExprPtr Parser::parseArrow(std::vector<Diagnostic>& diags) {
    // Arrow binds tighter than logical && and || (sits between logical AND and comparisons).
    auto lhs = parseEquality(diags);
    if (peek().kind == TokenKind::Arrow) {
        Token op = tokens_[pos_++];
        auto rhs = parseEquality(diags);
        if (peek().kind == TokenKind::Arrow) {
            diags.push_back({Severity::Error, "molang.parse",
                "multiple '->' arrow operators in one unparenthesized expression are not allowed", peek().pos, {}});
            while (peek().kind == TokenKind::Arrow) { ++pos_; (void)parseEquality(diags); }
        }
        lhs = makeBinary(op, lhs, rhs);
    }
    return lhs;
}

ExprPtr Parser::parseBranchValue(std::vector<Diagnostic>& diags) {
    // Accept an assignment statement as a conditional branch value (e.g. cond ? v.x = 1;).
    auto lhs = parseExpression(diags);
    TokenKind k = peek().kind;
    if (k == TokenKind::Assign || k == TokenKind::PlusEq || k == TokenKind::MinusEq ||
        k == TokenKind::MulEq || k == TokenKind::DivEq) {
        Token op = tokens_[pos_++];
        auto a = std::make_shared<Expr>(); a->kind = ExprKind::Assign; a->pos = op.pos; a->text = op.text;
        a->children = {lhs, parseExpression(diags)};
        return a;
    }
    return lhs;
}

ExprPtr Parser::parseTernary(std::vector<Diagnostic>& diags) {
    auto cond = parseOr(diags);
    if (match(TokenKind::Question)) {
        SourcePos p = cond->pos;
        ExprPtr yes;
        if (peek().kind == TokenKind::Identifier && (peek().text == "break" || peek().text == "continue") &&
            (peek(1).kind == TokenKind::Semicolon || peek(1).kind == TokenKind::RParen || peek(1).kind == TokenKind::Comma ||
             peek(1).kind == TokenKind::RBrace || peek(1).kind == TokenKind::Colon || peek(1).kind == TokenKind::End)) {
            auto s = std::make_shared<Stmt>(); s->pos = peek().pos;
            s->kind = peek().text == "break" ? StmtKind::Break : StmtKind::Continue;
            ++pos_; yes = std::make_shared<Expr>(); yes->kind = ExprKind::Block; yes->pos = p; yes->body = {s};
        } else yes = parseBranchValue(diags);
        auto e = std::make_shared<Expr>(); e->kind = ExprKind::Ternary; e->pos = p;
        if (match(TokenKind::Colon)) e->children = {cond, yes, parseBranchValue(diags)};
        else e->children = {cond, yes}; // Bedrock binary conditional statement: cond ? stmt
        return e;
    }
    return cond;
}
#define YSM_PARSE_BIN(Method, Next, K1, K2, K3) \
ExprPtr Parser::Method(std::vector<Diagnostic>& diags) { \
    auto lhs = Next(diags); \
    while (peek().kind == K1 || (K2 != TokenKind::End && peek().kind == K2) || (K3 != TokenKind::End && peek().kind == K3)) { \
        Token op = tokens_[pos_++]; auto rhs = Next(diags); lhs = makeBinary(op, lhs, rhs); \
    } return lhs; }

YSM_PARSE_BIN(parseOr, parseAnd, TokenKind::Or, TokenKind::End, TokenKind::End)
YSM_PARSE_BIN(parseAnd, parseArrow, TokenKind::And, TokenKind::End, TokenKind::End)
YSM_PARSE_BIN(parseEquality, parseComparison, TokenKind::Eq, TokenKind::NotEq, TokenKind::End)
ExprPtr Parser::parseComparison(std::vector<Diagnostic>& diags) {
    auto lhs = parseTerm(diags);
    while (peek().kind == TokenKind::Less || peek().kind == TokenKind::Greater ||
           peek().kind == TokenKind::LessEq || peek().kind == TokenKind::GreaterEq) {
        Token op = tokens_[pos_++];
        lhs = makeBinary(op, lhs, parseTerm(diags));
    }
    return lhs;
}
ExprPtr Parser::parseTerm(std::vector<Diagnostic>& diags) {
    auto lhs = parseFactor(diags);
    while (peek().kind == TokenKind::Plus || peek().kind == TokenKind::Minus) {
        Token op = tokens_[pos_++]; lhs = makeBinary(op, lhs, parseFactor(diags));
    }
    return lhs;
}
ExprPtr Parser::parseFactor(std::vector<Diagnostic>& diags) {
    auto lhs = parsePower(diags);
    while (peek().kind == TokenKind::Star || peek().kind == TokenKind::Slash || peek().kind == TokenKind::Percent) {
        Token op = tokens_[pos_++]; lhs = makeBinary(op, lhs, parsePower(diags));
    }
    return lhs;
}
ExprPtr Parser::parsePower(std::vector<Diagnostic>& diags) {
    auto lhs = parseUnary(diags);
    if (peek().kind == TokenKind::Power) {
        Token op = tokens_[pos_++];
        return makeBinary(op, lhs, parsePower(diags)); // right associative
    }
    return lhs;
}
#undef YSM_PARSE_BIN

ExprPtr Parser::parseUnary(std::vector<Diagnostic>& diags) {
    if (peek().kind == TokenKind::Bang || peek().kind == TokenKind::Minus || peek().kind == TokenKind::Plus) {
        Token op = tokens_[pos_++];
        auto e = std::make_shared<Expr>(); e->kind = ExprKind::Unary; e->pos = op.pos; e->text = op.text;
        e->children = {parseUnary(diags)}; return e;
    }
    return parsePostfix(diags);
}

ExprPtr Parser::parsePostfix(std::vector<Diagnostic>& diags) {
    auto base = parsePrimary(diags);
    while (true) {
        if (match(TokenKind::Dot)) {
            Token member = consume(TokenKind::Identifier, "member name after '.'", diags);
            if (base->kind == ExprKind::Identifier && base->text != "args") {
                base->text += "." + member.text;
            } else {
                auto m = std::make_shared<Expr>(); m->kind = ExprKind::Member; m->pos = member.pos;
                m->text = member.text; m->children = {base}; base = m;
            }
        } else if (match(TokenKind::LParen)) {
            auto call = std::make_shared<Expr>(); call->kind = ExprKind::Call; call->pos = base->pos;
            call->children.push_back(base);
            if (!match(TokenKind::RParen)) {
                do { call->children.push_back(parseExpression(diags)); } while (match(TokenKind::Comma));
                consume(TokenKind::RParen, "')' after arguments", diags);
            }
            if (base->kind != ExprKind::Identifier && call->children.size() == 2) {
                // Author shorthand implicit multiplication: 0.5(expr)
                Token op; op.kind = TokenKind::Star; op.text = "*"; op.pos = base->pos;
                base = makeBinary(op, base, call->children[1]);
            } else base = call;
        } else if (match(TokenKind::LBracket)) {
            auto idx = std::make_shared<Expr>(); idx->kind = ExprKind::Index; idx->pos = base->pos;
            idx->children = {base, parseExpression(diags)};
            consume(TokenKind::RBracket, "']' after index", diags);
            base = idx;
        } else break;
    }
    return base;
}

ExprPtr Parser::parsePrimary(std::vector<Diagnostic>& diags) {
    Token t = peek();
    if (t.kind == TokenKind::Number) { ++pos_; auto e = std::make_shared<Expr>(); e->kind = ExprKind::Number; e->pos = t.pos; e->number = t.number; return e; }
    if (t.kind == TokenKind::String) { ++pos_; auto e = std::make_shared<Expr>(); e->kind = ExprKind::String; e->pos = t.pos; e->text = t.text; return e; }
    if (t.kind == TokenKind::Identifier) { ++pos_; auto e = std::make_shared<Expr>(); e->kind = ExprKind::Identifier; e->pos = t.pos; e->text = t.text; return e; }
    if (match(TokenKind::LParen)) {
        auto e = parseExpression(diags);
        TokenKind pk = peek().kind;
        if (pk == TokenKind::Assign || pk == TokenKind::PlusEq || pk == TokenKind::MinusEq ||
            pk == TokenKind::MulEq || pk == TokenKind::DivEq) {
            Token op = tokens_[pos_++];
            auto a = std::make_shared<Expr>(); a->kind = ExprKind::Assign; a->pos = op.pos; a->text = op.text;
            a->children = {e, parseExpression(diags)}; e = a;
        }
        consume(TokenKind::RParen, "')'", diags); return e;
    }
    if (match(TokenKind::LBrace)) {
        auto e = std::make_shared<Expr>(); e->kind = ExprKind::Block; e->pos = t.pos;
        while (peek().kind != TokenKind::End && peek().kind != TokenKind::RBrace) {
            while (match(TokenKind::Semicolon) || match(TokenKind::Comma)) {}
            if (peek().kind == TokenKind::RBrace) break;
            std::size_t before = pos_;
            auto s = parseStatement(diags); if (s) e->body.push_back(s);
            if (pos_ == before) ++pos_;
            while (match(TokenKind::Semicolon) || match(TokenKind::Comma)) {}
        }
        consume(TokenKind::RBrace, "'}' after block", diags);
        return e;
    }
    diags.push_back({Severity::Error, "molang.parse", "expected expression, got '" + t.text + "'", t.pos, {}});
    if (t.kind != TokenKind::End) ++pos_;
    auto e = std::make_shared<Expr>(); e->kind = ExprKind::Number; e->pos = t.pos; return e;
}

ExprPtr Parser::makeBinary(const Token& op, ExprPtr lhs, ExprPtr rhs) {
    auto e = std::make_shared<Expr>(); e->kind = ExprKind::Binary; e->pos = op.pos; e->text = op.text;
    e->children = {std::move(lhs), std::move(rhs)}; return e;
}

SemanticAnalyzer::SemanticAnalyzer(SemanticOptions options) : options_(std::move(options)) {}

void SemanticAnalyzer::analyze(const Program& program, std::vector<Diagnostic>& diags) {
    for (const auto& s : program.statements) checkStmt(s, diags);
}

void SemanticAnalyzer::checkStmt(const StmtPtr& s, std::vector<Diagnostic>& diags) {
    if (!s) return;
    if ((s->kind == StmtKind::Break || s->kind == StmtKind::Continue) && loopDepth_ == 0)
        diags.push_back({Severity::Error, "molang.semantic", "break/continue used outside loop or for_each", s->pos, {}});
    if (s->kind == StmtKind::Assign) {
        checkAssignable(s->lhs, diags);
        checkExpr(s->lhs, true, diags);
    }
    checkExpr(s->rhs, false, diags);
}

void SemanticAnalyzer::checkAssignable(const ExprPtr& e, std::vector<Diagnostic>& diags) {
    if (!e) return;
    if (e->kind == ExprKind::Index) { checkAssignable(e->children[0], diags); return; }
    if (e->kind != ExprKind::Identifier) {
        diags.push_back({Severity::Error, "molang.semantic", "left side of assignment is not assignable", e->pos, {}});
        return;
    }
    auto dot = e->text.find('.');
    std::string ns = dot == std::string::npos ? "" : e->text.substr(0, dot);
    if (!isNamespace(ns, {"v", "variable", "t", "temp"})) {
        diags.push_back({Severity::Error, "molang.semantic", "only v./variable. or t./temp. variables can be assigned: '" + e->text + "'", e->pos, {}});
    }
}

void SemanticAnalyzer::checkCall(const ExprPtr& e, std::vector<Diagnostic>& diags) {
    if (!e->children.empty() && e->children[0]->kind == ExprKind::Identifier) {
        const std::string& n = e->children[0]->text;
        if (n == "loop" || n == "for_each") {
            std::size_t expected = n == "loop" ? 2 : 3;
            if (e->children.size() - 1 != expected) {
                diags.push_back({Severity::Error, "molang.semantic", n + " expects " + std::to_string(expected) + " arguments", e->pos, {}});
            } else if (n == "for_each") {
                if (e->children[1]->kind != ExprKind::Identifier && e->children[1]->kind != ExprKind::Index) {
                    diags.push_back({Severity::Error, "molang.semantic", "for_each loop variable must be a variable identifier", e->pos, {}});
                } else {
                    checkAssignable(e->children[1], diags);
                }
            }
            ++loopDepth_;
            for (std::size_t i = 1; i < e->children.size(); ++i) checkExpr(e->children[i], false, diags);
            --loopDepth_;
            return;
        }
    }
    if (e->children.empty() || e->children[0]->kind != ExprKind::Identifier) {
        diags.push_back({Severity::Error, "molang.semantic", "callee must be a function name", e->pos, {}});
        return;
    }
    std::string name = e->children[0]->text;
    std::size_t argc = e->children.size() - 1;
    auto dot = name.find('.');
    if (dot != std::string::npos && isNamespace(name.substr(0, dot), {"math"})) {
        std::string fn = name.substr(dot + 1);
        auto it = mathBuiltins().find(fn);
        if (it == mathBuiltins().end()) {
            diags.push_back({Severity::Error, "molang.semantic", "unknown math function 'math." + fn + "'", e->pos, {}});
        } else if (static_cast<int>(argc) < it->second.minArgs || static_cast<int>(argc) > it->second.maxArgs) {
            std::ostringstream os; os << "math." << fn << " expects " << it->second.minArgs;
            if (it->second.maxArgs != it->second.minArgs) os << ".." << it->second.maxArgs;
            os << " arguments, got " << argc;
            diags.push_back({Severity::Error, "molang.semantic", os.str(), e->pos, {}});
        }
    } else if (dot != std::string::npos && isNamespace(name.substr(0, dot), {"query", "q"})) {
        if (options_.isKnownQuery && !options_.isKnownQuery(name)) {
            diags.push_back({options_.strictQueries ? Severity::Error : Severity::Warning, "molang.semantic", "unknown query function '" + name + "'", e->pos, {}});
        }
    } else if (dot != std::string::npos && name.substr(0, dot) == "fn") {
        // YSM user-defined Molang function, compiled to a Lua function in __fn.
    } else if (dot != std::string::npos && name.substr(0, dot) == "ysm") {
        static const std::set<std::string> ok = {"bone_rot","bone_pos","bone_scale","bone_pivot_abs","second_order","first_order","perlin_noise","effect_level","particle","play_sound"};
        if (!ok.count(name.substr(dot + 1)))
            diags.push_back({Severity::Error, "molang.semantic", "unsupported ysm function '" + name + "'", e->pos, {}});
    } else if (dot != std::string::npos && name.substr(0, dot) == "ctrl") {
        static const std::set<std::string> ok = {"hold","swing","use","armor","ride"};
        if (!ok.count(name.substr(dot + 1)))
            diags.push_back({Severity::Error, "molang.semantic", "unsupported ctrl function '" + name + "'", e->pos, {}});
    } else if (!options_.allowUnknownFunctions) {
        diags.push_back({Severity::Error, "molang.semantic", "unknown function '" + name + "'", e->pos, {}});
    }
}

void SemanticAnalyzer::checkExpr(const ExprPtr& e, bool isAssignTarget, std::vector<Diagnostic>& diags) {
    if (!e) return;
    if (e->kind == ExprKind::Binary && e->text == "->") {
        if (!warnedArrow_) {
            warnedArrow_ = true;
            diags.push_back({options_.strictMolang ? Severity::Error : Severity::Warning, "molang.semantic",
                "Actor Reference '->' is degraded on Figura (no general entity reference object): evaluates right side in the CURRENT entity context only when left is a non-zero number, else short-circuits to 0 without evaluating right",
                e->pos, {}});
        }
    }
    if (e->kind == ExprKind::Assign) {
        checkAssignable(e->children[0], diags);
        checkExpr(e->children[0], true, diags);
        checkExpr(e->children[1], false, diags);
        return;
    }
    if (e->kind == ExprKind::Call) {
        checkCall(e, diags);
        if (!e->children.empty() && e->children[0]->kind == ExprKind::Identifier &&
            (e->children[0]->text == "loop" || e->children[0]->text == "for_each")) return;
    }
    if (e->kind == ExprKind::Identifier && !isAssignTarget) {
        auto dot = e->text.find('.');
        std::string ns = dot == std::string::npos ? "" : e->text.substr(0, dot);
        if (isNamespace(ns, {"query", "q"}) && options_.isKnownQuery && !options_.isKnownQuery(e->text)) {
            diags.push_back({options_.strictQueries ? Severity::Error : Severity::Warning, "molang.semantic", "unknown query '" + e->text + "'", e->pos, {}});
        }
        if (e->text == "math.pi" || e->text == "math.e") return;
    }
    for (const auto& child : e->children) checkExpr(child, false, diags);
    if (e->kind == ExprKind::Block) for (const auto& s : e->body) checkStmt(s, diags);
}

LuaGenerator::LuaGenerator(LuaGenOptions options) : options_(std::move(options)) {}
std::string LuaGenerator::normalizeName(const std::string& raw) const { return raw; }

std::string LuaGenerator::emitCondition(const ExprPtr& e) {
    if (options_.optLevel <= 0) return "(((" + emit(e) + ") or 0) ~= 0)";
    { double cv = 0; if (evalConstNumber(e, cv)) return cv != 0.0 ? "true" : "false"; }
    // Produce a native Lua boolean expression for `if`/`while`/logical contexts. Recursing directly
    // into sub-conditions avoids wrapping every &&/||/comparison operand in `and 1 or 0` + `~= 0` again,
    // which used to cause quadratic string growth and repeated parenthesization. Each leaf is still
    // evaluated exactly once via short-circuiting Lua `and`/`or`.
    if (!e) return "false";
    auto isLog = [](const ExprPtr& x, const char* op) {
        return x && x->kind == ExprKind::Binary && x->text == op;
    };
    if (isLog(e, "&&") || isLog(e, "||")) {
        const bool isAnd = (e->text == "&&");
        const std::string joiner = isAnd ? " and " : " or ";
        std::vector<std::string> terms;
        std::function<void(const ExprPtr&)> collect = [&](const ExprPtr& n) {
            if (isLog(n, isAnd ? "&&" : "||")) { collect(n->children[0]); collect(n->children[1]); }
            else terms.push_back(emitCondition(n));
        };
        collect(e->children[0]);
        collect(e->children[1]);
        std::string out = "(";
        for (std::size_t i = 0; i < terms.size(); ++i) { if (i) out += joiner; out += terms[i]; }
        return out + ")";
    }
    if (e->kind == ExprKind::Unary && e->text == "!") return "(not " + emitCondition(e->children[0]) + ")";
    if (e->kind == ExprKind::Binary && (e->text == "==" || e->text == "!=" || e->text == "<" ||
                                      e->text == ">" || e->text == "<=" || e->text == ">=")) {
        // Match value-context operand normalization exactly, but yield a Lua boolean directly.
        const std::string& bop = e->text;
        const int prec = luaPrecedence(bop);
        const bool relational = (bop != "==" && bop != "!=");
        std::string l = emit(e->children[0], prec);
        std::string r = emit(e->children[1], prec + 1);
        if (relational) {
            if (!isKnownNumeric(e->children[0])) l = "(tonumber(" + l + ") or 0)";
            if (!isKnownNumeric(e->children[1])) r = "(tonumber(" + r + ") or 0)";
        }
        const std::string op = (bop == "!=") ? "~=" : bop;
        return "(" + l + " " + op + " " + r + ")";
    }
    // Leaf: (v or 0) maps nil/false to 0 while keeping numbers intact; ~= 0 is Molang truthiness.
    return "(((" + emit(e) + ") or 0) ~= 0)";
}

std::string LuaGenerator::generateExpression(const ExprPtr& expr) { return emit(expr); }

std::string LuaGenerator::emitLValue(const ExprPtr& e) {
    if (e && e->kind == ExprKind::Identifier) {
        auto dot = e->text.find('.');
        std::string ns = dot == std::string::npos ? "" : e->text.substr(0, dot);
        if (isNamespace(ns, {"t", "temp"})) {
            std::string key = e->text.substr(dot + 1);
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            return options_.tempTable + "[" + luaQuote(key) + "]";
        }
        if (isNamespace(ns, {"v", "variable"})) {
            std::string key = e->text.substr(dot + 1);
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            return options_.variableTable + "[" + luaQuote(key) + "]";
        }
    }
    return emit(e);
}

std::string LuaGenerator::emitAssignValue(const ExprPtr& lhs, const std::string& rhsExpr, const std::string& op) {
    const std::string rhsCopy = "(function() local __s = " + rhsExpr + "; if type(__s) ~= \"table\" then return __s end; local __c = {}; for __k, __v in pairs(__s) do __c[__k] = __v end; return __c end)()";
    if (lhs && lhs->kind == ExprKind::Identifier) {
        const auto dot = lhs->text.find('.');
        const std::string ns = dot == std::string::npos ? "" : lhs->text.substr(0, dot);
        if (dot != std::string::npos && (isNamespace(ns, {"v", "variable"}) || isNamespace(ns, {"t", "temp"}))) {
            const auto parts = splitLowerKeyParts(lhs->text.substr(dot + 1));
            const std::string rootT = isNamespace(ns, {"v", "variable"}) ? options_.variableTable : options_.tempTable;
            if (parts.size() > 1) {
                // Nested Struct write auto-vivifies intermediate Lua tables.
                std::string out = "(function() local __o = " + rootT + "; ";
                for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
                    const std::string ck = "__c" + std::to_string(i);
                    out += "local " + ck + " = __o[" + luaQuote(parts[i]) + "]; if type(" + ck + ") ~= \"table\" then " + ck + " = {}; __o[" + luaQuote(parts[i]) + "] = " + ck + " end; __o = " + ck + "; ";
                }
                const std::string keyLast = luaQuote(parts.back());
                if (op == "=") out += "local __av = " + rhsCopy + "; __o[" + keyLast + "] = __av; return __av end)()";
                else out += "local __av = (tonumber(__o[" + keyLast + "]) or 0) " + op + " (" + rhsExpr + "); __o[" + keyLast + "] = __av; return __av end)()";
                return out;
            }
        }
    }
    if (lhs && lhs->kind == ExprKind::Index) {
        const std::string b = emit(lhs->children[0]);
        const std::string ix = emit(lhs->children[1]);
        if (!(lhs->children[0]->kind == ExprKind::Identifier && lhs->children[0]->text == "args")) {
            std::string pre = "(function() local __arr = (" + b + "); local __i = math.floor(tonumber(" + ix + ") or 0); if __i < 0 then __i = 0 end; if type(__arr) ~= \"table\" then return 0 end; local __n = #__arr; if __n > 0 then __i = __i % __n end; local __slot = __i + 1; ";
            if (op == "=") return pre + "local __val = " + rhsCopy + "; __arr[__slot] = __val; return __val end)()";
            return pre + "local __val = (tonumber(__arr[__slot]) or 0) " + op + " (" + rhsExpr + "); __arr[__slot] = __val; return __val end)()";
        }
    }
    const std::string lv = emitLValue(lhs);
    if (op == "=") return "(function() local __av = " + rhsCopy + "; " + lv + " = __av; return __av end)()";
    return "(function() local __av = " + rhsExpr + "; " + lv + " = (tonumber(" + lv + ") or 0) " + op + " __av; return __av end)()";
}

std::string LuaGenerator::emitStatements(const std::vector<StmtPtr>& stmts, bool defaultZeroReturn) {
    std::string out;
    for (const auto& s : stmts) {
        if (!s) continue;
        if (s->kind == StmtKind::Assign) {
            std::string rhs = emit(s->rhs);
            std::string op = s->op == "=" ? std::string("=") : std::string(1, s->op[0]);
            bool simpleVar = false;
            if (s->lhs && s->lhs->kind == ExprKind::Identifier) {
                auto dot = s->lhs->text.find('.');
                if (dot != std::string::npos) {
                    std::string ns = s->lhs->text.substr(0, dot);
                    simpleVar = (isNamespace(ns, {"v", "variable"}) || isNamespace(ns, {"t", "temp"})) &&
                                splitLowerKeyParts(s->lhs->text.substr(dot + 1)).size() == 1;
                }
            }
            const bool litRhs = s->rhs && (s->rhs->kind == ExprKind::Number || s->rhs->kind == ExprKind::String);
            if (simpleVar && (op != "=" || litRhs)) {
                std::string lv = emitLValue(s->lhs);
                if (op == "=") out += "  " + lv + " = " + rhs + ";\n";
                else out += "  " + lv + " = (tonumber(" + lv + ") or 0) " + op + " (" + rhs + ");\n";
            } else {
                out += "  do " + emitAssignValue(s->lhs, rhs, op) + " end;\n";
            }
        } else if (s->kind == StmtKind::Return) {
            out += "  return " + emit(s->rhs) + ";\n";
            return out; // Lua requires return to be the final statement of a block.
        } else if (s->kind == StmtKind::Break) {
            out += loopIds_.empty() ? "  break;\n" : "  goto __ysm_break_" + std::to_string(loopIds_.back()) + ";\n";
        } else if (s->kind == StmtKind::Continue) {
            out += loopIds_.empty() ? "  do end;\n" : "  goto __ysm_continue_" + std::to_string(loopIds_.back()) + ";\n";
        } else if (s->rhs && ((s->rhs->kind == ExprKind::Ternary && s->rhs->children.size() == 2) || s->rhs->kind == ExprKind::Block)) {
            const auto& cond = s->rhs;
            if (cond->kind == ExprKind::Block) out += "  do\n" + emitStatements(cond->body, false) + "  end\n";
            else {
                std::string body = cond->children[1]->kind == ExprKind::Block
                    ? emitStatements(cond->children[1]->body, false)
                    : ("  do local _ = " + emit(cond->children[1]) + " end\n");
                out += "  if " + emitCondition(cond->children[0]) + " then\n" + body + "  end\n";
            }
        } else {
            out += "  do local _ = " + emit(s->rhs) + " end;\n";
        }
    }
    if (defaultZeroReturn) out += "  return 0;\n";
    return out;
}

std::string LuaGenerator::generateChunk(const Program& program) {
    return emitStatements(program.statements, false);
}

std::string LuaGenerator::generateCondition(const ExprPtr& expr) { return emitCondition(expr); }

std::string LuaGenerator::generateProgramCondition(const Program& program) {
    if (!program.statements.empty() && program.statements.size() == 1 && program.statements[0]->kind == StmtKind::Expr) {
        const auto& e = program.statements[0]->rhs;
        if (e->kind != ExprKind::Block && !(e->kind == ExprKind::Call && e->children[0]->kind == ExprKind::Identifier &&
            (e->children[0]->text == "loop" || e->children[0]->text == "for_each"))) return emitCondition(e);
    }
    return "(((" + generateProgram(program) + ") or 0) ~= 0)";
}

std::string LuaGenerator::generateProgram(const Program& program) {
    if (program.statements.empty()) return "0";
    if (program.statements.size() == 1 && program.statements[0]->kind == StmtKind::Expr) {
        const auto& e = program.statements[0]->rhs;
        if (e->kind != ExprKind::Block && !(e->kind == ExprKind::Call && e->children[0]->kind == ExprKind::Identifier &&
            (e->children[0]->text == "loop" || e->children[0]->text == "for_each"))) return emit(e);
    }
    return "(function()\n" + emitStatements(program.statements, true) + "end)()";
}

std::string LuaGenerator::emitBranch(const ExprPtr& expr) {
    if (expr->kind == ExprKind::Block) {
        return "  do\n" + emitStatements(expr->body, true) + "  end\n  return 0;\n";
    }
    return "  return " + emit(expr) + ";\n";
}

static std::vector<StmtPtr> blockStmts(const ExprPtr& e) {
    if (e->kind == ExprKind::Block) return e->body;
    auto s = std::make_shared<Stmt>(); s->kind = StmtKind::Expr; s->pos = e->pos; s->rhs = e;
    return {s};
}

// Penner bounce-out curve over u in [0,1]; ease-IN bounce is 1 - bounceOut(1 - x).
static std::string bounceInExpr(const std::string& x) {
    const std::string u = "(function() local u = math.min(1, math.max(0, 1 - (" + x + "))); ";
    const std::string body =
        "local b; "
        "if u < (1/2.75) then b = 7.5625*u*u "
        "elseif u < (2/2.75) then local v = u - (1.5/2.75); b = 7.5625*v*v + 0.75 "
        "elseif u < (2.5/2.75) then local v = u - (2.25/2.75); b = 7.5625*v*v + 0.9375 "
        "else local v = u - (2.625/2.75); b = 7.5625*v*v + 0.984375 end "
        "return 1 - b; end)()";
    return u + body;
}

// Penner easeInElastic basis: -2^(10(x-1)) * sin(((10x - 0.75) * 2pi/3)) with exact [0,1] endpoints.
// The classic easeOutElastic curve (1 - inF(1-x)) is the 2^(-10x)*sin(...) + 1 branch; previously
// that ease-OUT formula was mistakenly used as the ease-IN basis, inverting both in and out semantics.
static std::string elasticInExpr(const std::string& x) {
    const std::string u = "(" + x + ")";
    return "(" + u + " == 0 and 0 or (" + u + " == 1 and 1 or -(2 ^ (10 * (" + u + " - 1))) * math.sin((" + u + " * 10 - 0.75) * (2 * math.pi / 3))))";
}

static std::string easeFactor(const std::string& fn, const std::string& t) {
    std::size_t p = fn.rfind("ease_in_out_");
    std::string mode, kind;
    if (p == 0) { mode = "in_out"; kind = fn.substr(12); }
    else if (fn.rfind("ease_in_", 0) == 0) { mode = "in"; kind = fn.substr(8); }
    else { mode = "out"; kind = fn.substr(9); }
    auto inF = [&](const std::string& x) -> std::string {
        if (kind == "quad") return "(" + x + "*" + x + ")";
        if (kind == "cubic") return "(" + x + "^3)";
        if (kind == "quart") return "(" + x + "^4)";
        if (kind == "quint") return "(" + x + "^5)";
        if (kind == "sine") return "(1 - math.cos(" + x + " * math.pi * 0.5))";
        if (kind == "circ") return "(1 - math.sqrt(math.max(0, 1 - " + x + "*" + x + ")))";
        if (kind == "expo") return "(" + x + " == 0 and 0 or 2 ^ (10 * (" + x + " - 1)))";
        if (kind == "back") return "(" + x + "*" + x + " * (2.70158*" + x + " - 1.70158))";
        if (kind == "elastic") return elasticInExpr(x);
        if (kind == "bounce") return bounceInExpr(x);
        return "(" + x + ")";
    };
    std::string x = t;
    if (mode == "in") return inF(x);
    if (mode == "out") return "(1 - " + inF("(1 - " + x + ")") + ")";
    return "(function() local u = " + t + "; if u < 0.5 then return 0.5 * (" + inF("(2*u)") + ") else return 0.5 * (1 + (1 - (" + inF("(2 - 2*u)") + "))) end end)()";
}

std::string LuaGenerator::emitCall(const ExprPtr& e) {
    std::vector<ExprPtr> args(e->children.begin() + 1, e->children.end());
    std::string name = e->children[0]->text;
    if (name == "loop" && args.size() == 2) {
        int id = nextLabel_++;
        loopIds_.push_back(id);
        std::string body = emitStatements(blockStmts(args[1]), false);
        loopIds_.pop_back();
        std::string n = "__ysm_n" + std::to_string(id);
        return "(function() " + luaIntNormalizeStmt(emit(args[0]), n, "0", "1024") + " "
               "for __i = 1, " + n + " do do\n" + body + "  end\n::__ysm_continue_" + std::to_string(id) + "::\nend\n::__ysm_break_" + std::to_string(id) + "::\nreturn 0; end)()";
    }
    if (name == "for_each" && args.size() == 3) {
        int id = nextLabel_++;
        loopIds_.push_back(id);
        std::string body = emitStatements(blockStmts(args[2]), false);
        loopIds_.pop_back();
        std::string lvAssign;
        if (args[0] && args[0]->kind == ExprKind::Identifier) {
            auto dot = args[0]->text.find('.');
            std::string ns = dot == std::string::npos ? "" : args[0]->text.substr(0, dot);
            if (dot != std::string::npos && (isNamespace(ns, {"v", "variable"}) || isNamespace(ns, {"t", "temp"})) &&
                splitLowerKeyParts(args[0]->text.substr(dot + 1)).size() == 1)
                lvAssign = emitLValue(args[0]) + " = __val";
        }
        if (lvAssign.empty()) lvAssign = emitAssignValue(args[0], "__val", "=");
        return "(function() local __arr = " + emit(args[1]) + "; if type(__arr) ~= \"table\" then __arr = {} end; for _, __val in ipairs(__arr) do do\n"
               "  " + lvAssign + ";\n" + body + "  end\n::__ysm_continue_" + std::to_string(id) + "::\nend\n::__ysm_break_" + std::to_string(id) + "::\nreturn 0; end)()";
    }
    if (options_.resolveCall) if (auto r = options_.resolveCall(name, args)) return *r;
    auto dot = name.find('.');
    std::string ns = dot == std::string::npos ? "" : name.substr(0, dot);
    std::string fn = dot == std::string::npos ? name : name.substr(dot + 1);
    if (ns == "fn") {
        // Missing user-defined Molang functions must not crash rendering: call only if defined, else 0.
        std::string key = luaQuote(fn);
        std::string call = "__fn[" + key + "]({";
        for (std::size_t i = 0; i < args.size(); ++i) { if (i) call += ","; call += "[" + std::to_string(i) + "]=" + emit(args[i]); }
        call += "})";
        return "((type((__fn or {})[" + key + "]) == 'function' and " + call + ") or 0)";
    }
    auto arg = [&](std::size_t i) { return emit(args[i]); };
    if (ns == "math") {
        if (fn == "pi") return "3.14159265358979";
        if (fn == "sin" || fn == "cos" || fn == "tan") return "math." + fn + "(math.rad(" + arg(0) + "))";
        if (fn == "asin" || fn == "acos" || fn == "atan") return "math.deg(math." + fn + "(" + arg(0) + "))";
        if (fn == "atan2") return "math.deg(math.atan2(" + arg(0) + ", " + arg(1) + "))";
        if (fn == "lerp") return "(" + arg(0) + " + (" + arg(1) + " - " + arg(0) + ") * " + arg(2) + ")";
        if (fn == "lerprotate" || fn == "lerprotatee") return "(" + arg(0) + " + ((((" + arg(1) + ") - (" + arg(0) + ") + 180) % 360) - 180) * " + arg(2) + ")";
        if (fn == "min_angle") return "((((" + arg(0) + ") + 180) % 360) - 180)";
        if (fn == "clamp") return "math.min(math.max(" + arg(0) + ", " + arg(1) + "), " + arg(2) + ")";
        if (fn == "round") return "math.floor(" + arg(0) + " + 0.5)";
        if (fn == "trunc") return "(" + arg(0) + " >= 0 and math.floor(" + arg(0) + ") or math.ceil(" + arg(0) + "))";
        if (fn == "sign") return "(" + arg(0) + " > 0 and 1 or (" + arg(0) + " < 0 and -1 or 0))";
        if (fn == "copy_sign") return "(math.abs(" + arg(0) + ") * (" + arg(1) + " < 0 and -1 or 1))";
        if (fn == "mod") return "(" + arg(0) + " % " + arg(1) + ")";
        if (fn == "pow") return "math.pow(" + arg(0) + ", " + arg(1) + ")";
        if (fn == "random") return "(function() local a, b = (tonumber(" + arg(0) + ") or 0), (tonumber(" + arg(1) + ") or 0); if a > b then a, b = b, a end; return a + math.random() * (b - a) end)()";
        if (fn == "random_integer" || fn == "randomi")
            return "(function() " + luaIntNormalizeStmt(arg(0), "a", "-1073741822", "1073741822") + luaIntNormalizeStmt(arg(1), "b", "-1073741822", "1073741822") +
                   "if a > b then a, b = b, a end; if b <= a then return a end; return math.random(a, b) end)()";
        if (fn == "ln") return "math.log(" + arg(0) + ")";
        if (fn == "inverse_lerp") return "((" + arg(2) + " - " + arg(0) + ") / (" + arg(1) + " - " + arg(0) + "))";
        if (fn == "hermite_blend" || fn == "hermite") return "(3*" + arg(0) + "^2 - 2*" + arg(0) + "^3)";
        if (fn == "die_roll" || fn == "die_roll_integer" || fn == "roll" || fn == "rolli") {
            // Evaluate arguments ONCE, normalize non-finite/count, swap reversed bounds and keep integer
            // math.random bounds inside +/-2^30 so Lua 5.2/LuaJ never raises "interval is empty" or overflows width.
            bool integer = (fn == "die_roll_integer" || fn == "rolli");
            if (integer) {
                return "(function() " + luaIntNormalizeStmt(arg(0), "__cnt", "0", "1024") +
                       luaIntNormalizeStmt(arg(1), "__lo", "-1073741822", "1073741822") + luaIntNormalizeStmt(arg(2), "__hi", "-1073741822", "1073741822") +
                       "if __lo > __hi then __lo, __hi = __hi, __lo end; if __lo == __hi then return __cnt * __lo end; "
                       "local __s = 0; for i = 1, __cnt do __s = __s + math.random(__lo, __hi) end; return __s end)()";
            }
            return "(function() " + luaIntNormalizeStmt(arg(0), "__cnt", "0", "1024") +
                   "local __a = tonumber(" + arg(1) + ") or 0; local __b = tonumber(" + arg(2) + ") or 0; "
                   "if __a ~= __a or __b ~= __b or __cnt <= 0 then return 0 end; if __a > __b then __a, __b = __b, __a end; "
                   "if __a == __b then return __cnt * __a end; local __s = 0; for i = 1, __cnt do __s = __s + (__a + math.random() * (__b - __a)) end; return __s end)()";
        }
        if (fn.rfind("ease_", 0) == 0) {
            std::string t = "t"; std::string f = easeFactor(fn, t);
            return "(function() local t = math.min(math.max(tonumber(" + arg(2) + ") or 0, 0), 1); local s, e = " + arg(0) + ", " + arg(1) + "; return s + (e - s) * (" + f + ") end)()";
        }
        static const std::set<std::string> passthrough = {"abs", "ceil", "exp", "floor", "max", "min", "sqrt"};
        if (passthrough.count(fn)) {
            std::string r = "math." + fn + "(";
            for (std::size_t i = 0; i < args.size(); ++i) { if (i) r += ", "; r += arg(i); }
            return r + ")";
        }
    }
    if (dot == std::string::npos) {
        // Unknown bare function: never emit an unguarded call (nil call crashes the animation engine).
        std::string r = "((type(" + name + ") == 'function' and " + name + "(";
        for (std::size_t i = 0; i < args.size(); ++i) { if (i) r += ", "; r += arg(i); }
        return r + ")) or 0)";
    }
    // Unknown/unmapped namespaced function (including unsupported query/math/ysm/ctrl members): inert 0.
    return "0";
}

std::string LuaGenerator::emit(const ExprPtr& e, int parentPrec) {
    if (!e) return "0";
    if (options_.optLevel >= 1) {
        if (e->kind == ExprKind::Ternary && e->children.size() == 3) {
            double cv = 0;
            if (evalConstNumber(e->children[0], cv)) return emit(e->children[cv != 0.0 ? 1 : 2], parentPrec);
        }
        double cv = 0;
        if (e->kind != ExprKind::Number && evalConstNumber(e, cv)) return numberToString(cv, true);
    }
    switch (e->kind) {
        case ExprKind::Number: return numberToString(e->number, options_.optLevel >= 1);
        case ExprKind::String: return luaQuote(e->text);
        case ExprKind::Identifier: {
            if (e->text == "true") return "1";
            if (e->text == "false") return "0";
            if (e->text == "math.pi") return "3.14159265358979";
            if (e->text == "math.e") return "2.71828182845904";
            if (e->text == "args") return "args";
            if (options_.resolveIdentifier) if (auto r = options_.resolveIdentifier(e->text)) return *r;
            auto dot = e->text.find('.');
            std::string ns = dot == std::string::npos ? "" : e->text.substr(0, dot);
            if (isNamespace(ns, {"t", "temp"}) || isNamespace(ns, {"v", "variable"})) {
                const std::string tbl = isNamespace(ns, {"t", "temp"}) ? options_.tempTable : options_.variableTable;
                const auto parts = splitLowerKeyParts(e->text.substr(dot + 1));
                if (parts.size() == 1) return "(" + tbl + "[" + luaQuote(parts[0]) + "] or 0)";
                // Nested Molang Struct: stored as nested Lua tables (v.location.x -> v["location"]["x"]).
                return nestedFieldReadLua(tbl, parts);
            }
            if (isNamespace(ns, {"query", "q"})) return "((__ysm_query or {})[" + luaQuote(e->text.substr(dot + 1)) + "] or 0)";
            return "(" + options_.variableTable + "[" + luaQuote(e->text) + "] or 0)";
        }
        case ExprKind::Unary: {
            std::string sub = emit(e->children[0], 6);
            if (e->text == "!") return options_.optLevel <= 0
                ? "((not " + emitCondition(e->children[0]) + ") and 1 or 0)"
                : "(" + emitCondition(e) + " and 1 or 0)";
            if (e->text == "-") return (options_.optLevel >= 1 && isKnownNumeric(e->children[0])) ? "(-" + sub + ")" : "(-(tonumber(" + sub + ") or 0))";
            return "(" + sub + ")"; // Lua 5.2 has no unary '+' operator
        }
        case ExprKind::Binary: {
            if (e->text == "??") {
                // Nil-coalescing must read raw table slots: emit() wraps variable reads in `(v[k] or 0)`
                // which is never nil and would make `v.x ?? default` always return 0 when unset.
                const auto& lhs = e->children[0];
                std::string leftExpr;
                if (lhs && lhs->kind == ExprKind::Identifier) {
                    auto dot = lhs->text.find('.');
                    std::string ns = dot == std::string::npos ? "" : lhs->text.substr(0, dot);
                    std::string key = dot == std::string::npos ? lhs->text : lhs->text.substr(dot + 1);
                    std::string tbl;
                    if (isNamespace(ns, {"v", "variable"})) tbl = options_.variableTable;
                    else if (isNamespace(ns, {"t", "temp"})) tbl = options_.tempTable;
                    if (!tbl.empty()) {
                        const auto parts = splitLowerKeyParts(key);
                        if (parts.size() <= 1) {
                            leftExpr = tbl + "[" + luaQuote(parts[0]) + "]";
                        } else {
                            // Nested v.a.b ?? def: walk raw tables without substituting 0 so an unset
                            // leaf (or missing intermediate table) stays nil and selects the default.
                            leftExpr = "(function() local __o = " + tbl + "; ";
                            for (size_t i = 0; i < parts.size(); ++i) {
                                leftExpr += "if type(__o) ~= \"table\" then return nil end; __o = __o[" + luaQuote(parts[i]) + "]; ";
                            }
                            leftExpr += "return __o end)()";
                        }
                    }
                }
                if (leftExpr.empty()) leftExpr = emit(lhs);
                return "(function() local __l = " + leftExpr + "; if __l ~= nil then return __l else return " + emit(e->children[1]) + " end end)()";
            }
            if (e->text == "->") return "(function() local __lhs = (" + emit(e->children[0]) + "); if type(__lhs) ~= \"number\" or __lhs == 0 then return 0 end; return (" + emit(e->children[1]) + ") or 0 end)()";
            int prec = luaPrecedence(e->text);
            if (e->text == "&&" || e->text == "||") {
                if (options_.optLevel <= 0) {
                    const char* joiner = (e->text == "&&") ? " and " : " or ";
                    return "(((" + emitCondition(e->children[0]) + ") " + joiner + " (" + emitCondition(e->children[1]) + ")) and 1 or 0)";
                }
                return "(" + emitCondition(e) + " and 1 or 0)";
            }
            std::string op = e->text == "**" ? "^" : (e->text == "!=" ? "~=" : e->text);
            bool relational = e->text == "<" || e->text == ">" || e->text == "<=" || e->text == ">=";
            std::string l = emit(e->children[0], prec);
            std::string r = emit(e->children[1], prec + (e->text == "**" ? 0 : 1));
            if (relational || (e->text != "==" && e->text != "!=")) {
                if (options_.optLevel < 1 || !isKnownNumeric(e->children[0])) l = "(tonumber(" + l + ") or 0)";
                if (options_.optLevel < 1 || !isKnownNumeric(e->children[1])) r = "(tonumber(" + r + ") or 0)";
            }
            std::string s = "(" + l + " " + op + " " + r + ")";
            if (relational || e->text == "==" || e->text == "!=")
                return "(" + s + " and 1 or 0)";
            return s;
        }
        case ExprKind::Ternary: {
            if (e->children.size() == 2) {
                // Value-position shorthand `cond ? value` (implicit `else 0`): must return the branch
                // value, not discard it into `local _` and return 0. Statement-position `cond ? stmt`
                // is handled separately in emitStatements for side effects only.
                return "(function() if " + emitCondition(e->children[0]) + " then\n" + emitBranch(e->children[1]) +
                       "else\n  return 0;\nend end)()";
            }
            if (options_.optLevel >= 2 && isKnownNumeric(e->children[1]) && isKnownNumeric(e->children[2])) {
                return "(" + emitCondition(e->children[0]) + " and (" + emit(e->children[1]) + ") or (" + emit(e->children[2]) + "))";
            }
            return "(function() if " + emitCondition(e->children[0]) + " then\n" + emitBranch(e->children[1]) + "else\n" + emitBranch(e->children[2]) + "end end)()";
        }
        case ExprKind::Call: return emitCall(e);
        case ExprKind::Index: {
            std::string base = emit(e->children[0]);
            std::string idx = emit(e->children[1]);
            if (e->children[0]->kind == ExprKind::Identifier && e->children[0]->text == "args") return "args[" + idx + "]";
            return "(function() local __arr = (" + base + "); if type(__arr) ~= \"table\" then return 0 end; local __i = math.floor(tonumber(" + idx + ") or 0); if __i < 0 then __i = 0 end; local __n = #__arr; if __n > 0 then __i = __i % __n end; local __v = __arr[__i + 1]; if __v == nil then return 0 end; return __v end)()";
        }
        case ExprKind::Member:
            return nestedFieldReadLua("(" + emit(e->children[0]) + ")", {e->text});
        case ExprKind::Assign: {
            const std::string op = e->text == "=" ? std::string("=") : std::string(1, e->text[0]);
            return emitAssignValue(e->children[0], emit(e->children[1]), op);
        }
        case ExprKind::Block:
            return "(function()\n" + emitStatements(e->body, true) + "end)()";
    }
    return "0";
}

MolangValueType classifyExprType(const ExprPtr& e) {
    if (!e) return MolangValueType::Unknown;
    switch (e->kind) {
        case ExprKind::Number: return MolangValueType::Number;
        case ExprKind::String: return MolangValueType::String;
        case ExprKind::Identifier: {
            if (e->text == "true" || e->text == "false") return MolangValueType::Boolean;
            if (e->text == "args") return MolangValueType::Array;
            return MolangValueType::Unknown; // Molang variables are dynamically typed (number/struct/array)
        }
        case ExprKind::Index: return MolangValueType::Unknown;
        case ExprKind::Call:
            if (!e->children.empty() && e->children[0]->kind == ExprKind::Identifier) {
                const std::string& n = e->children[0]->text;
                if (n == "loop" || n == "for_each") return MolangValueType::Number;
                if (n.rfind("query.", 0) == 0 || n.rfind("q.", 0) == 0) return MolangValueType::Unknown;
            }
            return MolangValueType::Number;
        default: return MolangValueType::Number;
    }
}

namespace {
json exprJson(const ExprPtr& e) {
    if (!e) return nullptr;
    json j = {{"kind", static_cast<int>(e->kind)}};
    static const char* names[] = {"number","string","identifier","unary","binary","call","ternary","index","member","block","assign"};
    j["type"] = names[static_cast<int>(e->kind)];
    if (e->kind == ExprKind::Number) j["value"] = e->number;
    else if (!e->text.empty()) j["text"] = e->text;
    if (!e->children.empty()) { j["args"] = json::array(); for (const auto& c : e->children) j["args"].push_back(exprJson(c)); }
    if (!e->body.empty()) { j["body"] = json::array(); for (const auto& st : e->body) {
        json sj = {{"kind", st->kind == StmtKind::Assign ? "assign" : (st->kind == StmtKind::Return ? "return" : "expr")}, {"op", st->op}, {"rhs", exprJson(st->rhs)}};
        if (st->lhs) sj["lhs"] = exprJson(st->lhs);
        j["body"].push_back(sj);
    } }
    return j;
}
json stmtJson(const StmtPtr& s) {
    if (!s) return nullptr;
    const char* k = s->kind == StmtKind::Assign ? "assign" : (s->kind == StmtKind::Return ? "return" : (s->kind == StmtKind::Break ? "break" : (s->kind == StmtKind::Continue ? "continue" : "expr")));
    json j = {{"type", k}}; if (s->lhs) j["lhs"] = exprJson(s->lhs); if (s->rhs) j["rhs"] = exprJson(s->rhs);
    if (!s->op.empty()) j["op"] = s->op; return j;
}
}

json programToJson(const Program& program) {
    json arr = json::array(); for (const auto& s : program.statements) arr.push_back(stmtJson(s)); return arr;
}

MolangResult compileMolang(std::string_view source, const SemanticOptions& semOpts,
                           const LuaGenOptions& luaOpts, MolangOutputMode mode) {
    MolangResult r;
    QueryLayer defaultQueries(semOpts.strictQueries);
    SemanticOptions sem = semOpts;
    if (!sem.isKnownQuery) sem.isKnownQuery = [&defaultQueries](const std::string& n) { return defaultQueries.isKnown(n); };
    LuaGenOptions lopts = luaOpts;
    if (!lopts.resolveIdentifier || !lopts.resolveCall) {
        auto ql = defaultQueries.luaOptions();
        if (!lopts.resolveIdentifier) lopts.resolveIdentifier = ql.resolveIdentifier;
        if (!lopts.resolveCall) lopts.resolveCall = ql.resolveCall;
    }
    Lexer lex(source);
    auto tokens = lex.tokenize(r.diagnostics);
    Parser parser(std::move(tokens));
    r.program = parser.parse(r.diagnostics);
    if (!hasErrors(r.diagnostics)) SemanticAnalyzer(sem).analyze(r.program, r.diagnostics);
    if (!hasErrors(r.diagnostics)) {
        LuaGenerator gen(lopts);
        if (mode == MolangOutputMode::Expression && r.program.statements.size() == 1 &&
            r.program.statements[0]->kind == StmtKind::Expr)
            r.lua = gen.generateExpression(r.program.statements[0]->rhs);
        else r.lua = gen.generateProgram(r.program);
    }
    applyConversionFidelityTags(r.diagnostics);
    return r;
}

} // namespace ysm2f
