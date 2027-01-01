// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "common.hpp"

namespace ysm2f {

enum class TokenKind {
    Identifier, Number, String,
    LParen, RParen, LBracket, RBracket, LBrace, RBrace,
    Comma, Semicolon, Dot,
    Plus, Minus, Star, Slash, Percent, Power,
    Bang, Less, Greater, LessEq, GreaterEq, Eq, Assign, NotEq,
    And, Or, Question, Colon,
    PlusEq, MinusEq, MulEq, DivEq, Nullish,
    Arrow, End
};

struct Token {
    TokenKind kind = TokenKind::End;
    std::string text;
    double number = 0.0;
    SourcePos pos{};
};

class Lexer {
public:
    explicit Lexer(std::string_view source);
    std::vector<Token> tokenize(std::vector<Diagnostic>& diagnostics);
private:
    std::string_view source_;
    std::size_t pos_ = 0;
    std::size_t line_ = 1;
    std::size_t col_ = 1;
    char peek(std::size_t n = 0) const;
    char advance();
    void skipWhitespaceAndComments(std::vector<Diagnostic>& diagnostics);
};

struct Stmt;
struct Expr;
using StmtPtr = std::shared_ptr<Stmt>;
using ExprPtr = std::shared_ptr<Expr>;
enum class ExprKind { Number, String, Identifier, Unary, Binary, Call, Ternary, Index, Member, Block, Assign };
struct Expr {
    ExprKind kind = ExprKind::Number;
    SourcePos pos{};
    double number = 0.0;
    std::string text; // identifier, operator, member name, or string value
    std::vector<ExprPtr> children;
    std::vector<StmtPtr> body; // for Block
};

enum class StmtKind { Expr, Assign, Return, Break, Continue };
struct Stmt {
    StmtKind kind = StmtKind::Expr;
    SourcePos pos{};
    std::string op; // assignment operator for Assign
    ExprPtr lhs;
    ExprPtr rhs;
};

struct Program {
    std::vector<StmtPtr> statements;
};

class Parser {
public:
    explicit Parser(std::vector<Token> tokens);
    Program parse(std::vector<Diagnostic>& diagnostics);
private:
    std::vector<Token> tokens_;
    std::size_t pos_ = 0;
    const Token& peek(std::size_t n = 0) const;
    bool match(TokenKind kind);
    Token consume(TokenKind kind, const char* what, std::vector<Diagnostic>& diags);
    StmtPtr parseStatement(std::vector<Diagnostic>& diags);
    ExprPtr parseExpression(std::vector<Diagnostic>& diags);
    ExprPtr parseNullish(std::vector<Diagnostic>& diags);
    ExprPtr parseTernary(std::vector<Diagnostic>& diags);
    ExprPtr parseBranchValue(std::vector<Diagnostic>& diags);
    ExprPtr parseOr(std::vector<Diagnostic>& diags);
    ExprPtr parseAnd(std::vector<Diagnostic>& diags);
    ExprPtr parseArrow(std::vector<Diagnostic>& diags);
    ExprPtr parseEquality(std::vector<Diagnostic>& diags);
    ExprPtr parseComparison(std::vector<Diagnostic>& diags);
    ExprPtr parseTerm(std::vector<Diagnostic>& diags);
    ExprPtr parseFactor(std::vector<Diagnostic>& diags);
    ExprPtr parsePower(std::vector<Diagnostic>& diags);
    ExprPtr parseUnary(std::vector<Diagnostic>& diags);
    ExprPtr parsePostfix(std::vector<Diagnostic>& diags);
    ExprPtr parsePrimary(std::vector<Diagnostic>& diags);
    ExprPtr makeBinary(const Token& op, ExprPtr lhs, ExprPtr rhs);
};

// Molang value categories and their Figura Lua representation rules:
    //  - Number / Boolean: Lua number (booleans are 0/1; Molang truthiness is ~= 0).
    //  - String: Lua string; Resource Reference (where used) degrades to a Lua string resource id.
    //  - Array: dense 1-based Lua sequence table; Index floors index, clamps negatives to 0 and wraps
    //    index >= length modulo length (empty/non-table reads yield 0); for_each iterates with ipairs (1..n order).
    //  - Struct: Lua table of lowercased string keys. v.a.b / t.a.b nest as v["a"]["b"] (auto-vivified on
    //    write, missing/non-table path reads 0, variable '=' assignment shallow-copies tables by value).
    //  - Actor Reference: Figura has no general entity Actor Reference object; represented as a numeric
    //    handle/id (0 = null). '->' short-circuits to 0 for null/0/non-number LHS WITHOUT evaluating RHS,
    //    and otherwise evaluates RHS in the current entity context (Warning normally, Error when strictMolang).
    enum class MolangValueType { Number, Boolean, String, Array, Struct, ActorRef, ResourceRef, Unknown };
    MolangValueType classifyExprType(const ExprPtr& expr);

    struct SemanticOptions {
    bool strictMolang = false; // strict mode rejects lossy Actor Reference '->' degradation
    bool strictQueries = false;
    bool allowUnknownFunctions = false;
    std::function<bool(const std::string& name)> isKnownQuery;
};

class SemanticAnalyzer {
public:
    explicit SemanticAnalyzer(SemanticOptions options = {});
    void analyze(const Program& program, std::vector<Diagnostic>& diagnostics);
private:
    SemanticOptions options_;
    int loopDepth_ = 0;
    void checkStmt(const StmtPtr& stmt, std::vector<Diagnostic>& diags);
    void checkExpr(const ExprPtr& expr, bool isAssignTarget, std::vector<Diagnostic>& diags);
    void checkAssignable(const ExprPtr& expr, std::vector<Diagnostic>& diags);
    void checkCall(const ExprPtr& expr, std::vector<Diagnostic>& diags);
    bool warnedArrow_ = false;
};

struct LuaGenOptions {
    // Return a Lua expression for a bare or qualified Molang identifier (including v.*, q.*).
    // std::nullopt falls back to built-in variable-table conventions.
    std::function<std::optional<std::string>(const std::string&)> resolveIdentifier;
    // Return a Lua expression for a function call; callee is normalized without namespace-only suffix.
    std::function<std::optional<std::string>(const std::string&, const std::vector<ExprPtr>&)> resolveCall;
    std::string tempTable = "t";
    std::string variableTable = "v";
    // Optimization tier (0=none, 1=local fold/cond, 2=+numeric ternary & same-tick/frame memo, 3=+aggressive inline/throttle).
    int optLevel = 2;
};

class LuaGenerator {
public:
    explicit LuaGenerator(LuaGenOptions options = {});
    std::string generateExpression(const ExprPtr& expr);
    std::string generateProgram(const Program& program);
    std::string generateCondition(const ExprPtr& expr);
    std::string generateProgramCondition(const Program& program);
    std::string generateChunk(const Program& program);
private:
    LuaGenOptions options_;
    std::vector<int> loopIds_;
    int nextLabel_ = 1;
    std::string emit(const ExprPtr& expr, int parentPrec = 0);
    std::string emitLValue(const ExprPtr& expr);
    std::string emitAssignValue(const ExprPtr& lhs, const std::string& rhsExpr, const std::string& op);
    std::string emitStatements(const std::vector<StmtPtr>& stmts, bool defaultZeroReturn);
    std::string emitBranch(const ExprPtr& expr);
    std::string emitCondition(const ExprPtr& expr);
    std::string emitCall(const ExprPtr& expr);
    std::string normalizeName(const std::string& raw) const;
};

struct MolangResult {
    Program program;
    std::string lua;
    std::vector<Diagnostic> diagnostics;
    bool ok() const { return !hasErrors(diagnostics); }
};

enum class MolangOutputMode { Expression, StatementBlock };

json programToJson(const Program& program);

MolangResult compileMolang(std::string_view source,
                           const SemanticOptions& semOpts = {},
                           const LuaGenOptions& luaOpts = {},
                           MolangOutputMode mode = MolangOutputMode::Expression);

} // namespace ysm2f
