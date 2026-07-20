#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/checker/checker.hpp"
#include "lang/eval/evaluator.hpp"
#include "lang/eval/intrinsic_registry.hpp"
#include "lang/eval/value.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/meta/dsl_expander.hpp"
#include "lang/module/module_loader.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"
#include "support/temp_module_graph.hpp"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <set>

using namespace elysc;

TEST(CheckerSupport, TempModuleGraphUsesUniqueOwnedRoot)
{
    const auto stale_root = std::filesystem::temp_directory_path() /
                            ("elysc_fixture_smoke_" + std::to_string(::getpid()) + "_0");
    std::filesystem::create_directory(stale_root);

    std::filesystem::path first_root;
    {
        test::TempModuleGraph first{"fixture_smoke"};
        test::TempModuleGraph second{"fixture_smoke"};
        first_root = first.root();
        EXPECT_NE(first.root(), stale_root);
        EXPECT_NE(first.root(), second.root());
        first.write("App.Core", "module App.Core\n");
        EXPECT_TRUE(std::filesystem::exists(first.root() / "App" / "Core.ely"));
        EXPECT_FALSE(std::filesystem::exists(second.root() / "App" / "Core.ely"));
    }

    EXPECT_FALSE(std::filesystem::exists(first_root));
    EXPECT_TRUE(std::filesystem::exists(stale_root));
    std::error_code error;
    std::filesystem::remove_all(stale_root, error);
}

static ast::NodePtr parse_macro_test_program(std::string_view source, DiagnosticEngine& diag)
{
    SourceManager manager{std::string{source}, "<macro-test>"};
    Lexer lexer{manager, diag};
    Parser parser{lexer, diag};
    return parser.parse_program();
}

// ── Helpers ───────────────────────────────────────────────────────────────────

struct CheckHarness
{
    SourceManager sm;
    DiagnosticEngine diag;

    explicit CheckHarness(std::string_view src) : sm{std::string{src}} {}

    bool run()
    {
        Lexer lex{sm, diag};
        Parser p{lex, diag};
        auto prog = p.parse_program();
        if (diag.has_errors()) return false;
        TypeChecker checker{diag};
        return checker.check(prog);
    }

    [[nodiscard]] bool has_errors() const { return diag.has_errors(); }
    [[nodiscard]] std::size_t error_count() const { return diag.error_count(); }
};

static bool check_ok(std::string_view src)
{
    CheckHarness h{src};
    bool r = h.run();
    EXPECT_FALSE(h.has_errors()) << "unexpected type error(s) for: " << src;
    return r;
}

static bool check_err(std::string_view src)
{
    CheckHarness h{src};
    h.run();
    EXPECT_TRUE(h.has_errors()) << "expected type error for: " << src;
    return h.has_errors();
}

static bool check_err_with_limits(std::string_view src, SharedExecutionLimits limits)
{
    SourceManager sm{std::string{src}, "<input>", limits};
    DiagnosticEngine diag{limits};
    Lexer lex{sm, diag};
    Parser p{lex, diag, limits};
    auto prog = p.parse_program();
    if (!diag.has_errors())
    {
        TypeChecker checker{diag, limits};
        const bool checked = checker.check(prog);
        (void)checked;
    }
    EXPECT_TRUE(diag.has_errors()) << "expected type error for: " << src;
    return diag.has_errors();
}

static bool check_ok_with_std_modules(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);

    EXPECT_TRUE(checked);
    EXPECT_FALSE(diag.has_errors()) << "unexpected type error(s) for: " << src;
    return checked && !diag.has_errors();
}

static bool check_err_with_std_modules(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    (void)checker.check(prog);

    EXPECT_TRUE(diag.has_errors()) << "expected type error for: " << src;
    return diag.has_errors();
}

static CheckHarness check_harness(std::string_view src)
{
    CheckHarness h{src};
    h.run();
    return h;
}

static bool check_err_with_core_export(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    auto module_env = Environment::make_root();
    module_env->define_value_entity("x", Value::from_int(2));
    registry.register_module("App.Core", module_env, {"x"});

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);
    (void)checked;

    EXPECT_TRUE(diag.has_errors()) << "expected type error for: " << src;
    return diag.has_errors();
}

static bool check_ok_with_core_export(std::string_view src)
{
    SourceManager sm{std::string{src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    auto module_env = Environment::make_root();
    module_env->define_value_entity("x", Value::from_int(2));
    registry.register_module("App.Core", module_env, {"x"});

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);

    EXPECT_TRUE(checked);
    EXPECT_FALSE(diag.has_errors()) << "unexpected type error(s) for: " << src;
    return checked && !diag.has_errors();
}

static bool check_with_module_file(std::string_view module_src, std::string_view main_src)
{
    test::TempModuleGraph files{"checker_import_file"};
    files.write("App.Core", module_src);

    SourceManager sm{std::string{main_src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    registry.add_search_path(files.root().string());

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);
    return checked && !diag.has_errors();
}

static bool check_with_macro_module_file(std::string_view module_src, std::string_view main_src)
{
    test::TempModuleGraph files{"checker_macro_import_file"};
    {
        std::ofstream manifest{files.root() / "package.lang"};
        manifest << "package App\n";
    }
    files.write("App.Macros", module_src);

    SourceManager sm{std::string{main_src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    registry.add_search_path(files.root().string());

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);
    EXPECT_TRUE(checked);
    EXPECT_FALSE(diag.has_errors()) << "unexpected type error(s) for: " << main_src;
    return checked && !diag.has_errors();
}

static bool check_with_macro_package_manifest_module_file(std::string_view manifest_src,
                                                          std::string_view module_src,
                                                          std::string_view main_src)
{
    test::TempModuleGraph files{"checker_macro_package_manifest_file"};
    {
        std::ofstream manifest{files.root() / "package.lang"};
        manifest << manifest_src;
    }
    files.write("App.Macros", module_src);

    SourceManager sm{std::string{main_src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    registry.add_search_path(files.root().string());

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);
    return checked && !diag.has_errors();
}

static bool check_with_package_module_file(std::string_view module_src, std::string_view main_src)
{
    test::TempModuleGraph files{"checker_package_import_file"};
    {
        std::ofstream manifest{files.root() / "package.lang"};
        manifest << "package App\nversion \"0.1.0\"\n";
    }
    files.write("App.Core", module_src);

    SourceManager sm{std::string{main_src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    registry.set_current_package_root(files.root().string());

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);
    return checked && !diag.has_errors();
}

static bool check_with_cross_package_module_file(std::string_view module_src,
                                                 std::string_view main_src)
{
    namespace fs = std::filesystem;
    test::TempModuleGraph files{"checker_cross_package_import_file"};
    auto root = files.root();
    fs::create_directories(root / "pkg_main");
    fs::create_directories(root / "pkg_lib" / "App");
    {
        std::ofstream manifest{root / "pkg_main" / "package.lang"};
        manifest << "package MainApp\n";
    }
    {
        std::ofstream manifest{root / "pkg_lib" / "package.lang"};
        manifest << "package LibApp\n";
    }
    {
        std::ofstream out{root / "pkg_lib" / "App" / "Core.ely"};
        out << module_src;
    }

    SourceManager sm{std::string{main_src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    registry.add_search_path((root / "pkg_lib").string());
    registry.set_current_package_root((root / "pkg_main").string());

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);
    return checked && !diag.has_errors();
}

static bool check_with_package_manifest_module_file(std::string_view manifest_src,
                                                    std::string_view module_src,
                                                    std::string_view main_src)
{
    test::TempModuleGraph files{"checker_package_manifest_import_file"};
    {
        std::ofstream manifest{files.root() / "package.lang"};
        manifest << manifest_src;
    }
    files.write("App.Core", module_src);

    SourceManager sm{std::string{main_src}};
    DiagnosticEngine diag;
    Lexer lex{sm, diag};
    Parser p{lex, diag};
    auto prog = p.parse_program();

    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    registry.set_current_package_root(files.root().string());

    TypeChecker checker{diag};
    checker.set_module_registry(&registry);
    bool checked = checker.check(prog);
    return checked && !diag.has_errors();
}

// ── TypeInfo unit tests ───────────────────────────────────────────────────────

TEST(TypeInfo, Scalar)
{
    EXPECT_EQ(TypeInfo::int_().to_string(), "Int");
    EXPECT_EQ(TypeInfo::float_().to_string(), "Float");
    EXPECT_EQ(TypeInfo::bool_().to_string(), "Bool");
    EXPECT_EQ(TypeInfo::string_().to_string(), "String");
    EXPECT_EQ(TypeInfo::nil().to_string(), "Nil");
    EXPECT_EQ(TypeInfo::unknown().to_string(), "_");
}

TEST(TypeInfo, Optional)
{
    auto t = TypeInfo::optional(TypeInfo::int_());
    EXPECT_EQ(t.to_string(), "Int?");
    EXPECT_TRUE(t.is_optional());
    EXPECT_EQ(t.inner(), TypeInfo::int_());
}

TEST(TypeInfo, Union)
{
    auto t = TypeInfo::union_(TypeInfo::int_(), TypeInfo::string_());
    EXPECT_EQ(t.to_string(), "Int | String");
    EXPECT_TRUE(t.is_union());
    EXPECT_EQ(t.left(), TypeInfo::int_());
    EXPECT_EQ(t.right(), TypeInfo::string_());
}

TEST(TypeInfo, Throwable)
{
    auto t = TypeInfo::throwable(TypeInfo::int_(), TypeInfo::named("IOError"));
    EXPECT_EQ(t.to_string(), "Int?IOError");
    EXPECT_TRUE(t.is_throwable());
}

TEST(TypeInfo, Func)
{
    std::vector<TypeInfo> params = {TypeInfo::int_(), TypeInfo::string_()};
    auto t = TypeInfo::func(params, TypeInfo::bool_());
    EXPECT_EQ(t.to_string(), "(Int, String) -> Bool");
}

TEST(TypeInfo, NestedOptional)
{
    auto t = TypeInfo::optional(TypeInfo::optional(TypeInfo::int_()));
    EXPECT_EQ(t.to_string(), "Int??");
}

TEST(TypeInfo, Dict)
{
    auto t = TypeInfo::dict(TypeInfo::string_(), TypeInfo::int_());
    EXPECT_EQ(t.to_string(), "[String Int]");
}

TEST(Checker, BuiltinSignatures)
{
    check_ok("let s : String = toString(42)");
    check_ok("let i : Int? = toInt(\"123\")");
    check_ok("let f : Float? = toFloat(\"1.25\")");
    check_ok("let b : Bool = isInt(1)");
    check_ok("let n : Int = length(\"abc\")");
    check_ok("let e : (String?)?IOError = env(\"HOME\")");
    check_ok("let e : String?IOError = envOr(\"MISSING\", \"fallback\")");
    check_err("let n : Int = toString(42)");
    check_err("let n : Int = toInt(\"123\")");
    check_err("let n : Int = env(\"HOME\")");
}

TEST(CheckerLimits, RecursionLimitReportsDiagnostic)
{
    auto limits = std::make_shared<ExecutionLimits>();
    limits->checker_recursion = 4;
    limits->parser_recursion = 64;
    EXPECT_TRUE(
        check_err_with_limits("let x = if true { if true { if true { if true { if true { 1 } else "
                              "{ 0 } } else { 0 } } else { 0 } } else { 0 } } else { 0 }",
                              limits));
}

TEST(Checker, PathAndEnvPhase1)
{
    check_ok("let p : Path = '.' / 'src'");
    check_ok("let p : Path = '~/Documents' / \"Project\"");
    check_ok("let p : Path = \"root\" / 'child'");
    check_ok("let e : String? = $HOME");
    check_err("let p : Path = 'root' + 'child'");
}

TEST(Checker, ProcessResultAndIOErrorPhase2)
{
    check_ok("let r = processResult(\"out\", \"err\", 3); let c : Int = r.code");
    check_ok("let r = processResult(\"out\", \"err\", 3); let s : String = r.stdout");
    check_ok("let e = ioError(\"missing\", 2, 'file'); let m : String = e.message");
    check_ok("let e = ioError(\"missing\", 2, 'file'); let p : Path? = e.path");
    check_ok("let x : String?IOError = failIO(\"missing\")");
    check_ok("let x : String = failIO(\"missing\") catch IOError e { e.message }");
    check_err("let r = processResult(\"out\", \"err\", 3); let bad : String = r.code");
    check_err("let x : Int = failIO(\"missing\")");
}

TEST(Checker, FilesystemQueriesPhase3)
{
    check_ok("let p : Path?IOError = pwd()");
    check_ok("let p : Path? = try? pwd()");
    check_ok("let b : Bool?IOError = exists('.')");
    check_ok("let b : Bool?IOError = isFile('.')");
    check_ok("let b : Bool?IOError = isDir('.')");
    check_err("let p : Path = pwd()");
    check_err("let b : Bool = exists(1)");
    check_err("let n : Int = isDir('.')");
}

TEST(Checker, FilesystemEffectsPhase4)
{
    check_ok("let xs : *Path?IOError = ls('.')");
    check_ok("let xs : *Path = try! ls('.')");
    check_ok("let s : String?IOError = cat(('.', './README.md'))");
    check_ok("let s : String?IOError = cat('.', './README.md')");
    check_ok("let p : Path?IOError = mkdir('./tmp', true)");
    check_ok("let p : Path?IOError = cd('.')");
    check_err("let xs : *Path = ls('.')");
    check_err("let s : String = cat(('.', './README.md'))");
    check_err("let s : String?IOError = cat((1, 2))");
    check_err("let s : String?IOError = cat('.', 2)");
    check_err("let p : Path?IOError = mkdir('./tmp')");
    check_err("let p : Path?IOError = cd(1)");
}

TEST(Checker, ProcessExecutionPhase5)
{
    check_ok("let r : ProcessResult?IOError = run(\"printf hi\")");
    check_ok("let r = try! run(\"printf hi\"); let c : Int = r.code");
    check_ok("let xs : *String?IOError = grep(\"needle\", '.')");
    check_ok("let xs : *String = try! grep(\"needle\", '.')");
    check_err("let r : ProcessResult = run(\"printf hi\")");
    check_err("let r : ProcessResult?IOError = run(1)");
    check_err("let xs : *String?IOError = grep(1, '.')");
    check_err("let xs : *String?IOError = grep(\"needle\", 1)");
}

TEST(Checker, QueryPipelineHelpersPhase6)
{
    check_ok("let xs = flatMap((1, 2), { x -> (x, x + 10) })");
    check_ok("let xs = sort((3, 1, 2), { a, b -> a < b })");
    check_ok("let xs = sortBy(((.name \"Bob\"), (.name \"Amy\")), { x -> x.name })");
    check_ok("let xs = (3, 1, 2) |> sort");
    check_ok("let xs = groupBy((1, 2, 3), { x -> x < 3 })");
    check_ok("let xs = zip((1, 2), (3, 4))");
    check_ok("let xs = take((1, 2, 3), 2)");
    check_ok("let xs = drop((1, 2, 3), 1)");
    check_ok("let n = forEach((1, 2), { x -> x })");
    check_err("let xs = take((1, 2, 3), \"two\")");
    check_err("let xs = drop((1, 2, 3), \"one\")");
}

TEST(Checker, StandardLibraryModulesPhase7)
{
    check_ok_with_std_modules("import Core as Core; let s : String = Core.toString(42)");
    check_ok_with_std_modules("import Core as Core; let n : Int = Core.count((1, 2, 3))");
    check_ok_with_std_modules("import OS as OS; let p : Path?IOError = OS.pwd()");
    check_ok_with_std_modules("import OS.ls; let xs : *Path?IOError = ls('.')");
    check_ok_with_std_modules(
        "import OS.Shell as Shell; let r : ProcessResult?IOError = Shell.run(\"printf hi\")");
    check_ok_with_std_modules(
        "import Collections.Query as Query; let xs = Query.take((1, 2, 3), 2)");
    check_ok_with_std_modules(
        "import Collections.Query as Query; let xs = Query.drop((1, 2, 3), 1)");
    check_ok_with_std_modules(
        "import Collections.Query as Query; let xs : *Int = Query.map((1, 2, 3), { x -> x + 1 })");
    check_ok_with_std_modules(
        "import Collections.Query as Query; let x : Int? = Query.first((1, 2, 3))");
    check_err_with_std_modules(
        "import Collections.Query as Query; let xs = Query.take((1, 2, 3), \"two\")");
    check_err_with_std_modules("import OS.pwd; let p : Path = pwd()");
}

TEST(Checker, StandardDslExpansionPhase8)
{
    check_ok("let r : ProcessResult?IOError = #shell {: printf hi :}");
    check_ok("let xs = #query {: from x in 1...3 where x > 1 select x + 1 :}");
    check_ok("let users = ((.name \"Amy\", .age 19), (.name \"Bob\", .age 17));"
             "let xs = #query {:\n from u in users\n where u.age > 18\n select u.name\n order by "
             "u.name\n:}");
    check_ok(
        "let users = ((.name \"Amy\", .age 19), (.name \"Bob\", .age 17));"
        "let xs = #query {: from u in users where u.age > 18 select u.name order by u.name :}");
    check_ok("let first = if true { let xs = #query {: from x in 1...3 select x :}; at(xs, 0) }"
             " else { 0 }");
}

TEST(Checker, UseExpressionAliasChecksExpandedCall)
{
    check_ok("use max(x : Int, y : Int) = if x > y { x } else { y }; let n : Int = max(4, 9)");
    check_err("use id(x : Int) = x; id(\"bad\")");
    check_err("use id(x : Int) = x; id(1, 2)");
}

TEST(Checker, MalformedRegisteredDslReportsExpansionDiagnosticPhase8)
{
    auto h = check_harness("let xs = #query {: from x in 1...3 where x > 1 :}");
    ASSERT_TRUE(h.has_errors());
    ASSERT_FALSE(h.diag.diagnostics().empty());
    EXPECT_EQ(h.diag.diagnostics().front().message,
              "parser DSL '#query' did not match grammar 'from $binding:ident in "
              "$source:expr [where $predicate:expr] select $projection:expr [order "
              "by $order:expr] [take $take:expr] [drop $drop:expr]'");
}

TEST(Checker, StandardMacroRegistryLoadsSourceDefinedParserDslsPhase8)
{
    DiagnosticEngine diag;
    auto registry = load_standard_macro_registry(diag);

    const auto* shell = registry.find_parser_dsl("shell");
    ASSERT_NE(shell, nullptr);
    EXPECT_EQ(shell->capture, "all");
    EXPECT_EQ(shell->emit_template, "quote { run(@{tokens:string}) }");

    const auto* query = registry.find_parser_dsl("query");
    ASSERT_NE(query, nullptr);
    EXPECT_EQ(query->grammar, "from $binding:ident in $source:expr [where $predicate:expr] select "
                              "$projection:expr [order by $order:expr] [take $take:expr] [drop "
                              "$drop:expr]");
    EXPECT_FALSE(query->emit_input_template.empty());
    EXPECT_FALSE(query->emit_steps.empty());
    EXPECT_FALSE(query->emit_template.empty());

    const auto* command = registry.find_decorator("command");
    ASSERT_NE(command, nullptr);
    EXPECT_TRUE(command->emit_template.empty());
    EXPECT_FALSE(diag.has_errors());
}

TEST(Checker, TokenStreamApiPhase8)
{
    std::vector<ast::DslToken> tokens{
        {TokenKind::Identifier, "from", SourceSpan{}},
        {TokenKind::Identifier, "x", SourceSpan{}},
        {TokenKind::Identifier, "select", SourceSpan{}},
    };
    TokenStream stream{tokens};

    ASSERT_TRUE(stream.peek().has_value());
    EXPECT_EQ(stream.peek()->text, "from");
    auto checkpoint = stream.checkpoint();
    EXPECT_TRUE(stream.match_text("from"));
    auto ident = stream.expect(TokenKind::Identifier);
    ASSERT_TRUE(ident.has_value());
    EXPECT_EQ(ident->text, "x");
    stream.restore(checkpoint);
    EXPECT_EQ(stream.next()->text, "from");
    EXPECT_TRUE(stream.match(TokenKind::Identifier).has_value());
    EXPECT_TRUE(stream.match_text("select"));
    EXPECT_TRUE(stream.at_end());
}

TEST(Checker, AstCategoryPredicatesPhase8)
{
    auto expr = check_harness("let x = 1");
    ASSERT_FALSE(expr.has_errors());

    SourceManager expr_sm{"x + 1"};
    DiagnosticEngine expr_diag;
    Lexer expr_lexer{expr_sm, expr_diag};
    Parser expr_parser{expr_lexer, expr_diag};
    auto expr_node = expr_parser.parse_expr();
    ASSERT_TRUE(expr_node);
    EXPECT_TRUE(is_expr_node(*expr_node));
    EXPECT_FALSE(is_decl_node(*expr_node));

    SourceManager type_sm{"Int"};
    DiagnosticEngine type_diag;
    Lexer type_lexer{type_sm, type_diag};
    Parser type_parser{type_lexer, type_diag};
    auto type_node = type_parser.parse_type();
    ASSERT_TRUE(type_node);
    EXPECT_TRUE(is_type_node(*type_node));
    EXPECT_FALSE(is_expr_node(*type_node));

    SourceManager pat_sm{"name"};
    DiagnosticEngine pat_diag;
    Lexer pat_lexer{pat_sm, pat_diag};
    Parser pat_parser{pat_lexer, pat_diag};
    auto pat_node = pat_parser.parse_pattern();
    ASSERT_TRUE(pat_node);
    EXPECT_TRUE(is_pattern_node(*pat_node));
}

TEST(Checker, ParserDslTypeAndPatternContextsPhase8)
{
    SourceManager sm{"let x : #typeName {: Int :} = 1; let #binding {: y :} = 2; y"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    ParserDslMacro type_macro;
    type_macro.name = "typeName";
    type_macro.context = MacroContext::Type;
    type_macro.capture = "all";
    type_macro.emit_template = "@{tokens}";
    registry.register_parser_dsl(std::move(type_macro));

    ParserDslMacro pattern_macro;
    pattern_macro.name = "binding";
    pattern_macro.context = MacroContext::Pattern;
    pattern_macro.capture = "all";
    pattern_macro.emit_template = "@{tokens}";
    registry.register_parser_dsl(std::move(pattern_macro));
    expand_macros(*program, diag, registry);

    TypeChecker checker{diag};
    EXPECT_TRUE(checker.check(program));
    EXPECT_FALSE(diag.has_errors());
}

TEST(Checker, ParserDslDeclarationContextRejectsExpressionOutputPhase8)
{
    SourceManager sm{"#badDecl {: ignored :}"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    ParserDslMacro macro;
    macro.name = "badDecl";
    macro.context = MacroContext::Declaration;
    macro.capture = "all";
    macro.emit_template = "1 + 2";
    registry.register_parser_dsl(std::move(macro));
    expand_macros(*program, diag, registry);

    ASSERT_TRUE(diag.has_errors());
    ASSERT_FALSE(diag.diagnostics().empty());
    EXPECT_EQ(diag.diagnostics().front().message,
              "parser DSL '#badDecl' emitted a node that is invalid for declaration context");
}

TEST(Checker, ParserDslQuoteEmitTemplateMaterializesPhase8)
{
    SourceManager sm{"let value = #quoted {: ignored :}"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    ParserDslMacro macro;
    macro.name = "quoted";
    macro.context = MacroContext::Expression;
    macro.capture = "all";
    macro.emit_template = "quote { 40 + 2 }";
    registry.register_parser_dsl(std::move(macro));
    expand_macros(*program, diag, registry);

    ASSERT_FALSE(diag.has_errors());
    ASSERT_TRUE(program->is<ast::Block>());
    const auto& stmts = program->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    ASSERT_TRUE(stmts[0]->get<ast::LetDecl>().value);
    EXPECT_TRUE(stmts[0]->get<ast::LetDecl>().value->is<ast::BinExpr>());
}

TEST(Checker, ParserDslQuoteSpliceRequiresStaticExecutionPhase8)
{
    SourceManager sm{"let value = #quoted {: ignored :}"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    ParserDslMacro macro;
    macro.name = "quoted";
    macro.context = MacroContext::Expression;
    macro.capture = "all";
    macro.emit_template = "quote { splice(original) }";
    registry.register_parser_dsl(std::move(macro));
    expand_macros(*program, diag, registry);

    ASSERT_TRUE(diag.has_errors());
    ASSERT_FALSE(diag.diagnostics().empty());
    EXPECT_EQ(diag.diagnostics().front().message,
              "splice requires static AST execution and is not available in Phase 4");
}

TEST(Checker, QuoteSpliceEmitRequireMacroContextPhase8)
{
    auto quote = check_harness("let node = quote { x + 1 }");
    ASSERT_TRUE(quote.has_errors());
    ASSERT_FALSE(quote.diag.diagnostics().empty());
    EXPECT_EQ(quote.diag.diagnostics().front().message,
              "quote expression requires static macro expansion context");

    auto splice = check_harness("let node = splice(original)");
    ASSERT_TRUE(splice.has_errors());
    ASSERT_FALSE(splice.diag.diagnostics().empty());
    EXPECT_EQ(splice.diag.diagnostics().front().message,
              "splice expression requires surrounding quote context");

    auto emit = check_harness("let node = emit(decl)");
    ASSERT_TRUE(emit.has_errors());
    ASSERT_FALSE(emit.diag.diagnostics().empty());
    EXPECT_EQ(emit.diag.diagnostics().front().message,
              "emit expression requires static macro expansion context");
}

TEST(TypeInfo, TypeVar)
{
    auto t = TypeInfo::typevar("T0");
    EXPECT_TRUE(t.is_typevar());
    EXPECT_EQ(t.to_string(), "T0");
}

// ── Annotation checks ─────────────────────────────────────────────────────────

TEST(Checker, NoAnnotation_Int)
{
    check_ok("let x = 42");
}

TEST(Checker, DslBlockExpressionRequiresExpansion)
{
    auto h = check_harness("let x = #unknown {: from users :}");
    ASSERT_TRUE(h.has_errors());
    ASSERT_FALSE(h.diag.diagnostics().empty());
    EXPECT_EQ(h.diag.diagnostics().front().message,
              "unexpanded expression DSL block '#unknown' cannot be type checked");
}

TEST(Checker, DslBlockTypeRequiresExpansion)
{
    auto h = check_harness("let x : #type {: Int :} = 1");
    ASSERT_TRUE(h.has_errors());
    ASSERT_FALSE(h.diag.diagnostics().empty());
    EXPECT_EQ(h.diag.diagnostics().front().message,
              "unexpanded type DSL block '#type' cannot be used as a type");
}

TEST(Checker, DecoratorRequiresExpansion)
{
    auto h = check_harness("@logged let x = 1");
    ASSERT_TRUE(h.has_errors());
    ASSERT_FALSE(h.diag.diagnostics().empty());
    EXPECT_EQ(h.diag.diagnostics().front().message,
              "unexpanded decorator '@logged' cannot be type checked");
}

TEST(Checker, RegisteredDecoratorExpandsToMetadataAnnotationPhase8)
{
    SourceManager sm{"@logged(\"slow\") let x = 1"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    DecoratorMacro macro;
    macro.name = "logged";
    registry.register_decorator(std::move(macro));
    expand_macros(*program, diag, registry);

    ASSERT_FALSE(diag.has_errors());
    ASSERT_TRUE(program->is<ast::Block>());
    const auto& stmts = program->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::ScopedAnnot>());
    const auto& annot = stmts[0]->get<ast::ScopedAnnot>();
    EXPECT_EQ(annot.name, "logged");
    ASSERT_EQ(annot.args.size(), 1u);
    ASSERT_TRUE(annot.inner);
    EXPECT_TRUE(annot.inner->is<ast::LetDecl>());

    TypeChecker checker{diag};
    EXPECT_TRUE(checker.check(program));
    EXPECT_FALSE(diag.has_errors());
}

TEST(Checker, DecoratorEmitTemplateMaterializesDeclarationPhase8)
{
    SourceManager sm{"@generated let original = 0"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    DecoratorMacro macro;
    macro.name = "generated";
    macro.emit_template = "quote { let replacement = 42 }";
    registry.register_decorator(std::move(macro));
    expand_macros(*program, diag, registry);

    ASSERT_FALSE(diag.has_errors());
    ASSERT_TRUE(program->is<ast::Block>());
    const auto& stmts = program->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    EXPECT_TRUE(stmts[0]->get<ast::LetDecl>().name.starts_with("__elysia_h"));
    EXPECT_TRUE(stmts[0]->get<ast::LetDecl>().name.ends_with("_replacement"));
}

TEST(Checker, DecoratorEmitTemplateRejectsWrongCategoryPhase8)
{
    SourceManager sm{"@bad let original = 0"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    DecoratorMacro macro;
    macro.name = "bad";
    macro.emit_template = "quote { 1 + 2 }";
    registry.register_decorator(std::move(macro));
    expand_macros(*program, diag, registry);

    ASSERT_TRUE(diag.has_errors());
    ASSERT_FALSE(diag.diagnostics().empty());
    EXPECT_EQ(diag.diagnostics().front().message,
              "quote materialized a node that is invalid for declaration context");
}

TEST(Checker, ProgramMacroExpansionCollectsUserParserDslPhase8)
{
    SourceManager sm{
        "static let twice = parserDsl(.context \"expression\", .capture \"all\", .emit \"quote \\{ "
        "(@\\{tokens\\} + @\\{tokens\\}) \\}\"); let value = #twice {: 21 :}"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    expand_program_macros(*program, diag);

    ASSERT_FALSE(diag.has_errors());
    ASSERT_TRUE(program->is<ast::Block>());
    const auto& stmts = program->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    ASSERT_TRUE(stmts[0]->get<ast::LetDecl>().value);
    EXPECT_TRUE(stmts[0]->get<ast::LetDecl>().value->is<ast::BinExpr>());
}

TEST(Checker, ProgramMacroExpansionCollectsMacroParserDslPhase8)
{
    SourceManager sm{
        "export macro twice = parseDsl(.context \"expression\", .capture \"all\", .emit \"quote "
        "\\{ (@\\{tokens\\} + @\\{tokens\\}) \\}\"); let value = #twice {: 21 :}"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    expand_program_macros(*program, diag);

    ASSERT_FALSE(diag.has_errors());
    ASSERT_TRUE(program->is<ast::Block>());
    const auto& stmts = program->get<ast::Block>().stmts;
    ASSERT_EQ(stmts.size(), 1u);
    ASSERT_TRUE(stmts[0]->is<ast::LetDecl>());
    ASSERT_TRUE(stmts[0]->get<ast::LetDecl>().value);
    EXPECT_TRUE(stmts[0]->get<ast::LetDecl>().value->is<ast::BinExpr>());
}

TEST(Checker, UserDefinedParserDslExpandsBeforeTypeCheckingPhase8)
{
    auto h = check_harness(
        "static let twice = parserDsl(.context \"expression\", .capture \"all\", .emit \"quote \\{ "
        "(@\\{tokens\\} + @\\{tokens\\}) \\}\"); let value : Int = #twice {: 21 :}; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, MacroParserDslExpandsBeforeTypeCheckingPhase8)
{
    auto h = check_harness(
        "macro twice = parseDsl(.context \"expression\", .capture \"all\", .emit \"quote \\{ "
        "(@\\{tokens\\} + @\\{tokens\\}) \\}\"); let value : Int = #twice {: 21 :}; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, MacroExpansionRecursivelyExpandsGeneratedDslPhase9)
{
    auto h = check_harness(
        "macro wrap = parseDsl(.context \"expression\", .capture \"all\", .emit \"(#twice \\{: 21 "
        ":\\})\"); macro twice = parseDsl(.context \"expression\", .capture \"all\", .emit \"quote "
        "\\{ (@\\{tokens\\} + @\\{tokens\\}) \\}\"); let value : Int = #wrap {: ignored :}; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, MacroExpansionRejectsGeneratedMacroDefinitionsPhase9)
{
    auto h = check_harness(
        "macro make = parseDsl(.context \"declaration\", .capture \"all\", .emit \"quote \\{ macro "
        "generated = func () -> Int \\{ 0 \\} \\}\"); #make {: ignored :}");
    ASSERT_TRUE(h.has_errors());
    ASSERT_FALSE(h.diag.diagnostics().empty());
    EXPECT_EQ(h.diag.diagnostics().front().message,
              "macro expansion generated macro declaration 'generated' while expanding #make; "
              "generated macro definitions are not allowed");
}

TEST(Checker, MacroExpansionDepthDiagnosticIncludesStackPhase9)
{
    auto h = check_harness("macro again = parseDsl(.context \"expression\", .capture \"all\", "
                           ".emit \"(#again \\{: 1 :\\})\"); let value = #again {: 1 :}");
    ASSERT_TRUE(h.has_errors());
    ASSERT_FALSE(h.diag.diagnostics().empty());
    EXPECT_TRUE(h.diag.diagnostics().front().message.starts_with(
        "macro expansion exceeded maximum depth while expanding #again; macro stack: #again -> "
        "#again"));
}

TEST(Checker, ImportedExportMacroExpandsBeforeTypeCheckingPhase10)
{
    EXPECT_TRUE(check_with_macro_module_file(
        "module App.Macros\nexport macro twice = parseDsl(.context \"expression\", .capture "
        "\"all\", .emit \"quote \\{ (@\\{tokens\\} + @\\{tokens\\}) \\}\")",
        "import App.Macros\nlet value : Int = #twice {: 21 :}; value"));
}

TEST(Checker, ImportedMacroMalformedPackageManifest_Fail)
{
    EXPECT_FALSE(check_with_macro_package_manifest_module_file(
        "version \"0.1.0\"\n",
        "module App.Macros\nexport macro answer = parseDsl(.context \"expression\", .capture "
        "\"all\", .emit \"quote \\{ 42 \\}\")",
        "import App.Macros\nlet value : Int = #answer {: ignored :}; value"));
}

TEST(Checker, QuoteIntroducedNamesAreFreshPhase11)
{
    auto h = check_harness(
        "macro makeTemp = parseDsl(.context \"declaration\", .capture \"all\", .emit \"quote "
        "\\{ let temp = 40 \\}\"); let temp : Int = 1; #makeTemp {: ignored :}; temp");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, FunctionDecoratorMacroCanEmitOriginalDeclarationPhase12)
{
    auto h = check_harness(
        "macro keep = func (.decl DeclNode) -> *DeclNode { emit; decl }; @keep let value : Int = "
        "42; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, FunctionDecoratorMacroCanEmitQuoteDeclarationPhase12)
{
    auto h = check_harness(
        "macro addHelper = func (.decl DeclNode) -> *DeclNode { emit quote { let helper = 1 }; "
        "decl }; @addHelper let value : Int = 42; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, FunctionDecoratorMacroCanEmitMultipleQuoteDeclarationsPhase13)
{
    auto h = check_harness(
        "macro addHelpers = func (.decl DeclNode) -> *DeclNode { emit quote { let helper = 1; "
        "let derived : Int = helper + 1 }; decl }; @addHelpers let value : Int = 42; "
        "value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, BacktickQuoteNameEscapesHygienePhase13)
{
    auto h = check_harness(
        "macro inject = func (.decl DeclNode) -> *DeclNode { emit quote { let `logger` = 41 }; "
        "decl }; @inject let value : Int = logger + 1; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, FunctionDecoratorMacroCanSpliceDeclarationPhase13)
{
    auto h = check_harness(
        "macro identity = func (.decl DeclNode) -> *DeclNode { quote { splice(decl) } }; "
        "@identity let value : Int = 42; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, FunctionParserDslMacroCanReturnQuotePhase13)
{
    auto h = check_harness("macro answer = func (.tokens TokenStream) -> ASTNode { quote { 42 } }; "
                           "let value : Int = #answer {: ignored tokens :}; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, StaticMacroExecutorSupportsLetBoundAstPhase13)
{
    auto h = check_harness(
        "macro inject = func (.decl DeclNode) -> *DeclNode { let out = quote { let `helper` = "
        "41 }; emit out; decl }; @inject let value : Int = helper + 1; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, FunctionParserDslMacroCanReturnLetBoundAstPhase13)
{
    auto h = check_harness(
        "macro answer = func (.tokens TokenStream) -> ASTNode { let out = quote { 42 }; out }; "
        "let value : Int = #answer {: ignored tokens :}; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, ImportedFunctionMacroCanUseDefinitionSiteHelperPhase13)
{
    EXPECT_TRUE(check_with_macro_module_file(
        "module App.Macros\nlet hidden = func () -> Int { 41 }\nexport macro inject = func "
        "(.decl DeclNode) -> *DeclNode { emit quote { let `answer` : Int = hidden() + 1 }; "
        "decl }",
        "import App.Macros\n@inject let value : Int = answer; value"));
}

TEST(Checker, ImportedParserDslCanUseDefinitionSiteHelperPhase13)
{
    EXPECT_TRUE(check_with_macro_module_file(
        "module App.Macros\nlet hidden = func () -> Int { 41 }\nexport macro answer = "
        "parseDsl(.context \"expression\", .capture \"all\", .emit \"quote \\{ hidden() + 1 "
        "\\}\")",
        "import App.Macros\nlet value : Int = #answer {: ignored :}; value"));
}

TEST(Checker, FunctionMacroDeclarationIsCollectedBeforeTypeCheckingPhase12)
{
    auto h = check_harness("macro logged = func (.decl DeclNode) -> *DeclNode { decl }; 1");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, UserDefinedParserDslReportsExpansionDiagnosticPhase8)
{
    auto h = check_harness(
        "static let exact = parserDsl(.context \"expression\", .grammar \"value $name:ident\", "
        ".emit \"quote \\{ @\\{name\\} \\}\"); let value = #exact {: value 123 :}");
    ASSERT_TRUE(h.has_errors());
    ASSERT_FALSE(h.diag.diagnostics().empty());
    EXPECT_EQ(h.diag.diagnostics().front().message,
              "parser DSL '#exact' did not match grammar 'value $name:ident'");
}

TEST(Checker, UserDefinedDecoratorExpandsBeforeTypeCheckingPhase8)
{
    auto h = check_harness("static let logged = decorator(); @logged let value = 42; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, MacroDecoratorExpandsBeforeTypeCheckingPhase8)
{
    auto h = check_harness("export macro logged = decorator(); @logged let value = 42; value");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, StandardCommandDecoratorExpandsBeforeTypeCheckingPhase8)
{
    auto h = check_harness("@command let run = func () -> Int { 42 }; run()");
    EXPECT_FALSE(h.has_errors());
}

TEST(Checker, NoAnnotation_String)
{
    check_ok("let x = \"hello\"");
}

TEST(Checker, AnnotationMatch_Int)
{
    check_ok("let x : Int = 42");
}

TEST(Checker, AnnotationMatch_String)
{
    check_ok("let x : String = \"hello\"");
}

TEST(Checker, AnnotationMatch_Bool)
{
    check_ok("let x : Bool = true");
}

TEST(Checker, AnnotationMismatch_IntAsBool)
{
    check_err("let x : Bool = 42");
}

TEST(Checker, AnnotationMismatch_StringAsInt)
{
    check_err("let x : Int = \"hello\"");
}

TEST(Checker, AnnotationMismatch_BoolAsString)
{
    check_err("let x : String = true");
}

// ── Optional types ────────────────────────────────────────────────────────────

TEST(Checker, Optional_NilOk)
{
    check_ok("let x : Int? = nil");
}

TEST(Checker, Optional_Widening)
{
    // Int is assignable to Int?
    check_ok("let x : Int? = 42");
}

TEST(Checker, Optional_WrongBase)
{
    // String is not assignable to Int?
    check_err("let x : Int? = \"hello\"");
}

TEST(Checker, Optional_NilToPlain)
{
    // Nil is NOT assignable to plain Int
    check_err("let x : Int = nil");
}

// ── Union types ───────────────────────────────────────────────────────────────

TEST(Checker, Union_IntOk)
{
    check_ok("let x : Int | String = 42");
}

TEST(Checker, Union_StringOk)
{
    check_ok("let x : Int | String = \"hi\"");
}

TEST(Checker, Union_WrongType)
{
    // Bool is not assignable to Int | String
    check_err("let x : Int | String = true");
}

TEST(Checker, Union_WithNil)
{
    // Nil assignable to (Int | Nil) — same as Int?
    check_ok("let x : Int | Nil = nil");
}

// ── Mutation ──────────────────────────────────────────────────────────────────

TEST(Checker, MutAssign_Ok)
{
    check_ok("let x : mut Int = 1; x = 2");
}

TEST(Checker, MutAssign_Error)
{
    check_err("let x = 1; x = 2");
}

TEST(Checker, MutTypeAnnot_Ok)
{
    // let x : mut Int = 5  (via MutTypeExpr annotation)
    check_ok("let x : mut Int = 5; x = 6");
}

TEST(Checker, MutFieldAssign_Ok)
{
    check_ok("let Box = struct (.x Int); let b : mut _ = Box(.x 1); b.x = 2");
}

TEST(Checker, MutFieldAssign_Chained_Ok)
{
    check_ok("let Box = struct (.x Int); let Outer = struct (.inner Box);"
             " let o : mut _ = Outer(.inner Box(.x 1)); o.inner.x = 2");
}

TEST(Checker, MutFieldAssign_ImmutableBinding_Fail)
{
    check_err("let Box = struct (.x Int); let b = Box(.x 1); b.x = 2");
}

TEST(Checker, MutFieldAssign_TypeMismatch_Fail)
{
    check_err("let Box = struct (.x Int); let b : mut _ = Box(.x 1); b.x = \"bad\"");
}

TEST(Checker, MutIndexAssign_Ok)
{
    check_ok("let xs : mut *Int = (1, 2, 3); xs.0 = 9");
}

TEST(Checker, MutIndexAssign_ChainedField_Ok)
{
    check_ok("let Box = struct (.xs *Int); let b : mut _ = Box(.xs (1, 2, 3)); b.xs.0 = 9");
}
TEST(Checker, HugeNumericFieldDoesNotThrow)
{
    auto source = std::string{"let xs = (1, 2); xs.`"} + std::string(10'000, '9') + "`";
    EXPECT_NO_THROW({
        CheckHarness harness{source};
        harness.run();
        EXPECT_TRUE(harness.has_errors());
    });
}

TEST(Checker, MutIndexAssign_ImmutableBinding_Fail)
{
    check_err("let xs : *Int = (1, 2, 3); xs.0 = 9");
}

TEST(Checker, MutIndexAssign_TypeMismatch_Fail)
{
    check_err("let xs : mut *Int = (1, 2, 3); xs.0 = \"bad\"");
}

TEST(Checker, MutOptionalFieldAssign_Fail)
{
    check_err("let Box = struct (.x Int); let b : mut Box? = nil; b?.x = 2");
}

// ── Function types ────────────────────────────────────────────────────────────

TEST(Checker, FuncType_Infer)
{
    check_ok("let f = func (.x Int) -> Int { x + 1 }");
}

TEST(Checker, FuncReturn_Mismatch)
{
    check_err("let f = func (.x Int) -> Bool { x + 1 }");
}

TEST(Checker, FuncCall_Ok)
{
    check_ok("let f = func (.x Int) -> Int { x + 1 }; f(42)");
}

TEST(Checker, FuncDefaultArg_AllowsOmittedArgument)
{
    check_ok("let f = func (.x Int, .y Int = 2) -> Int { x + y }; f(40)");
}

TEST(Checker, FuncDefaultArg_NamedArgumentAllowsOmittedDefault)
{
    check_ok("let f = func (.x Int, .y Int = 2) -> Int { x + y }; f(.x 40)");
}

TEST(Checker, FuncCall_NamedArgumentsCanBeReorderedByName)
{
    check_ok("let f = func (.x Int, .y String) -> String { y }; f(.y \"ok\", .x 1)");
}

TEST(Checker, FuncCall_NamedArgumentForPositionalFunction_Fail)
{
    check_err("let f = func (Int) -> Int { 1 }; f(.x 1)");
}

TEST(Checker, FuncDefaultArg_ChecksDefaultType)
{
    check_err("let f = func (.x Int = \"bad\") -> Int { x }");
}

TEST(Checker, FuncDefaultArg_StillRequiresNonDefaultArgument)
{
    check_err("let f = func (.x Int, .y Int = 2) -> Int { x + y }; f()");
}

TEST(Checker, FuncDefaultArg_MixedNamedAndPositionalRequiresNamedRequiredArg)
{
    check_err("let f = func (.x Int, .y Int = 2) -> Int { x + y }; f(.y 2, 40)");
}

TEST(Checker, FuncDefaultArg_UnknownNamedArgument_Fail)
{
    check_err("let f = func (.x Int, .y Int = 2) -> Int { x + y }; f(.x 40, .z 2)");
}

TEST(Checker, FuncDefaultArg_DuplicateNamedArgument_Fail)
{
    check_err("let f = func (.x Int, .y Int = 2) -> Int { x + y }; f(.x 40, .x 41)");
}

TEST(Checker, DuplicateBinding_SameScopeLet_Fail)
{
    check_err("let x = 1; let x = 2");
}

TEST(Checker, DuplicateBinding_SameScopeFunction_Fail)
{
    check_err("let f = func (.x Int) -> Int { x }; let f = func (.x String) -> String { x }");
}

TEST(Checker, DuplicateBinding_FunctionParameter_Fail)
{
    check_err("let f = func (.x Int, .x String) -> Int { x }");
}

TEST(Checker, DuplicateBinding_LetPatternTuple_Fail)
{
    check_err("let (x, x) = (1, 2)");
}

TEST(Checker, DuplicateBinding_LetPatternNested_Fail)
{
    check_err("let x%(x, y) = (1, 2)");
}

TEST(Checker, DuplicateBinding_LetPatternNamedTuple_Fail)
{
    check_err("let (.x, .x) = (.x 1)");
}

TEST(Checker, DuplicateBinding_MatchPatternTuple_Fail)
{
    check_err("match (1, 2) { case (x, x) -> x }");
}

TEST(Checker, DuplicateBinding_CaseClosurePatternNested_Fail)
{
    check_err("let f = { case x%(x, y) -> x }");
}

TEST(Checker, DuplicateBinding_NamedTupleField_Fail)
{
    check_err("let t = (.x 1, .x 2)");
}

TEST(Checker, DuplicateBinding_NamedTupleTypeField_Fail)
{
    check_err("let t : (.x Int, .x String) = (.x 1)");
}

TEST(Checker, DuplicateBinding_StructField_Fail)
{
    check_err("let Box = struct (.x Int, .x String)");
}

TEST(Checker, DuplicateBinding_StructConstructorField_Fail)
{
    check_err("let Box = struct (.x Int); Box(.x 1, .x 2)");
}

TEST(Checker, DuplicateBinding_StructConstructorUnknownField_Fail)
{
    check_err("let Box = struct (.x Int); Box(.z 1)");
}

TEST(Checker, DuplicateBinding_TraitMethod_Fail)
{
    check_err("trait <forall T> Speaker { speak(.self T) -> String; speak(.self T) -> String }");
}

TEST(Checker, DuplicateBinding_TraitAssociatedType_Fail)
{
    check_err("trait <forall T> Queryable { associated ElementType = T; associated ElementType = "
              "T.Inner }");
}

TEST(Checker, DuplicateBinding_TraitAssociatedTypeAndMethod_Fail)
{
    check_err("trait <forall T> Queryable { associated next = T; next(.self T) -> T }");
}

TEST(Checker, DuplicateBinding_TraitMethodAndAssociatedType_Fail)
{
    check_err("trait <forall T> Queryable { next(.self T) -> T; associated next = T }");
}

TEST(Checker, DuplicateBinding_TraitAndValue_Fail)
{
    check_err("trait <forall T> Marker { }; let Marker = 1");
}

TEST(Checker, DuplicateBinding_ValueAndTrait_Fail)
{
    check_err("let Marker = 1; trait <forall T> Marker { }");
}

TEST(Checker, DuplicateBinding_TraitAndTraitAlias_Fail)
{
    check_err("trait <forall T> Marker { }; trait Marker = Printable");
}

TEST(Checker, DuplicateBinding_TraitAlias_Fail)
{
    check_err("trait Alias = Printable; trait Alias = Hashable");
}

TEST(Checker, DuplicateBinding_TraitAliasAndValue_Fail)
{
    check_err("trait Alias = Printable; let Alias = 1");
}

TEST(Checker, DuplicateBinding_Trait_Fail)
{
    check_err("trait <forall T> Marker { }; trait <forall T> Marker { }");
}

TEST(Checker, DuplicateBinding_ExtendMethod_Fail)
{
    check_err("let Box = struct (.x Int); extend Box { get(.self Box) -> Int { self.x } get(.self "
              "Box) -> Int { 0 } }");
}

TEST(Checker, DuplicateBinding_ExtendMethodAcrossBlocks_Fail)
{
    check_err("let Box = struct (.x Int); extend Box { get(.self Box) -> Int { self.x } } extend "
              "Box { get(.self Box) -> Int { 0 } }");
}

TEST(Checker, DuplicateBinding_ConstrainedExtendMethod_Fail)
{
    check_err("trait <forall Q> Queryable { next(.self Q) -> Int } extend <any Queryable C> C { "
              "peek(.self C) -> Int { self.next() } peek(.self C) -> Int { 0 } }");
}

TEST(Checker, DuplicateBinding_ConstrainedExtendMethodAcrossBlocks_Fail)
{
    check_err("trait <forall Q> Queryable { next(.self Q) -> Int } extend <any Queryable C> C { "
              "peek(.self C) -> Int { self.next() } } extend <any Queryable C> C { peek(.self C) "
              "-> Int { 0 } }");
}

TEST(Checker, DuplicateBinding_InnerScopeShadowing_Ok)
{
    check_ok("let x = 1; { let x = 2; x }");
}

TEST(Checker, ModuleDeclaration_NotAtTop_Fail)
{
    check_err("let x = 1; module App.Core");
}

TEST(Checker, ModuleDeclaration_Duplicate_Fail)
{
    check_err("module App.Core; module App.Other");
}

TEST(Checker, ModuleDeclaration_InsideBlock_Fail)
{
    check_err("{ module App.Core }");
}

TEST(Checker, ModuleDeclaration_TopOfFile_Ok)
{
    check_ok("module App.Core; let x = 1");
}

TEST(Checker, ImportedModuleDeclarationMustMatchPath_Fail)
{
    EXPECT_FALSE(check_with_module_file("module App.Other; export let x = 5", "import App.Core"));
}

TEST(Checker, ImportedModuleFileMustDeclareModule_Fail)
{
    EXPECT_FALSE(check_with_module_file("export let x = 5", "import App.Core"));
}

TEST(Checker, ImportAliasConflictsWithBinding_Fail)
{
    check_err("import App.Core as Core; let Core = 1");
}

TEST(Checker, BindingConflictsWithImportAlias_Fail)
{
    check_err("let Core = 1; import App.Core as Core");
}

TEST(Checker, ImportAliasDuplicate_Fail)
{
    check_err("import App.Core as Core; import App.Other as Core");
}

TEST(Checker, ImportSymbolConflictsWithBinding_Fail)
{
    check_err_with_core_export("let x = 1; import App.Core.x");
}

TEST(Checker, ImportSymbolThenBindingConflicts_Fail)
{
    check_err_with_core_export("import App.Core.x; let x = 1");
}

TEST(Checker, ImportWildcardConflictsWithBinding_Fail)
{
    check_err_with_core_export("let x = 1; import App.Core.*");
}

TEST(Checker, ImportWildcardThenBindingConflicts_Fail)
{
    check_err_with_core_export("import App.Core.*; let x = 1");
}

TEST(Checker, ImportSymbolAliasWithRegistry_Ok)
{
    check_ok_with_core_export("import App.Core.x as y; let z = y");
}

TEST(Checker, ImportSymbolFromModuleFileConflictsWithBinding_Fail)
{
    EXPECT_FALSE(check_with_module_file("module App.Core; export let x = 5",
                                        "let x = 1; import App.Core.x"));
}

TEST(Checker, ImportModuleFileTypeErrorsAreChecked_Fail)
{
    EXPECT_FALSE(
        check_with_module_file("module App.Core; let x : Int = \"bad\"", "import App.Core"));
}

TEST(Checker, ImportSymbolFromModuleFilePropagatesExportType_Fail)
{
    EXPECT_FALSE(check_with_module_file("module App.Core; export let x = \"bad\"",
                                        "import App.Core.x; let y : Int = x"));
}

TEST(Checker, ImportModuleFromFilePropagatesExportType_Fail)
{
    EXPECT_FALSE(check_with_module_file("module App.Core; export let x = \"bad\"",
                                        "import App.Core; let y : Int = x"));
}

TEST(Checker, ImportSymbolAliasFromModuleFilePropagatesExportType_Ok)
{
    EXPECT_TRUE(check_with_module_file("module App.Core; export let x = 5",
                                       "import App.Core.x as y; let z : Int = y"));
}

TEST(Checker, ImportModuleAliasFromModuleFilePropagatesExportType_Ok)
{
    EXPECT_TRUE(check_with_module_file("module App.Core; export let x = 5",
                                       "import App.Core as Core; let z : Int = Core.x"));
}

TEST(Checker, ImportModuleAliasFromModuleFilePropagatesExportType_Fail)
{
    EXPECT_FALSE(check_with_module_file("module App.Core; export let x = \"bad\"",
                                        "import App.Core as Core; let z : Int = Core.x"));
}

TEST(Checker, ImportPrivateSymbolFromModuleFile_Fail)
{
    EXPECT_FALSE(check_with_module_file("module App.Core; let x = 5", "import App.Core.x"));
}

TEST(Checker, ImportPrivateSymbolAliasFromModuleFile_Fail)
{
    EXPECT_FALSE(check_with_module_file("module App.Core; export let public = 1; let x = 5",
                                        "import App.Core.x as y"));
}

TEST(Checker, ImportInternalSymbolFromSamePackageModuleFile_Ok)
{
    EXPECT_TRUE(check_with_package_module_file("module App.Core; internal let x = 5",
                                               "import App.Core.x; let y : Int = x"));
}

TEST(Checker, ImportInternalWildcardFromSamePackageModuleFile_Ok)
{
    EXPECT_TRUE(check_with_package_module_file("module App.Core; internal let x = 5",
                                               "import App.Core.*; let y : Int = x"));
}

TEST(Checker, ImportInternalModuleFromSamePackageModuleFile_Ok)
{
    EXPECT_TRUE(check_with_package_module_file("module App.Core; internal let x = 5",
                                               "import App.Core; let y : Int = x"));
}

TEST(Checker, ImportInternalModuleAliasFromSamePackageModuleFile_Ok)
{
    EXPECT_TRUE(check_with_package_module_file("module App.Core; internal let x = 5",
                                               "import App.Core as Core; let y : Int = Core.x"));
}

TEST(Checker, ImportInternalWithNamedPackageManifest_Ok)
{
    EXPECT_TRUE(check_with_package_manifest_module_file("package App\nversion \"0.1.0\"\n",
                                                        "module App.Core; internal let x = 5",
                                                        "import App.Core.x; let y : Int = x"));
}

TEST(Checker, ImportMalformedPackageManifest_Fail)
{
    EXPECT_FALSE(check_with_package_manifest_module_file(
        "version \"0.1.0\"\n", "module App.Core; export let x = 5", "import App.Core.x"));
}

TEST(Checker, PackageManifestHonorsSourceBudget)
{
    test::TempModuleGraph files{"checker_manifest_budget"};
    std::ofstream manifest{files.root() / "package.lang"};
    manifest << "package " << std::string(128, 'A') << "\n";
    manifest.close();

    auto limits = std::make_shared<ExecutionLimits>();
    limits->source_bytes = 16;
    limits->line_bytes = 16;
    std::string error;
    auto package = ModuleRegistry::package_info_for_root(files.root().string(), &error, limits);

    EXPECT_FALSE(package.has_value());
    EXPECT_NE(error.find("exceeds source byte limit"), std::string::npos);
}

TEST(Checker, ImportInternalSymbolFromDifferentPackageModuleFile_Fail)
{
    EXPECT_FALSE(check_with_cross_package_module_file("module App.Core; internal let x = 5",
                                                      "import App.Core.x"));
}

TEST(Checker, ImportInternalSymbolWithoutPackageModuleFile_Fail)
{
    EXPECT_FALSE(
        check_with_module_file("module App.Core; internal let x = 5", "import App.Core.x"));
}

// ── If expressions ────────────────────────────────────────────────────────────

TEST(Checker, IfCond_Bool)
{
    check_ok("if true { 1 } else { 2 }");
}

TEST(Checker, IfCond_NotBool)
{
    check_err("if 42 { 1 } else { 2 }");
}

// ── Miscellaneous ─────────────────────────────────────────────────────────────

TEST(Checker, NullCoal_Ok)
{
    check_ok("let x : Int? = nil; let y = x ?? 0");
}

TEST(Checker, NullCoal_RequiresOptionalLeft_Fail)
{
    check_err("let x = 1 ?? 0");
}

TEST(Checker, NullCoal_FallbackMustMatchInnerType_Fail)
{
    check_err("let x : Int? = nil; let y = x ?? \"fallback\"");
}

TEST(Checker, NullCoal_ResultHasInnerType_Fail)
{
    check_err("let x : Int? = nil; let y : String = x ?? 0");
}

TEST(Checker, AsyncPropagatesThroughNullCoal_Ok)
{
    check_ok("let fetch = func () -> async Int? { 21 };"
             " let pending = fetch(); let y : async Int = pending ?? 0");
}

TEST(Checker, OptionalChain_UnwrapsReceiverAndWrapsField_Ok)
{
    check_ok("let user : (.name String)? = (.name \"Ada\"); let name : String? = user?.name");
}

TEST(Checker, OptionalChain_ResultIsOptional_Fail)
{
    check_err("let user : (.name String)? = (.name \"Ada\"); let name : String = user?.name");
}

TEST(Checker, OptionalChain_RequiresOptionalReceiver_Fail)
{
    check_err("let user = (.name \"Ada\"); let name = user?.name");
}

TEST(Checker, OptionalChain_MethodCallWrapsResult_Ok)
{
    check_ok("extend Int { double(.self Int) -> Int { self * 2 } }"
             " let x : Int? = 21; let y : Int? = x?.double()");
}

TEST(Checker, OptionalChain_MethodCallResultIsOptional_Fail)
{
    check_err("extend Int { double(.self Int) -> Int { self * 2 } }"
              " let x : Int? = 21; let y : Int = x?.double()");
}

TEST(Checker, OptionalChain_MethodCallRequiresOptionalReceiver_Fail)
{
    check_err("extend Int { double(.self Int) -> Int { self * 2 } }"
              " let x = 21; let y = x?.double()");
}

TEST(Checker, FieldAccessOnOptionalRequiresOptionalChain_Fail)
{
    check_err("let user : (.name String)? = (.name \"Ada\"); let name = user.name");
}

TEST(Checker, GuardLet_UnwrapsOptionalBinding_Ok)
{
    check_ok("let f = func () -> Int { let maybe : Int? = 1; guard let x = maybe else { return 0 "
             "}; x }");
}

TEST(Checker, GuardLet_UnwrappedBindingHasInnerType_Fail)
{
    check_err(
        "let f = func () -> Int { let maybe : Int? = 1; guard let x = maybe else { return 0 };"
        " let y : String = x; 0 }");
}

TEST(Checker, UnreachableAfterReturn_Fail)
{
    check_err("let f = func () -> Int { return 1; let x = 2; x }");
}

TEST(Checker, UnreachableAfterThrow_Fail)
{
    check_err("let f = func () -> Int?IOError { throw IOError; let x = 2; x }");
}

TEST(Checker, UnreachableAfterAllExitingIf_Fail)
{
    check_err("let f = func (.flag Bool) -> Int { if flag { return 1 } else { return 2 }; 3 }");
}

TEST(Checker, UnreachableAfterAllExitingMatch_Fail)
{
    check_err("let f = func (.flag Bool) -> Int { match flag { case true -> return 1; case _ -> "
              "return 2 }; 3 }");
}

TEST(Checker, StatementAfterGuardIsReachable_Ok)
{
    check_ok("let f = func (.flag Bool) -> Int { guard flag else { return 0 }; 1 }");
}

TEST(Checker, GuardLet_AnnotationMustMatchInnerType_Fail)
{
    check_err("let f = func () -> Int { let maybe : Int? = 1; guard let x : String = maybe else { "
              "return 0 }; 0 }");
}

TEST(Checker, GuardLet_RequiresOptionalValue_Fail)
{
    check_err("let f = func () -> Int { guard let x = 1 else { return 0 }; x }");
}

TEST(Checker, GuardElseMustExit_Fail)
{
    check_err("let f = func () -> Int { guard false else { 0 }; 1 }");
}

TEST(Checker, GuardElseThrowExits_Ok)
{
    check_ok("let f = func () -> Int?IOError { guard false else { throw IOError }; 1 }");
}

TEST(Checker, GuardLetElseMustExit_Fail)
{
    check_err(
        "let f = func () -> Int { let maybe : Int? = nil; guard let x = maybe else { 0 }; x }");
}

TEST(Checker, AsyncGuardCondition_Ok)
{
    check_ok("let flag = func () -> async Bool { true };"
             " let f = func () -> Int { guard flag() else { return 0 }; 1 }");
}

TEST(Checker, AsyncGuardConditionRequiresBool_Fail)
{
    check_err("let flag = func () -> async Int { 1 };"
              " let f = func () -> Int { guard flag() else { return 0 }; 1 }");
}

TEST(Checker, AsyncGuardLetUnwrapsOptionalBinding_Ok)
{
    check_ok("let maybe = func () -> async Int? { 1 };"
             " let f = func () -> Int { guard let x = maybe() else { return 0 }; x }");
}

TEST(Checker, AsyncGuardLetRequiresOptionalValue_Fail)
{
    check_err("let maybe = func () -> async Int { 1 };"
              " let f = func () -> Int { guard let x = maybe() else { return 0 }; x }");
}

TEST(Checker, Match_UnionTypePatternsExhaustive_Ok)
{
    check_ok("let v : Int | String = 1; match v { case Int i -> i; case String s -> 0 }");
}

TEST(Checker, Match_UnionTypePatternsMissingVariant_Fail)
{
    check_err("let v : Int | String = 1; match v { case Int i -> i }");
}

TEST(Checker, Match_UnionWildcardArmExhaustive_Ok)
{
    check_ok("let v : Int | String = 1; match v { case Int i -> i; case _ -> 0 }");
}

TEST(Checker, Match_UnionGuardedArmNotExhaustive_Fail)
{
    check_err(
        "let v : Int | String = 1; match v { case Int i where i > 0 -> i; case String s -> 0 }");
}

TEST(Checker, Match_UnionBindingTypeTestGuardsAreExhaustive_Ok)
{
    check_ok("let v : Int | String = 1;"
             " match v { case x where x is Int -> 1; case s where s is String -> 2 }");
}

TEST(Checker, MatchGuard_BoolCondition_Ok)
{
    check_ok("match 1 { case Int i where i > 0 -> i; case _ -> 0 }");
}

TEST(Checker, MatchGuard_AsyncBoolCondition_Ok)
{
    check_ok("let ready = func () -> async Bool { true };"
             " match 1 { case Int i where ready() -> i; case _ -> 0 }");
}

TEST(Checker, MatchGuard_MustBeBool_Fail)
{
    check_err("match 1 { case Int i where i -> i; case _ -> 0 }");
}

TEST(Checker, MatchGuard_AsyncConditionMustBeBool_Fail)
{
    check_err("let ready = func () -> async Int { 1 };"
              " match 1 { case Int i where ready() -> i; case _ -> 0 }");
}

TEST(Checker, CaseClosureGuard_MustBeBool_Fail)
{
    check_err("let f = { case Int i where i -> i; case _ -> 0 }");
}

TEST(Checker, CaseClosureGuard_BoolCondition_Ok)
{
    check_ok("let f = { case Int i where i > 0 -> i; case _ -> 0 }");
}

TEST(Checker, CaseClosureGuard_AsyncBoolCondition_Ok)
{
    check_ok("let ready = func () -> async Bool { true };"
             " let f = { case Int i where ready() -> i; case _ -> 0 }");
}

TEST(Checker, Match_OptionalTypePatternsExhaustive_Ok)
{
    check_ok("let v : Int? = 1; match v { case Int i -> i; case Nil n -> 0 }");
}

TEST(Checker, Match_OptionalBindingTypeTestGuardExample_Ok)
{
    check_ok("let name : String? = \"Ada\";"
             " match name { case n where n is String -> n; case : Nil -> \"anonymous\" }");
}

TEST(Checker, Match_BindingTypeTestGuardNarrowsResult_Ok)
{
    check_ok("let name : String? = \"Ada\";"
             " let y : String = match name { case n where n is String -> n;"
             " case : Nil -> \"anonymous\" };");
}

TEST(Checker, Match_OptionalTypePatternsMissingNil_Fail)
{
    check_err("let v : Int? = 1; match v { case Int i -> i }");
}

TEST(Checker, Match_OptionalWildcardArmExhaustive_Ok)
{
    check_ok("let v : Int? = 1; match v { case Int i -> i; case _ -> 0 }");
}

TEST(Checker, Match_ThrowableTypePatternsExhaustive_Ok)
{
    check_ok("let v : Int?IOError = 1; match v { case Int i -> i; case IOError e -> 0 }");
}

TEST(Checker, Match_ThrowableTypePatternsMissingError_Fail)
{
    check_err("let v : Int?IOError = 1; match v { case Int i -> i }");
}

TEST(Checker, Match_ThrowableUnionErrorPatternsExhaustive_Ok)
{
    check_ok("let v : Int?(IOError | ParseError) = 1;"
             " match v { case Int i -> i; case IOError e -> 0; case ParseError e -> 0 }");
}

TEST(Checker, Match_ThrowableUnionErrorPatternsMissingVariant_Fail)
{
    check_err("let v : Int?(IOError | ParseError) = 1;"
              " match v { case Int i -> i; case IOError e -> 0 }");
}

TEST(Checker, BinopMismatch)
{
    check_err("let x = 1 + \"hello\"");
}

TEST(Checker, GradualUnknown)
{
    // Closures have no declared param types — gradual, no arity errors
    check_ok("let f = { x -> x + 1 }; f(42)");
    // Unannotated let — inferred type, no annotation to check against
    check_ok("let x = 42; let y = x + 1");
}

TEST(Checker, TypeObjectAlias_Builtin)
{
    // Types are semantic objects: aliasing a type object is valid in annotation position.
    check_ok("let MyInt = Int; let x : MyInt = 42");
}

TEST(Checker, TypeObjectAlias_Mismatch)
{
    check_err("let MyInt = Int; let x : MyInt = \"oops\"");
}

TEST(Checker, ClosureGenericIdentity_InstantiatePerCall)
{
    check_ok("let id = { x -> x }; let a : Int = id(42); let b : String = id(\"ok\")");
}

TEST(Checker, ClosureGenericIdentity_Propagates)
{
    check_ok("let id = { x -> x }; let plus1 = func (.n Int) -> Int { id(n) + 1 }; plus1(2)");
}

TEST(Checker, TraitConstrainedGeneric_Ok)
{
    check_ok("trait <forall T> Comparable { } "
             "let maxLike = func <any Comparable T> (.x T, .y T) -> T { x }; "
             "maxLike(1, 2)");
}

TEST(Checker, TraitConstrainedGeneric_Fail)
{
    check_err("trait <forall T> Comparable { } "
              "let maxLike = func <any Comparable T> (.x T, .y T) -> T { x }; "
              "maxLike(true, false)");
}

TEST(Checker, TraitConstrainedClosureComposition_Ok)
{
    check_ok("trait <forall T> Comparable { } "
             "let id = { x -> x }; "
             "let f = func <any Comparable T> (.x T) -> T { id(x) }; "
             "f(10)");
}

// ── Predicate types: any / some / trait combinators (LANGUAGE_TYPE §3, §6) ────

TEST(Checker, AnyTrait_Annotation_Ok)
{
    check_ok("let x : any Comparable = 42");
    check_ok("let s : any Printable = \"hi\"");
}

TEST(Checker, AnyTrait_Annotation_Fail)
{
    // Bool does not implement Comparable.
    check_err("let x : any Comparable = true");
}

TEST(Checker, SomeTrait_Annotation_Ok)
{
    check_ok("let x : some Printable = 42");
}

TEST(Checker, SomeTrait_Annotation_Fail)
{
    check_err("let x : some Numeric = \"not numeric\"");
}

TEST(Checker, BareTrait_Annotation_AsPredicate)
{
    // A bare trait name in annotation position acts as a predicate.
    check_ok("let x : Comparable = 42");
    check_err("let x : Comparable = true");
}

TEST(Checker, TraitConjunction_Annotation_Ok)
{
    // Int satisfies both Comparable and Hashable.
    check_ok("let x : Comparable & Hashable = 42");
}

TEST(Checker, TraitConjunction_Annotation_Fail)
{
    // Bool is Hashable but not Comparable.
    check_err("let x : Comparable & Hashable = true");
}

TEST(Checker, TraitComplement_Annotation_Ok)
{
    // String does not implement Numeric, so ~Numeric is satisfied.
    check_ok("let x : ~Numeric = \"text\"");
}

TEST(Checker, TraitComplement_Annotation_Fail)
{
    // Int implements Numeric, so ~Numeric is violated.
    check_err("let x : ~Numeric = 42");
}

// ── Trait disjunction (LANGUAGE_TYPE §6.2) ───────────────────────────────────

TEST(Checker, TraitDisjunction_Annotation_Ok)
{
    // Bool implements Hashable (not Numeric) — satisfies at least one.
    check_ok("let x : Numeric | Hashable = true");
    // String implements Comparable (not Numeric) — disjunction holds.
    check_ok("let x : Comparable | Numeric = \"hi\"");
}

TEST(Checker, TraitDisjunction_Annotation_Fail)
{
    // Bool implements neither Comparable nor Numeric.
    check_err("let x : Comparable | Numeric = true");
}

TEST(Checker, TraitDisjunction_AnyWrapped_Ok)
{
    // `any` over a trait disjunction.
    check_ok("let x : any Numeric | Hashable = true");
}

TEST(Checker, TraitDisjunction_DiffersFromConjunction)
{
    // String is Comparable but not Numeric: '&' fails, '|' succeeds.
    check_err("let x : Comparable & Numeric = \"hi\"");
    check_ok("let x : Comparable | Numeric = \"hi\"");
}

TEST(Checker, ValueUnion_NotTraitDisjunction_StorageOk)
{
    // Concrete operands remain a value-level union — allowed in storage.
    check_ok("let S = struct (.v Int | String)");
}

// ── Parenthesized trait grouping (LANGUAGE_TYPE §5.2 / §6.1) ──────────────────

TEST(Checker, ParenTraitConjunction_Ok)
{
    check_ok("let x : any (Comparable & Hashable) = 42");
}

TEST(Checker, ParenTraitConjunction_Fail)
{
    // Bool is Hashable but not Comparable.
    check_err("let x : any (Comparable & Hashable) = true");
}

TEST(Checker, ParenTraitDisjunction_Ok)
{
    check_ok("let x : any (Numeric | Hashable) = true");
}

TEST(Checker, ParenTraitComplement_Ok)
{
    // Int is Numeric but not Float — (Numeric & ~Float) holds for Int.
    check_ok("let x : any (Numeric & ~Float) = 42");
}

TEST(Checker, ParenGrouping_FuncTypeStillWorks)
{
    // Grouping must not break function-type parsing.
    check_ok("let f : (Int) -> Int = func (.x Int) -> Int { x }");
}

// ── Named trait combinations (Docs/LANGUAGE_TYPE.md §6.4) ─────────────────────────

TEST(Checker, TraitAlias_Conjunction_Ok)
{
    // `trait Name = A & B` names a combined predicate; Int satisfies both.
    check_ok("trait ReadWrite = Comparable & Hashable; let x : any ReadWrite = 42");
}

TEST(Checker, TraitAlias_Conjunction_Fail)
{
    // Bool is Hashable but not Comparable, so it fails the alias.
    check_err("trait ReadWrite = Comparable & Hashable; let x : any ReadWrite = true");
}

TEST(Checker, TraitAlias_Disjunction_Ok)
{
    // `trait Name = A | B` — Bool is Printable, satisfying the disjunction.
    check_ok("trait AnyStream = Numeric | Printable; let x : any AnyStream = true");
}

TEST(Checker, TraitAlias_Complement_Ok)
{
    // `trait Name = A & ~B` — Int is Numeric and not Float.
    check_ok("trait NonFloatNum = Numeric & ~Float; let x : any NonFloatNum = 42");
}

TEST(Checker, TraitAlias_Complement_Fail)
{
    // Float is Numeric but is Float, so it fails `Numeric & ~Float`.
    check_err("trait NonFloatNum = Numeric & ~Float; let x : any NonFloatNum = 1.0");
}

TEST(Checker, TraitAlias_BareAnnotation_Ok)
{
    // An alias is itself a predicate, usable as a bare annotation.
    check_ok("trait ReadWrite = Comparable & Hashable; let x : ReadWrite = 42");
}

TEST(Checker, TraitAlias_NonTrait_Rejected)
{
    // The right-hand side must be a trait expression, not a concrete type.
    check_err("trait Bad = Int");
}

TEST(Checker, TraitAlias_StoragePosition_Rejected)
{
    // A trait alias is a predicate and may not appear in a storage position.
    check_err("trait RW = Comparable & Hashable; let S = struct (.v RW)");
}

TEST(Checker, TraitAlias_NoTypeParams_Rejected)
{
    // Aliases take no type parameters.
    check_err("trait <forall T> Bad = Comparable");
}

TEST(Checker, AnyTrait_ParamPosition_Ok)
{
    check_ok("let f = func (.x any Printable) -> Int { 1 }; f(42)");
}

// ── Concrete vs predicate position enforcement (LANGUAGE_TYPE §1, §12) ────────

TEST(Checker, StructField_TraitType_Rejected)
{
    check_err("let S = struct (.x Comparable)");
}

TEST(Checker, StructField_AnyTrait_Rejected)
{
    check_err("let S = struct (.x any Printable)");
}

TEST(Checker, StructField_BareSome_Rejected)
{
    check_err("trait <forall T> Drawable { } let S = struct (.d some Drawable)");
}

TEST(Checker, StructField_OwnedSome_Ok)
{
    check_ok("trait <forall T> Drawable { } let S = struct (.d owned some Drawable)");
}

TEST(Checker, StructField_InferHole_Rejected)
{
    check_err("let S = struct (.x _)");
}

TEST(Checker, StructField_Concrete_Ok)
{
    check_ok("let S = struct (.x Int, .y Float)");
}

TEST(Checker, DictKey_TraitType_Rejected)
{
    check_err("let d : [Comparable Int] = empty");
}

TEST(Checker, InferHole_Annotation_Ok)
{
    // `_` is a valid inference hole in annotation position.
    check_ok("let x : _ = 42");
}

TEST(Checker, InferHole_Annotation_StoresInferred_Ok)
{
    check_ok("let x : _ = 42; let y : Int = x");
}

TEST(Checker, InferHole_Annotation_NoValue_Fail)
{
    check_err("let x : _");
}

TEST(Checker, InferHole_PackAnnotation_Ok)
{
    check_ok("let xs : *_ = (1, 2, 3)");
}

TEST(Checker, InferHole_DictValueAnnotation_Ok)
{
    check_ok("let m : [String _] = [\"a\" 1]; let n : [String Int] = m");
}

TEST(Checker, InferHole_ThrowableValueAnnotation_Ok)
{
    check_ok("let f = func () -> Int?IOError { 1 }; let r : _?IOError = f()");
}

TEST(Checker, InferHole_ThrowableErrorAnnotation_Ok)
{
    check_ok("let f = func () -> Int?IOError { 1 }; let r : Int?_ = f()");
}

TEST(Checker, InferHole_ReturnType_Ok)
{
    check_ok("let double = func (.x Int) -> _ { x * 2 }; let y : Int = double(21)");
}

TEST(Checker, InferHole_ReturnType_EmptyBody_Fail)
{
    check_err("let f = func () -> _ { }");
}

TEST(Checker, InferHole_ParamAndReturn_AreGeneric_Ok)
{
    check_ok("let id = func (.x _) -> _ { x }; let a : Int = id(42); let b : String = id(\"hi\")");
}

TEST(Checker, InferHole_GenericStructArg_Ok)
{
    check_ok("let Pair = struct <forall T, forall U> (.first T, .second U);"
             " let p : Pair<_, String> = Pair(.first 42, .second \"hello\");"
             " let x : Int = p.first");
}

// ── pack broadcast typing (Docs/LANGUAGE.md §8.8) ────────────────────────────────

TEST(Checker, PackBroadcast_BinaryScalar_Ok)
{
    check_ok("let xs : *Int = (1, 2, 3); let ys : *Int = *(xs + 1)");
}

TEST(Checker, PackBroadcast_Elementwise_Ok)
{
    check_ok("let xs : *Int = (1, 2, 3); let ys : *Int = (4, 5, 6);"
             " let zs : *Int = *(xs + ys)");
}

TEST(Checker, PackBroadcast_FieldAccess_Ok)
{
    check_ok("let Point = struct (.x Int, .y Int);"
             " let ps : *Point = (Point(.x 1, .y 2), Point(.x 3, .y 4));"
             " let xs : *Int = *(ps.x)");
}

TEST(Checker, StructNormalize_ReturnsNamedTuple_Ok)
{
    check_ok("let Point = struct (.x Int, .y Int);"
             " let p = Point(.x 3, .y 4);"
             " let t = *p;"
             " let n : Int = t.x + t.y");
}

TEST(Checker, StructPropertyGetter_Ok)
{
    check_ok("let Point = struct (.x Int, .y Int);"
             " extend Point { sum { get { self.x + self.y } } }"
             " let p = Point(.x 3, .y 4);"
             " let n : Int = p.sum");
}

TEST(Checker, StructPropertySetter_Ok)
{
    check_ok("let Point = struct (.x Int, .y Int);"
             " extend Point { sum { get { self.x + self.y } set(.v Int) { self.x = v } } }"
             " let p : mut Point = Point(.x 3, .y 4);"
             " p.sum = 10; let n : Int = p.x");
}

TEST(Checker, StructPropertySetterRequiresMutableReceiver_Fail)
{
    check_err("let Point = struct (.x Int, .y Int);"
              " extend Point { sum { get { self.x + self.y } set(.v Int) { self.x = v } } }"
              " let p = Point(.x 3, .y 4); p.sum = 10");
}

TEST(Checker, EnumCasesAndPayloadPatterns_Ok)
{
    check_ok("let Color = enum { Red; Rgb(.r Int, .g Int, .b Int) };"
             " let c : Color = Rgb(.r 1, .g 2, .b 3);"
             " let n : Int = match c { case Red -> 0; case Rgb(.r, .g, .b) -> r + g + b }");
}

TEST(Checker, FirstClassRefValue_Ok)
{
    check_ok("let x : mut Int = 1; let r : ref Int = ref x; r.value = 4; let y : Int = r.value");
}

TEST(Checker, FirstClassRefFieldValue_Ok)
{
    check_ok("let Point = struct (.x Int, .y Int);"
             " let p : mut Point = Point(.x 1, .y 2);"
             " let r : ref Int = ref p.x; r.value = 5; let y : Int = p.x");
}

TEST(Checker, FirstClassRefCannotReturnLocal_Fail)
{
    check_err("let make = func () -> ref Int { let x : mut Int = 1; ref x }; let r = make()");
}

TEST(Checker, FirstClassRefCanReturnCallerOrigin_Ok)
{
    check_ok("let id = func (.x ref mut Int) -> ref Int { x };"
             " let v : mut Int = 1; let r = id(.x ref v); let y : Int = r.value");
}

TEST(Checker, PackBroadcast_AsyncLaunchAndAwaitJoin_Ok)
{
    check_ok("let fetch = func (.id Int) -> async Int { id + 1 };"
             " let run = func () -> async *Int {"
             " let ids : *Int = (1, 2, 3);"
             " let results : *async Int = *(fetch(ids));"
             " let joined : *Int = await results;"
             " joined }");
}

TEST(Checker, PackBroadcast_RequiresPack_Fail)
{
    check_err("let xs : *Int = *(1 + 2)");
}

// ── where-clause constraint solving (Docs/LANGUAGE_TYPE.md §8.4) ───────────────────

TEST(Checker, WhereClause_Conjunction_Ok)
{
    check_ok("let g = func <forall T, forall U where T is Comparable and U is Printable>"
             " (.x T, .y U) -> Int { 1 }; g(1, 2)");
}

TEST(Checker, WhereClause_Conjunction_Fail)
{
    // Bool is not Comparable, violating `T is Comparable`.
    check_err("let g = func <forall T where T is Comparable> (.x T) -> Int { 1 };"
              " g(true)");
}

TEST(Checker, WhereClause_Negation_TypeIdentity_Fail)
{
    // `not U is Float` is violated when U binds to Float.
    check_err("let g = func <forall U where not U is Float> (.y U) -> Int { 1 };"
              " g(1.0)");
}

TEST(Checker, WhereClause_Negation_TypeIdentity_Ok)
{
    // Int is not Float, so `not U is Float` holds.
    check_ok("let g = func <forall U where not U is Float> (.y U) -> Int { 1 };"
             " g(42)");
}

TEST(Checker, WhereClause_Disjunction_Ok)
{
    // `T is Comparable or T is Printable` — Bool is Printable, so it holds.
    check_ok("let g = func <forall T where T is Comparable or T is Printable>"
             " (.x T) -> Int { 1 }; g(true)");
}

TEST(Checker, WhereClause_Disjunction_FirstBranch_Ok)
{
    // Int is Comparable — the first branch satisfies the disjunction.
    check_ok("let g = func <forall T where T is Comparable or T is Numeric>"
             " (.x T) -> Int { 1 }; g(42)");
}

TEST(Checker, WhereClause_Disjunction_Fail)
{
    // A bare positional tuple satisfies neither Comparable nor Numeric.
    check_err("let g = func <forall T where T is Comparable or T is Numeric>"
              " (.x T) -> Int { 1 }; g(())");
}

TEST(Checker, WhereClause_Disjunction_WithNegation_Ok)
{
    // `not T is Float or T is Numeric` — Int is not Float, .first branch holds.
    check_ok("let g = func <forall T where not T is Float or T is Numeric>"
             " (.x T) -> Int { 1 }; g(42)");
}

TEST(Checker, WhereClause_ConjunctionInsideDisjunction_Ok)
{
    // (T is Comparable and T is Hashable) or T is Printable.
    // Bool is Printable (.second branch) even though it is not Comparable.
    check_ok("let g = func <forall T where (T is Comparable and T is Hashable)"
             " or T is Printable> (.x T) -> Int { 1 }; g(true)");
}

TEST(Checker, WhereClause_DisjunctionWithRelation_Ok)
{
    // `T = U or T is Printable` — String is Printable, .second branch holds.
    check_ok("let g = func <forall T, forall U where T = U or T is Printable>"
             " (.x T, .y U) -> Int { 1 }; g(\"a\", 1)");
}

TEST(Checker, WhereClause_DisjunctionWithRelation_Fail)
{
    // `T = U or T is Numeric` — a positional tuple is neither equal to U (Int)
    // nor Numeric, so both branches definitively fail.
    check_err("let g = func <forall T, forall U where T = U or T is Numeric>"
              " (.x T, .y U) -> Int { 1 }; g((), 1)");
}

// ── Associated types (Docs/LANGUAGE_TYPE.md §8.5) ─────────────────────────────────

TEST(Checker, AssociatedType_Ok)
{
    // A trait may declare an associated type bound to a concrete type expr.
    check_ok("trait <forall Q> Queryable { associated ElementType = Q }");
}

TEST(Checker, AssociatedType_DottedPath_Ok)
{
    // The bound may be a dotted type path (`Q.ElementType`).
    check_ok("trait <forall Q> Queryable { associated ElementType = Q.ElementType }");
}

TEST(Checker, AssociatedType_NonConcrete_Rejected)
{
    // Associated types must be concrete — a predicate is rejected.
    check_err("trait <forall Q> Queryable { associated ElementType = any Printable }");
}

TEST(Checker, AssociatedType_MultipleMembers_Ok)
{
    check_ok("trait <forall Q> Pairing {"
             " associated KeyType = Q "
             " associated ValueType = Q.Inner }");
}

TEST(Checker, AssociatedType_WithMethodConformance_Ok)
{
    check_ok(R"(
        trait <forall Q> Queryable {
            associated ElementType = Q
            next(.self Q) -> Int
        }
        let Box = struct (.v Int)
        extend Box { next(.self Box) -> Int { self.v } }
        let q : some Queryable = Box(.v 7)
    )");
}

TEST(Checker, AssociatedType_MethodReturnConformance_Ok)
{
    check_ok(R"(
        trait <forall Q> Queryable { associated ElementType = Int; next(.self Q) -> ElementType }
        let Box = struct (.v Int)
        extend Box { next(.self Box) -> Int { self.v } }
        let q : some Queryable = Box(.v 7)
    )");
}

TEST(Checker, AssociatedType_MethodReturnConformance_Fail)
{
    check_err(R"(
        trait <forall Q> Queryable { associated ElementType = Int; next(.self Q) -> ElementType }
        let Box = struct (.v String)
        extend Box { next(.self Box) -> String { self.v } }
        let q : some Queryable = Box(.v "bad")
    )");
}

// ── Generic parameter introducers (Docs/LANGUAGE.md §11.1) ────────────────────────

TEST(Checker, GenericIntroducer_AllForall_Ok)
{
    check_ok("let g = func <forall T, forall U> (.x T, .y U) -> Int { 1 }; g(1, 2)");
}

TEST(Checker, GenericIntroducer_AnyConstrained_Ok)
{
    check_ok("let g = func <any Comparable V, any Comparable W> (.x V, .y W) -> Int { 1 };"
             " g(1, 2)");
}

TEST(Checker, GenericIntroducer_AnyConstrained_Fail)
{
    // Bool is not Comparable.
    check_err("let g = func <any Comparable V> (.x V) -> Int { 1 }; g(true)");
}

TEST(Checker, GenericIntroducer_BareTrait_Rejected)
{
    // A trait constraint requires the `any` introducer — bare `Comparable V`
    // is not a valid generic parameter.
    check_err("let g = func <Comparable V> (.x V) -> Int { 1 }; g(1)");
}

TEST(Checker, GenericIntroducer_SharedForall_Rejected)
{
    // The old `<forall T, U>` form (one introducer covering two names) is no
    // longer accepted — every parameter needs its own introducer.
    check_err("let g = func <forall T, U> (.x T, .y U) -> Int { 1 }; g(1, 2)");
}

TEST(Checker, GenericIntroducer_MixedAnyForall_Ok)
{
    check_ok("let g = func <any Numeric T, forall U> (.x T, .y U) -> Int { 1 };"
             " g(1, \"a\")");
}

// ── Combined predicate generic constraints (Docs/LANGUAGE_TYPE.md §6.1/§6.4) ───────

TEST(Checker, GenericConstraint_Conjunction_Ok)
{
    // Int satisfies both Comparable and Hashable.
    check_ok("let f = func <any (Comparable & Hashable) S> (.x S) -> Int { 1 };"
             " f(42)");
}

TEST(Checker, GenericConstraint_Conjunction_Fail)
{
    // Bool is Hashable but not Comparable, so the conjunction is unmet.
    check_err("let f = func <any (Comparable & Hashable) S> (.x S) -> Int { 1 };"
              " f(true)");
}

TEST(Checker, GenericConstraint_Disjunction_Ok)
{
    // Bool is Printable, satisfying the disjunction.
    check_ok("let f = func <any (Numeric | Printable) S> (.x S) -> Int { 1 };"
             " f(true)");
}

TEST(Checker, GenericConstraint_Disjunction_Fail)
{
    // A positional tuple satisfies neither Numeric nor Printable.
    check_err("let f = func <any (Numeric | Printable) S> (.x S) -> Int { 1 };"
              " f(())");
}

TEST(Checker, GenericConstraint_Complement_Ok)
{
    // Int is Numeric and not Float.
    check_ok("let f = func <any (Numeric & ~Float) S> (.x S) -> Int { 1 };"
             " f(42)");
}

TEST(Checker, GenericConstraint_Complement_Fail)
{
    // Float is Numeric but is Float, violating `~Float`.
    check_err("let f = func <any (Numeric & ~Float) S> (.x S) -> Int { 1 };"
              " f(1.0)");
}

TEST(Checker, GenericConstraint_TraitAlias_Ok)
{
    // A named trait combination is enforced at the call site.
    check_ok("trait ReadWrite = Comparable & Hashable;"
             " let f = func <any ReadWrite S> (.x S) -> Int { 1 }; f(42)");
}

TEST(Checker, ConstrainedExtend_Queryable_Ok)
{
    // Constrained extensions may bind a generic receiver type and a trait
    // constraint in the `extend <any Trait C> C { ... }` form.
    check_ok(R"(
        trait <forall Q> Queryable { next(.self Q) -> Int }
        let Box = struct (.v Int)
        extend Box { next(.self Box) -> Int { self.v } }
        extend <any Queryable C> C { peek(.self C) -> Int { self.next() } }
    )");
}

TEST(Checker, GenericConstraint_TraitAlias_Fail)
{
    check_err("trait ReadWrite = Comparable & Hashable;"
              " let f = func <any ReadWrite S> (.x S) -> Int { 1 }; f(true)");
}

// ── where type (in)equality relations (Docs/LANGUAGE.md §11.4) ─────────────────────

TEST(Checker, WhereClause_Inequality_Ok)
{
    check_ok("let g = func <forall T, forall U, where T != U> (.x T, .y U) -> Int { 1 };"
             " g(1, \"a\")");
}

TEST(Checker, WhereClause_Inequality_Fail)
{
    // T and U both bind to Int, violating `T != U`.
    check_err("let g = func <forall T, forall U, where T != U> (.x T, .y U) -> Int { 1 };"
              " g(1, 2)");
}

TEST(Checker, WhereClause_Equality_Ok)
{
    check_ok("let g = func <forall T, forall U where T = U> (.x T, .y U) -> Int { 1 };"
             " g(1, 2)");
}

TEST(Checker, WhereClause_Equality_Fail)
{
    // T binds Int, U binds String, violating `T = U`.
    check_err("let g = func <forall T, forall U where T = U> (.x T, .y U) -> Int { 1 };"
              " g(1, \"a\")");
}

// ── Generic struct type aliases / instantiation (Docs/LANGUAGE_TYPE.md §9.2) ───────

TEST(Checker, GenericStructAlias_Instantiate_Ok)
{
    check_ok("let Pair = struct <forall T, forall U> (.first T, .second U);"
             " use IP = Pair<Int, String>;"
             " let p : IP = Pair(.first 42, .second \"hi\")");
}

TEST(Checker, GenericStructAlias_FieldMismatch_Fail)
{
    check_err("let Pair = struct <forall T, forall U> (.first T, .second U);"
              " use IP = Pair<Int, String>;"
              " let p : IP = Pair(.first \"wrong\", .second \"hi\")");
}

TEST(Checker, GenericStructAlias_ArityError_Fail)
{
    check_err("let Pair = struct <forall T, forall U> (.first T, .second U);"
              " use IP = Pair<Int>");
}

TEST(Checker, GenericStructAlias_InferHolesInAngleArgs_Ok)
{
    check_ok("let Pair = struct <forall T, forall U> (.first T, .second U);"
             " let p : Pair<_, String> = Pair(.first 42, .second \"hi\")");
    check_ok("let Pair = struct <forall T, forall U> (.first T, .second U);"
             " let p : Pair<_, _> = Pair(.first 42, .second \"hi\")");
}

TEST(Checker, GenericStructAlias_CallStyleIsValueConstruction_Ok)
{
    check_ok("let Pair = struct <forall T, forall U> (.first T, .second U);"
             " let p = Pair(Int, String)");
}

TEST(Checker, TypeValueDoesNotSatisfyInstanceType_Fail)
{
    check_err("let x : Int = Int");
}

TEST(Checker, TypeValueAliasWorksInTypeContext_Ok)
{
    check_ok("let MyInt = Int; let x : MyInt = 42");
}

TEST(Checker, GenericStructAlias_InnerShadowDoesNotLeak_Ok)
{
    check_ok("let Box = struct <forall T> (.outer T);"
             " { let Box = struct <forall T> (.inner T); use Local = Box<Int>;"
             "   let local : Local = Box(.inner 1) };"
             " use Outer = Box<Int>; let outer : Outer = Box(.outer 1)");
}

TEST(Checker, GenericStructAlias_InnerShadowTypeAnnotationDoesNotLeak_Ok)
{
    check_ok("let Pair = struct <forall T, forall U> (.outer T, .label U);"
             " { let Pair = struct <forall T, forall U> (.inner T, .name U);"
             "   let local : Pair<Int, String> = Pair(.inner 1, .name \"local\") };"
             " let outer : Pair<Int, String> = Pair(.outer 1, .label \"outer\")");
}

// ── async must be the outermost qualifier (Docs/LANGUAGE_TYPE.md §4.4) ─────────────

TEST(Checker, AsyncOutermost_Nested_Fail)
{
    check_err("let x : mut async Int = 1");
}

TEST(Checker, AsyncOutermost_Ok)
{
    check_ok("let f = func (.n Int) -> async Int { 1 }");
}

TEST(Checker, AsyncImplicitReturn_Ok)
{
    // A plain T is assignable to an `async T` return without an explicit await.
    check_ok("let f = func (.n Int) -> async Int { n }");
}

TEST(Checker, AwaitAsyncInAsyncReturn_Unwraps_Ok)
{
    check_ok("let f = func () -> async Int { 1 }; let g = func () -> async Int { await f() }");
}

TEST(Checker, AwaitAsyncInNonAsyncReturn_Fail)
{
    check_err("let f = func () -> async Int { 1 }; let g = func () -> Int { await f() }");
}

TEST(Checker, AwaitTopLevel_Fail)
{
    check_err("let f = func () -> async Int { 1 }; await f()");
}

TEST(Checker, AwaitNonAsync_Fail)
{
    check_err("let f = func () -> async Int { await 1 }");
}

TEST(Checker, AwaitPackOfAsyncJoins_Ok)
{
    check_ok("let f = func () -> async Int { 1 };"
             " let g = func () -> async *Int { let xs : *async Int = (f(), f()); await xs }");
}

TEST(Checker, AwaitPackRequiresAsyncElements_Fail)
{
    check_err("let g = func () -> async *Int { let xs : *Int = (1, 2); await xs }");
}

TEST(Checker, TryOptionalAwaitAsyncThrowable_Ok)
{
    check_ok("let fail = func () -> async Int?IOError { throw IOError };"
             " let g = func () -> async Int? { try? await fail() }");
}

TEST(Checker, TryOptionalAsyncThrowablePropagatesAsync_Ok)
{
    check_ok("let fail = func () -> async Int?IOError { throw IOError };"
             " let g = func () -> async Int? { try? fail() }");
}

TEST(Checker, TryPlainAwaitAsyncThrowableReturn_Ok)
{
    check_ok("let read = func () -> async Int?IOError { throw IOError };"
             " let run = func () -> async Int?IOError { try await read() }");
}

TEST(Checker, TryPlainSyncThrowableInAsyncReturn_Ok)
{
    check_ok("let read = func () -> Int?IOError { throw IOError };"
             " let run = func () -> async Int?IOError { try read() }");
}

TEST(Checker, TryPlainAwaitAsyncThrowableErrorMismatch_Fail)
{
    check_err("let read = func () -> async Int?IOError { throw IOError };"
              " let run = func () -> async Int?ParseError { try await read() }");
}

TEST(Checker, CatchAwaitAsyncThrowable_Ok)
{
    check_ok("let fail = func () -> async Int?IOError { throw IOError };"
             " let g = func () -> async Int { await fail() catch IOError e { 7 } }");
}

TEST(Checker, CatchAsyncThrowablePropagatesAsync_Ok)
{
    check_ok("let fail = func () -> async Int?IOError { throw IOError };"
             " let g = func () -> async Int { fail() catch IOError e { 7 } }");
}

TEST(Checker, CatchAsyncThrowableUnhandledErrorRemainsAsyncThrowable_Fail)
{
    check_err("let fail = func () -> async Int?IOError { throw IOError };"
              " let g = func () -> async Int { fail() catch ParseError e { 7 } }");
}

TEST(Checker, AsyncPropagatesThroughOptionalFieldAccess_Ok)
{
    check_ok("let fetch = func () -> async (.name String)? { (.name \"Ada\") };"
             " let pending = fetch(); let name : async String? = pending?.name");
}

TEST(Checker, AsyncOptionalFieldAccessResultIsAsync_Fail)
{
    check_err("let fetch = func () -> async (.name String)? { (.name \"Ada\") };"
              " let pending = fetch(); let name : String? = pending?.name");
}

TEST(Checker, AsyncPropagatesThroughMethodCall_Ok)
{
    check_ok("extend Int { double(.self Int) -> Int { self * 2 } }"
             " let fetch = func () -> async Int { 21 };"
             " let pending = fetch(); let y : async Int = pending.double()");
}

TEST(Checker, AsyncPropagatesThroughFunctionArgument_Ok)
{
    check_ok("let fetch = func () -> async Int { 41 };"
             " let inc = func (.x Int) -> Int { x + 1 };"
             " let y : async Int = inc(fetch())");
    check_ok("let fetch = func () -> async Int { 41 };"
             " let add = func (.x Int, .y Int) -> Int { x + y };"
             " let y : async Int = add(1, fetch())");
}

TEST(Checker, AsyncFunctionArgumentResultIsAsync_Fail)
{
    check_err("let fetch = func () -> async Int { 41 };"
              " let inc = func (.x Int) -> Int { x + 1 };"
              " let y : Int = inc(fetch())");
}

TEST(Checker, AsyncPropagatesThroughMethodArgument_Ok)
{
    check_ok("extend Int { add(.self Int, .other Int) -> Int { self + other } }"
             " let fetch = func () -> async Int { 41 };"
             " let y : async Int = 1.add(fetch())");
}

TEST(Checker, AsyncMethodArgumentResultIsAsync_Fail)
{
    check_err("extend Int { add(.self Int, .other Int) -> Int { self + other } }"
              " let fetch = func () -> async Int { 41 };"
              " let y : Int = 1.add(fetch())");
}

TEST(Checker, AsyncOptionalMethodCallWrapsBothAsyncAndOptional_Ok)
{
    check_ok("extend Int { double(.self Int) -> Int { self * 2 } }"
             " let fetch = func () -> async Int? { 21 };"
             " let pending = fetch(); let y : async Int? = pending?.double()");
}

TEST(Checker, AsyncPropagatesThroughArithmetic_Ok)
{
    check_ok("let fetch = func () -> async Int { 21 };"
             " let pending = fetch(); let y : async Int = pending + 1");
}

TEST(Checker, AsyncPropagatesThroughComparison_Ok)
{
    check_ok("let fetch = func () -> async Int { 21 };"
             " let pending = fetch(); let y : async Bool = pending > 1");
}

TEST(Checker, AsyncPropagatesThroughLogical_Ok)
{
    check_ok("let flag = func () -> async Bool { true };"
             " let pending = flag(); let y : async Bool = pending and true");
    check_ok("let flag = func () -> async Bool { false };"
             " let pending = flag(); let y : async Bool = pending or true");
}

TEST(Checker, AsyncLogicalResultIsAsync_Fail)
{
    check_err("let flag = func () -> async Bool { true };"
              " let pending = flag(); let y : Bool = pending and true");
}

TEST(Checker, AsyncPropagatesThroughUnary_Ok)
{
    check_ok("let fetch = func () -> async Int { 21 };"
             " let pending = fetch(); let y : async Int = -pending");
    check_ok("let flag = func () -> async Bool { true };"
             " let pending = flag(); let y : async Bool = not pending");
}

TEST(Checker, AsyncUnaryResultIsAsync_Fail)
{
    check_err("let flag = func () -> async Bool { true };"
              " let pending = flag(); let y : Bool = not pending");
}

TEST(Checker, AsyncPropagatesThroughIsExpr_Ok)
{
    check_ok("let fetch = func () -> async Int { 21 };"
             " let pending = fetch(); let y : async Bool = pending is Int");
}

TEST(Checker, AsyncIsExprResultIsAsync_Fail)
{
    check_err("let fetch = func () -> async Int { 21 };"
              " let pending = fetch(); let y : Bool = pending is Int");
}

TEST(Checker, AsyncIfConditionPropagatesResult_Ok)
{
    check_ok("let flag = func () -> async Bool { true };"
             " let y : async Int = if flag() { 21 } else { 0 }");
}

TEST(Checker, AsyncIfConditionResultIsAsync_Fail)
{
    check_err("let flag = func () -> async Bool { true };"
              " let y : Int = if flag() { 21 } else { 0 }");
}

TEST(Checker, AsyncMatchSubjectPropagatesResult_Ok)
{
    check_ok("let fetch = func () -> async Int { 21 };"
             " let pending = fetch(); let y : async Int = match pending { case Int i -> i; case _ "
             "-> 0 }");
}

TEST(Checker, AsyncMatchSubjectResultIsAsync_Fail)
{
    check_err(
        "let fetch = func () -> async Int { 21 };"
        " let pending = fetch(); let y : Int = match pending { case Int i -> i; case _ -> 0 }");
}

// ── throwable propagation and handling ───────────────────────────────────────

TEST(Checker, TryPlain_RequiresThrowableReturn_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let run = func () -> Int?IOError { try read() }");
}

TEST(Checker, TryPlain_NonThrowableReturn_Fail)
{
    check_err("let read = func () -> Int?IOError { 1 };"
              " let run = func () -> Int { try read() }");
}

TEST(Checker, TryPlain_TopLevelPropagation_Fail)
{
    check_err("let read = func () -> Int?IOError { 1 }; let x = try read()");
}

TEST(Checker, TryPlain_ReturnHoleInfersThrowable_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let run = func () -> _ { try read() };"
             " let r : Int?IOError = run()");
}

TEST(Checker, TryPlain_ReturnHoleCombinesErrors_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let parse = func () -> Int?ParseError { 2 };"
             " let run = func () -> _ { try read(); try parse() };"
             " let r : Int?(IOError | ParseError) = run()");
}

TEST(Checker, TryPlain_ErrorHoleInfersErrorType_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let run = func () -> Int?_ { try read() };"
             " let r : Int?IOError = run()");
}

TEST(Checker, TryPlain_ErrorHolePreservesValueType_Fail)
{
    check_err("let read = func () -> Int?IOError { 1 };"
              " let run = func () -> String?_ { try read() }");
}

TEST(Checker, TryPlain_ErrorHoleCombinesErrors_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let parse = func () -> Int?ParseError { 2 };"
             " let run = func () -> Int?_ { try read(); try parse() };"
             " let r : Int?(IOError | ParseError) = run()");
}

TEST(Checker, ThrowExpr_AssignableToThrowableReturn_Ok)
{
    check_ok("let fail = func () -> Int?IOError { throw IOError }");
}

TEST(Checker, ThrowExpr_UntypedPayloadInfersErrorType_Ok)
{
    check_ok("let fail = func () -> Int?String { throw \"oops\" }");
}

TEST(Checker, ThrowExpr_UntypedPayloadMustMatchReturnError_Fail)
{
    check_err("let fail = func () -> Int?IOError { throw \"oops\" }");
}

TEST(Checker, ThrowExpr_LowercaseIdentifierPayloadInfersErrorType_Ok)
{
    check_ok("let message = \"oops\"; let fail = func () -> Int?String { throw message }");
}

TEST(Checker, ThrowExpr_ExplicitTagControlsErrorType_Ok)
{
    check_ok("let fail = func () -> Int?IOError { throw IOError \"oops\" }");
}

TEST(Checker, ThrowExpr_ExplicitTagMustMatchReturnError_Fail)
{
    check_err("let fail = func () -> Int?String { throw IOError \"oops\" }");
}

TEST(Checker, TryOptional_SuppressesError_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let run = func () -> Int? { try? read() }");
}

TEST(Checker, TryOptional_RequiresThrowableOperand_Fail)
{
    check_err("let x = try? 1");
}

TEST(Checker, TryForce_UnwrapsThrowableValue_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let x : Int = try! read()");
}

TEST(Checker, TryForce_RequiresThrowableOperand_Fail)
{
    check_err("let x = try! 1");
}

TEST(Checker, Catch_ReturnTypeIncludesHandler_Ok)
{
    check_ok("let read = func () -> Int?IOError { 1 };"
             " let x : Int = read() catch IOError e { 0 }");
}

TEST(Checker, Catch_DefaultHandlerReturnsValue_Ok)
{
    check_ok("let fail = func () -> Int?IOError { throw IOError };"
             " let x : Int = fail() catch { 0 }");
}

TEST(Checker, Catch_DefaultHandlerMustMatchValueType_Fail)
{
    check_err("let fail = func () -> Int?IOError { throw IOError };"
              " let x : Int = fail() catch { \"bad\" }");
}

TEST(Checker, Catch_TypedArmWithoutBindingNarrows_Ok)
{
    check_ok("let read = func () -> Int?(IOError | ParseError) { 1 };"
             " let x : Int?ParseError = read() catch IOError { 0 }");
}

TEST(Checker, Catch_TypedArmWithoutBindingCompletesUnion_Ok)
{
    check_ok("let read = func () -> Int?(IOError | ParseError) { 1 };"
             " let x : Int = read() catch IOError { 0 } catch ParseError { 0 }");
}

TEST(Checker, CatchAllHandlerBindingHasErrorType_Ok)
{
    check_ok("let fail = func () -> Int?String { throw \"oops\" };"
             " let x : Int = fail() catch { e -> 0; let msg : String = e; 0 }");
}

TEST(Checker, CatchAllHandlerBindingHasErrorType_Fail)
{
    check_err("let fail = func () -> Int?String { throw \"oops\" };"
              " let x : Int = fail() catch { e -> 0; let msg : Int = e; 0 }");
}

TEST(Checker, Catch_HandlerMustReturnValueType_Fail)
{
    check_err("let read = func () -> Int?IOError { 1 };"
              " let x : Int = read() catch IOError e { \"bad\" }");
}

TEST(Checker, Catch_HandlerCannotWidenValueType_Fail)
{
    check_err("let read = func () -> Int?IOError { 1 };"
              " let x : Int | String = read() catch IOError { \"bad\" }");
}

TEST(Checker, Catch_AllowsUnionErrorArmNarrowing_Ok)
{
    check_ok("let read = func () -> Int?(IOError | ParseError) { 1 };"
             " let x : Int?ParseError = read() catch IOError e { 0 }");
}

TEST(Checker, Catch_AllUnionErrorArmsNarrowToValue_Ok)
{
    check_ok("let read = func () -> Int?(IOError | ParseError) { 1 };"
             " let x : Int = read() catch IOError e { 0 } catch ParseError e { 0 }");
}

TEST(Checker, Catch_RejectsNonOverlappingErrorArm_Fail)
{
    check_err("let read = func () -> Int?IOError { 1 };"
              " let x : Int = read() catch ParseError e { 0 }");
}

// ── ref parameter checking ───────────────────────────────────────────────────

TEST(Checker, RefCall_MutableReference_Ok)
{
    check_ok("let bump = func (.x ref mut Int) -> Int { x = x + 1; x };"
             " let n : mut Int = 1; let r : Int = bump(ref n)");
}

TEST(Checker, RefCall_ReadOnlyReference_Ok)
{
    check_ok("let get = func (.x ref Int) -> Int { x };"
             " let n = 1; let r : Int = get(ref n)");
}

TEST(Checker, RefCall_ReadOnlyReferenceAssign_Fail)
{
    check_err("let bump = func (.x ref Int) -> Int { x = x + 1; x };"
              " let n : mut Int = 1; bump(ref n)");
}

TEST(Checker, RefTupleFieldType_Ok)
{
    check_ok("let Box = struct (.x ref Int)");
}

TEST(Checker, RefParameterPrefixSyntax_Fail)
{
    check_err("let bump = func (ref .x Int) -> Int { x };");
}

TEST(Checker, RefCall_MissingRefMarker_Fail)
{
    check_err("let bump = func (.x ref mut Int) -> Int { x };"
              " let n : mut Int = 1; bump(n)");
}

TEST(Checker, RefCall_ImmutableBinding_Fail)
{
    check_err("let bump = func (.x ref mut Int) -> Int { x };"
              " let n = 1; bump(ref n)");
}

TEST(Checker, RefCall_RefMarkerForNonRef_Fail)
{
    check_err("let id = func (.x Int) -> Int { x };"
              " let n : mut Int = 1; id(ref n)");
}

TEST(Checker, RefCall_AmpSyntax_Fail)
{
    check_err("let bump = func (.x ref mut Int) -> Int { x };"
              " let n : mut Int = 1; bump(&n)");
}

TEST(Checker, RefCall_NamedArgument_Ok)
{
    check_ok("let add = func (.x ref mut Int, .y Int) -> Int { x = x + y; x };"
             " let n : mut Int = 3; let r : Int = add(.y 4, .x ref n)");
}

TEST(Checker, RefCall_FieldMutableBinding_Ok)
{
    check_ok("let Box = struct (.x Int); let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
             " let b : mut _ = Box(.x 1); let r : Int = bump(ref b.x)");
}

TEST(Checker, RefCall_ChainedFieldMutableBinding_Ok)
{
    check_ok("let Box = struct (.x Int); let Outer = struct (.inner Box);"
             " let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
             " let o : mut _ = Outer(.inner Box(.x 1)); let r : Int = bump(ref o.inner.x)");
}

TEST(Checker, RefCall_ListIndexMutableBinding_Ok)
{
    check_ok("let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
             " let xs : mut *Int = (1, 2, 3); let r : Int = bump(ref xs.0)");
}

TEST(Checker, RefCall_ChainedListIndexMutableBinding_Ok)
{
    check_ok("let Box = struct (.xs *Int);"
             " let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
             " let b : mut _ = Box(.xs (1, 2, 3)); let r : Int = bump(ref b.xs.0)");
}

TEST(Checker, RefCall_ListIndexExpression_Fail)
{
    check_err("let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
              " let xs : mut *Int = (1, 2, 3); bump(ref at(xs, 1))");
}

TEST(Checker, RefCall_FieldImmutableBinding_Fail)
{
    check_err("let Box = struct (.x Int); let bump = func (.v ref mut Int) -> Int { v };"
              " let b = Box(.x 1); bump(ref b.x)");
}

TEST(Checker, RefCall_ChainedFieldImmutableBinding_Fail)
{
    check_err("let Box = struct (.x Int); let Outer = struct (.inner Box);"
              " let bump = func (.v ref mut Int) -> Int { v };"
              " let o = Outer(.inner Box(.x 1)); bump(ref o.inner.x)");
}

TEST(Checker, RefCall_ListIndexImmutableBinding_Fail)
{
    check_err("let bump = func (.v ref mut Int) -> Int { v };"
              " let xs : *Int = (1, 2, 3); bump(ref xs.0)");
}

TEST(Checker, RefCall_OptionalFieldMutableBinding_Fail)
{
    check_err("let Box = struct (.x Int); let bump = func (.v ref mut Int) -> Int { v };"
              " let b : mut Box? = nil; bump(ref b?.x)");
}

TEST(Checker, RefCall_NamedArgument_MissingRefMarker_Fail)
{
    check_err("let add = func (.x ref mut Int, .y Int) -> Int { x };"
              " let n : mut Int = 3; add(.y 4, .x n)");
}

TEST(Checker, RefCall_NamedArgument_RefMarkerForNonRef_Fail)
{
    check_err("let add = func (.x ref mut Int, .y Int) -> Int { x };"
              " let n : mut Int = 3; add(.y ref n, .x ref n)");
}

TEST(Checker, RefClosureCapture_LocalCall_Ok)
{
    check_ok("let run = func (.x ref Int) -> Int { let get = func () -> Int { x }; get() };"
             " let n : mut Int = 3; run(ref n)");
}

TEST(Checker, RefReturn_Parameter_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };");
}

TEST(Checker, RefReturn_MutableParameter_Ok)
{
    check_ok("let id = func (.x ref mut Int) -> ref mut Int { x };");
}

TEST(Checker, RefReturn_IfParameter_Ok)
{
    check_ok("let pick = func (.x ref Int) -> ref Int { if true { x } else { x } };");
}

TEST(Checker, RefReturn_MatchParameter_Ok)
{
    check_ok("let pick = func (.x ref Int, .flag Bool) -> ref Int { "
             "match flag { case true -> x; case _ -> x } };");
}

TEST(Checker, RefReturn_TupleParameter_Ok)
{
    check_ok("let pair = func (.x ref Int) -> (ref Int, Int) { (x, 0) };");
}

TEST(Checker, RefReturn_NamedTupleParameter_Ok)
{
    check_ok("let pair = func (.x ref Int) -> (.value ref Int, .n Int) { (.value x, .n 0) };");
}

TEST(Checker, RefReturn_PackParameter_Ok)
{
    check_ok("let xs = func (.x ref Int) -> *ref Int { (x, x) };");
}

TEST(Checker, RefReturn_DictParameter_Ok)
{
    check_ok("let m = func (.x ref Int) -> [String ref Int] { [\"x\" x] };");
}

TEST(Checker, RefReturn_StructParameter_Ok)
{
    check_ok("let Box = struct (.value ref Int);"
             " let make = func (.x ref Int) -> Box { Box(.value x) };");
}

TEST(Checker, RefReturn_ShadowedParameter_Fail)
{
    check_err("let bad = func (.x ref Int) -> ref Int { let x = 1; x };");
}

TEST(Checker, RefReturn_ShadowedTupleParameter_Fail)
{
    check_err("let bad = func (.x ref Int) -> (ref Int, Int) { let x = 1; (x, 0) };");
}

TEST(Checker, RefReturn_ShadowedPackParameter_Fail)
{
    check_err("let bad = func (.x ref Int) -> *ref Int { let x = 1; (x, x) };");
}

TEST(Checker, RefReturn_ShadowedDictParameter_Fail)
{
    check_err("let bad = func (.x ref Int) -> [String ref Int] { let x = 1; [\"x\" x] };");
}

TEST(Checker, RefReturn_ShadowedStructParameter_Fail)
{
    check_err("let Box = struct (.value ref Int);"
              " let bad = func (.x ref Int) -> Box { let x = 1; Box(.value x) };");
}

TEST(Checker, RefClosureCapture_Returned_Fail)
{
    check_err("let make = func (.x ref Int) -> () -> Int { let get = func () -> Int { x }; get };");
}

TEST(Checker, RefClosureCapture_ReturnedTuple_Fail)
{
    check_err("let make = func (.x ref Int) -> _ { let get = func () -> Int { x }; (get, 0) };");
}

TEST(Checker, RefClosureCapture_ReturnedDict_Fail)
{
    check_err(
        "let make = func (.x ref Int) -> _ { let get = func () -> Int { x }; [\"get\" get] };");
}

TEST(Checker, RefClosureCapture_DestructuredTupleReturned_Fail)
{
    check_err("let make = func (.x ref Int) -> () -> Int { let pair = (func () -> Int { x }, 0);"
              " let (get, _) = pair; get };");
}

TEST(Checker, RefClosureCapture_DestructuredNamedTupleReturned_Fail)
{
    check_err("let make = func (.x ref Int) -> () -> Int { let pair = (.get func () -> Int { x },"
              " .n 0); let (.get, .n) = pair; get };");
}

TEST(Checker, RefClosureCapture_IfReturned_Fail)
{
    check_err("let make = func (.x ref Int, .flag Bool) -> _ { if flag { func () -> Int { x } }"
              " else { func () -> Int { 0 } } };");
}

TEST(Checker, RefClosureCapture_MatchReturned_Fail)
{
    check_err("let make = func (.x ref Int, .flag Bool) -> _ { match flag { case true -> func ()"
              " -> Int { x }; case _ -> func () -> Int { 0 } } };");
}

TEST(Checker, RefReturningCall_CallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let relay = func (.x ref Int) -> ref Int { id(ref x) };");
}

TEST(Checker, RefReturningCall_MatchCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let pick = func (.x ref Int, .flag Bool) -> ref Int { match flag {"
             " case true -> id(ref x); case _ -> id(ref x) } };");
}

TEST(Checker, RefReturningCall_IfCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let pick = func (.x ref Int, .flag Bool) -> ref Int {"
             " if flag { id(ref x) } else { id(ref x) } };");
}

TEST(Checker, RefReturningCall_LocalAliasCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let relay = func (.x ref Int) -> ref Int { let r = id(ref x); r };");
}

TEST(Checker, RefReturningCall_DestructuredTupleAliasCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let relay = func (.x ref Int) -> ref Int { let pair = (id(ref x), 0);"
             " let (r, _) = pair; r };");
}

TEST(Checker, RefReturningCall_DestructuredNamedTupleAliasCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let relay = func (.x ref Int) -> ref Int { let pair = (.r id(ref x), .n 0);"
             " let (.r, .n) = pair; r };");
}

TEST(Checker, RefReturningCall_AliasChainCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let relay = func (.x ref Int) -> ref Int { let r = id(ref x); let s = r; s };");
}

TEST(Checker, RefReturningCall_LocalAliasTupleCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let pair = func (.x ref Int) -> (ref Int, Int) { let r = id(ref x); (r, 0) };");
}

TEST(Checker, RefReturningCall_DestructuredAliasTupleCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let pair = func (.x ref Int) -> (ref Int, Int) { let source = (id(ref x), 0);"
             " let (r, _) = source; (r, 1) };");
}

TEST(Checker, RefReturningCall_DestructuredAliasNamedTupleCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let pair = func (.x ref Int) -> (.value ref Int, .n Int) {"
             " let source = (id(ref x), 0); let (r, _) = source; (.value r, .n 1) };");
}

TEST(Checker, RefReturningCall_LocalAliasDictCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let m = func (.x ref Int) -> [String ref Int] { let r = id(ref x); [\"x\" r] };");
}

TEST(Checker, RefReturningCall_DestructuredAliasDictCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let m = func (.x ref Int) -> [String ref Int] { let source = (id(ref x), 0);"
             " let (r, _) = source; [\"x\" r] };");
}

TEST(Checker, RefReturningCall_LocalAliasStructCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let Box = struct (.value ref Int);"
             " let make = func (.x ref Int) -> Box { let r = id(ref x); Box(.value r) };");
}

TEST(Checker, RefReturningCall_DestructuredAliasStructCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let Box = struct (.value ref Int);"
             " let make = func (.x ref Int) -> Box { let source = (id(ref x), 0);"
             " let (r, _) = source; Box(.value r) };");
}

TEST(Checker, RefReturningCall_TupleCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let pair = func (.x ref Int) -> (ref Int, Int) { (id(ref x), 0) };");
}

TEST(Checker, RefReturningCall_NamedTupleCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let pair = func (.x ref Int) -> (.value ref Int, .n Int) {"
             " (.value id(ref x), .n 0) };");
}

TEST(Checker, RefReturningCall_PackCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let xs = func (.x ref Int) -> *ref Int { (id(ref x), id(ref x)) };");
}

TEST(Checker, RefReturningCall_DictCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let m = func (.x ref Int) -> [String ref Int] { [\"x\" id(ref x)] };");
}

TEST(Checker, RefReturningCall_StructCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let Box = struct (.value ref Int);"
             " let make = func (.x ref Int) -> Box { Box(.value id(ref x)) };");
}

TEST(Checker, RefReturningCall_StructIfCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let Box = struct (.value ref Int);"
             " let make = func (.x ref Int, .flag Bool) -> Box {"
             " Box(.value if flag { id(ref x) } else { id(ref x) }) };");
}

TEST(Checker, RefReturningCall_StructMatchCallerOriginRelay_Ok)
{
    check_ok("let id = func (.x ref Int) -> ref Int { x };"
             " let Box = struct (.value ref Int);"
             " let make = func (.x ref Int, .flag Bool) -> Box {"
             " Box(.value match flag { case true -> id(ref x); case _ -> id(ref x) }) };");
}

TEST(Checker, RefReturningCall_CurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> _ { let n = 1; let r = id(ref n); r };");
}

TEST(Checker, RefReturningCall_LocalAliasCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> ref Int { let n = 1; let r = id(ref n); r };");
}

TEST(Checker, RefReturningCall_DestructuredTupleAliasCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> ref Int { let n = 1; let pair = (id(ref n), 0);"
              " let (r, _) = pair; r };");
}

TEST(Checker, RefReturningCall_DestructuredNamedTupleAliasCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> ref Int { let n = 1; let pair = (.r id(ref n), .n 0);"
              " let (.r, .n) = pair; r };");
}

TEST(Checker, RefReturningCall_AliasChainCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> ref Int { let n = 1; let r = id(ref n); let s = r; s };");
}

TEST(Checker, RefReturningCall_LocalAliasTupleCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> (ref Int, Int) { let n = 1; let r = id(ref n); (r, 0) };");
}

TEST(Checker, RefReturningCall_DestructuredAliasTupleCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> (ref Int, Int) { let n = 1; let source = (id(ref n), 0);"
              " let (r, _) = source; (r, 1) };");
}

TEST(Checker, RefReturningCall_DestructuredAliasNamedTupleCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> (.value ref Int, .n Int) { let n = 1;"
              " let source = (id(ref n), 0); let (r, _) = source; (.value r, .n 1) };");
}

TEST(Checker, RefReturningCall_LocalAliasDictCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> [String ref Int] { let n = 1; let r = id(ref n);"
              " [\"x\" r] };");
}

TEST(Checker, RefReturningCall_DestructuredAliasDictCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> [String ref Int] { let n = 1; let source = (id(ref n), 0);"
              " let (r, _) = source; [\"x\" r] };");
}

TEST(Checker, RefReturningCall_LocalAliasStructCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let Box = struct (.value ref Int);"
              " let leak = func () -> Box { let n = 1; let r = id(ref n); Box(.value r) };");
}

TEST(Checker, RefReturningCall_DestructuredAliasStructCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let Box = struct (.value ref Int);"
              " let leak = func () -> Box { let n = 1; let source = (id(ref n), 0);"
              " let (r, _) = source; Box(.value r) };");
}

TEST(Checker, RefReturningCall_MatchCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func (.flag Bool) -> _ { let n = 1; match flag {"
              " case true -> id(ref n); case _ -> id(ref n) } };");
}

TEST(Checker, RefReturningCall_IfCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func (.flag Bool) -> _ { let n = 1;"
              " if flag { id(ref n) } else { id(ref n) } };");
}

TEST(Checker, RefReturningCall_TupleCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> (ref Int, Int) { let n = 1; (id(ref n), 0) };");
}

TEST(Checker, RefReturningCall_NamedTupleCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> (.value ref Int, .n Int) { let n = 1;"
              " (.value id(ref n), .n 0) };");
}

TEST(Checker, RefReturningCall_PackCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> *ref Int { let n = 1; (id(ref n), id(ref n)) };");
}

TEST(Checker, RefReturningCall_DictCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let leak = func () -> [String ref Int] { let n = 1; [\"x\" id(ref n)] };");
}

TEST(Checker, RefReturningCall_StructCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let Box = struct (.value ref Int);"
              " let leak = func () -> Box { let n = 1; Box(.value id(ref n)) };");
}

TEST(Checker, RefReturningCall_StructIfCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let Box = struct (.value ref Int);"
              " let leak = func (.flag Bool) -> Box { let n = 1;"
              " Box(.value if flag { id(ref n) } else { id(ref n) }) };");
}

TEST(Checker, RefReturningCall_StructMatchCurrentFrameBindingReturned_Fail)
{
    check_err("let id = func (.x ref Int) -> ref Int { x };"
              " let Box = struct (.value ref Int);"
              " let leak = func (.flag Bool) -> Box { let n = 1;"
              " Box(.value match flag { case true -> id(ref n); case _ -> id(ref n) }) };");
}

TEST(Checker, RefReturningStructCall_CurrentFrameBindingReturned_Fail)
{
    check_err("let Box = struct (.value ref Int);"
              " let make = func (.x ref Int) -> Box { Box(.value x) };"
              " let leak = func () -> _ { let n = 1; let b = make(ref n); b };");
}

// ── TypeInfo unit tests for predicate kinds ──────────────────────────────────

TEST(TypeInfo, TraitPredicate)
{
    auto t = TypeInfo::trait("Comparable");
    EXPECT_TRUE(t.is_trait());
    EXPECT_TRUE(t.is_predicate());
    EXPECT_EQ(t.to_string(), "Comparable");
}

TEST(TypeInfo, AnySome)
{
    auto a = TypeInfo::any_(TypeInfo::trait("Printable"));
    EXPECT_TRUE(a.is_any());
    EXPECT_TRUE(a.is_predicate());
    EXPECT_EQ(a.to_string(), "any Printable");

    auto d = TypeInfo::some_(TypeInfo::trait("Printable"));
    EXPECT_TRUE(d.is_some());
    EXPECT_EQ(d.to_string(), "some Printable");
}

TEST(TypeInfo, TraitCombinators)
{
    auto conj = TypeInfo::trait_and(TypeInfo::trait("A"), TypeInfo::trait("B"));
    EXPECT_TRUE(conj.is_trait_and());
    EXPECT_EQ(conj.to_string(), "A & B");

    auto disj = TypeInfo::trait_or(TypeInfo::trait("A"), TypeInfo::trait("B"));
    EXPECT_TRUE(disj.is_trait_or());
    EXPECT_TRUE(disj.is_predicate());
    EXPECT_EQ(disj.to_string(), "A | B");

    auto comp = TypeInfo::trait_not(TypeInfo::trait("A"));
    EXPECT_TRUE(comp.is_trait_not());
    EXPECT_EQ(comp.to_string(), "~A");
}

// ── Nominal trait conformance via extend (Docs/LANGUAGE.md §10.1–10.4) ─────────────

TEST(Checker, Conformance_SomeTrait_Ok)
{
    // A struct that provides the trait's method via `extend` conforms to it,
    // so it may initialize a `some Trait` binding.
    check_ok(R"(
        trait <forall T> Speaker { speak(.self T) -> String }
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let a : some Speaker = Dog(.name "Rex")
    )");
}

TEST(Checker, Conformance_SomeTraitAlias_Ok)
{
    check_ok(R"(
        trait <forall T> Speaker { speak(.self T) -> String }
        trait Talker = Speaker
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let a : some Talker = Dog(.name "Rex")
    )");
}

TEST(Checker, Conformance_AnyTrait_Ok)
{
    // The same nominal conformance satisfies an `any Trait` predicate.
    check_ok(R"(
        trait <forall T> Speaker { speak(.self T) -> String }
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let a : any Speaker = Dog(.name "Rex")
    )");
}

TEST(Checker, Conformance_MissingMethod_Fail)
{
    // A struct that does not provide the trait's method does not conform.
    check_err(R"(
        trait <forall T> Speaker { speak(.self T) -> String }
        let Rock = struct (.mass Int)
        let a : some Speaker = Rock(.mass 5)
    )");
}

TEST(Checker, Conformance_MultiMethod_Ok)
{
    // All required methods must be provided for conformance.
    check_ok(R"(
        trait <forall T> Animal {
            speak(.self T) -> String
            legs(.self T) -> Int
        }
        let Dog = struct (.name String)
        extend Dog {
            speak(.self Dog) -> String { "woof" }
            legs(.self Dog) -> Int { 4 }
        }
        let a : some Animal = Dog(.name "Rex")
    )");
}

TEST(Checker, Conformance_MultiMethod_Partial_Fail)
{
    // Providing only some of the required methods is not enough.
    check_err(R"(
        trait <forall T> Animal {
            speak(.self T) -> String
            legs(.self T) -> Int
        }
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let a : some Animal = Dog(.name "Rex")
    )");
}

TEST(Checker, TraitQualification_Ok)
{
    // Explicit qualification selects the intended trait method.
    check_ok(R"(
        trait <forall T> Pretty { format(.self T) -> String }
        trait <forall T> Debug { format(.self T) -> String }
        let Box = struct (.v Int)
        extend Box { format(.self Box) -> String { "box" } }
        let b = Box(.v 1)
        Pretty.format(b)
    )");
}

TEST(Checker, TraitQualification_AmbiguousUnqualified_Fail)
{
    // A type implementing multiple traits that require the same method must use
    // `Trait.method(receiver, ...)` instead of `receiver.method()`.
    check_err(R"(
        trait <forall T> Pretty { format(.self T) -> String }
        trait <forall T> Debug { format(.self T) -> String }
        let Box = struct (.v Int)
        extend Box { format(.self Box) -> String { "box" } }
        let b = Box(.v 1)
        b.format()
    )");
}

TEST(Checker, TraitQualification_NonConformingReceiver_Fail)
{
    check_err(R"(
        trait <forall T> Pretty { format(.self T) -> String }
        let Rock = struct (.v Int)
        let r = Rock(.v 1)
        Pretty.format(r)
    )");
}

TEST(Checker, FieldAccess_ReturnType_Ok)
{
    check_ok(R"(
        let Box = struct (.v Int)
        let b = Box(.v 1)
        let x : Int = b.v
    )");
}

TEST(Checker, FieldAccess_ReturnType_Mismatch_Fail)
{
    check_err(R"(
        let Box = struct (.v Int)
        let b = Box(.v 1)
        let x : String = b.v
    )");
}

TEST(Checker, MethodCall_ReturnType_Ok)
{
    check_ok(R"(
        let Box = struct (.v Int)
        extend Box { get(.self Box) -> Int { self.v } }
        let b = Box(.v 1)
        let x : Int = b.get()
    )");
}

TEST(Checker, MethodCall_ReturnType_Mismatch_Fail)
{
    check_err(R"(
        let Box = struct (.v Int)
        extend Box { get(.self Box) -> Int { self.v } }
        let b = Box(.v 1)
        let x : String = b.get()
    )");
}

TEST(Checker, TraitQualified_ReturnType_Mismatch_Fail)
{
    check_err(R"(
        trait <forall T> Pretty { format(.self T) -> String }
        let Box = struct (.v Int)
        extend Box { format(.self Box) -> String { "box" } }
        let b = Box(.v 1)
        let x : Int = Pretty.format(b)
    )");
}

TEST(Checker, ConstrainedExtend_ReturnType_Ok)
{
    check_ok(R"(
        trait <forall Q> Queryable { next(.self Q) -> Int }
        let Box = struct (.v Int)
        extend Box { next(.self Box) -> Int { self.v } }
        extend <any Queryable C> C { peek(.self C) -> Int { self.next() } }
        let q : some Queryable = Box(.v 7)
        let x : Int = q.peek()
    )");
}

TEST(Checker, ConstrainedExtend_ReturnType_Mismatch_Fail)
{
    check_err(R"(
        trait <forall Q> Queryable { next(.self Q) -> Int }
        let Box = struct (.v Int)
        extend Box { next(.self Box) -> Int { self.v } }
        extend <any Queryable C> C { peek(.self C) -> Int { self.next() } }
        let q : some Queryable = Box(.v 7)
        let x : String = q.peek()
    )");
}

TEST(Checker, Pipe_ReturnType_Ok)
{
    check_ok(R"(
        let inc = func (.n Int) -> Int { n + 1 }
        let x : Int = 41 |> inc
    )");
}

TEST(Checker, Pipe_ReturnType_Mismatch_Fail)
{
    check_err(R"(
        let inc = func (.n Int) -> Int { n + 1 }
        let x : String = 41 |> inc
    )");
}

TEST(Checker, Pipe_CallPlaceholder_ReturnType_Ok)
{
    check_ok(R"(
        let add = func (.a Int, .b Int) -> Int { a + b }
        let x : Int = 2 |> add(1, _)
    )");
}

TEST(Checker, AsyncPropagatesThroughPipe_Ok)
{
    check_ok(R"(
        let fetch = func () -> async Int { 41 }
        let inc = func (.x Int) -> Int { x + 1 }
        let y : async Int = fetch() |> inc
    )");
    check_ok(R"(
        let fetch = func () -> async Int { 41 }
        let add = func (.a Int, .b Int) -> Int { a + b }
        let y : async Int = fetch() |> add(1, _)
    )");
}

TEST(Checker, AsyncPipeResultIsAsync_Fail)
{
    check_err(R"(
        let fetch = func () -> async Int { 41 }
        let inc = func (.x Int) -> Int { x + 1 }
        let y : Int = fetch() |> inc
    )");
}

TEST(Checker, Ownership_Shared_Assignable)
{
    // A plain struct value initializes a `shared` binding (ARC wrapping).
    check_ok(R"(
        let Box = struct (.v Int)
        let b : shared Box = Box(.v 9)
    )");
}

TEST(Checker, Ownership_Owned_Assignable)
{
    check_ok(R"(
        let Box = struct (.v Int)
        let b : owned Box = Box(.v 1)
    )");
}

TEST(Checker, IntrinsicRegistryMatchesStandardSources)
{
    DiagnosticEngine diag;
    auto registry = IntrinsicRegistry::from_standard_sources(diag);

    EXPECT_FALSE(diag.has_errors());

    const std::set<std::string> expected_concurrency{
        "awaitAll", "awaitAny", "timeout", "Task", "Thread", "Mutex", "Channel", "Atomic",
    };
    std::set<std::string> actual_concurrency;
    for (const auto& entry : registry.entries())
    {
        EXPECT_NE(entry.type_annotation, nullptr) << entry.key.module << '.' << entry.key.symbol;
        if (entry.key.module == "Concurrency")
        {
            actual_concurrency.insert(entry.key.symbol);
            EXPECT_EQ(entry.status, IntrinsicStatus::Unsupported);
            EXPECT_FALSE(entry.factory);
            EXPECT_EQ(entry.reason, "concurrency runtime is not implemented");
        }
        else
        {
            EXPECT_EQ(entry.status, IntrinsicStatus::Linked);
            EXPECT_TRUE(entry.factory) << entry.key.module << '.' << entry.key.symbol;
        }
    }
    EXPECT_EQ(actual_concurrency, expected_concurrency);
}

TEST(Checker, IntrinsicRegistryFactoryReturnsRealRootBinding)
{
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    auto registry = IntrinsicRegistry::from_standard_sources(diag);

    auto binding = registry.instantiate("Core", "toString", *evaluator.global_env());

    ASSERT_TRUE(binding) << binding.error();
    EXPECT_EQ(binding->kind(), ValueKind::Closure);
}

TEST(Checker, MacroRegistryMergeClonesOwnedNodes)
{
    DiagnosticEngine diag;
    MacroRegistry destination;
    {
        MacroRegistry source;
        FunctionDecoratorMacro macro;
        macro.name = "identity";
        macro.function = parse_macro_test_program("func (.x Int) -> Int { x }", diag);
        ASSERT_NE(macro.function, nullptr);
        source.register_function_decorator(std::move(macro));
        destination.merge_from(source);
    }
    const auto* copied = destination.find_function_decorator("identity");
    ASSERT_NE(copied, nullptr);
    EXPECT_NE(copied->function, nullptr);
}

TEST(Checker, ExpandProgramReturnsExportedMacros)
{
    DiagnosticEngine diag;
    auto program =
        parse_macro_test_program("module App.Macros\n"
                                 "export macro twice = parseDsl(.context \"expression\", "
                                 ".capture \"all\", .emit \"quote \\{ 42 \\}\")\n",
                                 diag);
    ASSERT_FALSE(diag.has_errors());
    auto expanded =
        expand_program_macros_once(std::move(program), diag, MacroRegistry{}, "App.Macros");
    EXPECT_NE(expanded.program, nullptr);
    EXPECT_NE(expanded.exported_macros.find_parser_dsl("twice"), nullptr);
}

TEST(Checker, ImportedTypeErrorStopsGraphBeforeInstantiation)
{
    test::TempModuleGraph files{"import_type_error"};
    files.write("Bad.Types", "module Bad.Types\nexport let broken : Int = \"not an Int\"\n");
    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    ModuleLoader loader{registry, intrinsics};
    DiagnosticEngine diag;
    EXPECT_EQ(loader.compile_source("import Bad.Types.broken\nprintln(\"must not execute\")\n",
                                    "<type-error-main>", diag),
              nullptr);
    EXPECT_TRUE(diag.has_errors());
    EXPECT_EQ(registry.state("Bad.Types"), ModuleState::Failed);
    EXPECT_NE(registry.state("<type-error-main>"), ModuleState::Loaded);
}

TEST(Checker, UnknownModuleFailsDuringCompile)
{
    ModuleRegistry registry;
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    ModuleLoader loader{registry, intrinsics};
    DiagnosticEngine diag;
    EXPECT_EQ(loader.compile_source("import Missing.Module\n", "<missing>", diag), nullptr);
    ASSERT_TRUE(diag.has_errors());
    EXPECT_EQ(diag.diagnostics().back().message, "unknown module 'Missing.Module'");
}

TEST(Checker, UnknownIntrinsicFailsDuringCompile)
{
    test::TempModuleGraph files{"unknown_intrinsic"};
    files.write("Bad.Native", "module Bad.Native\n"
                              "export intrinsic let mystery : (Int) -> Int\n");
    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    ModuleLoader loader{registry, intrinsics};
    DiagnosticEngine diag;
    EXPECT_EQ(loader.compile_module("Bad.Native", diag), nullptr);
    ASSERT_TRUE(diag.has_errors());
    EXPECT_EQ(diag.diagnostics().back().message, "unknown intrinsic 'Bad.Native.mystery'");
}

TEST(Checker, ConcurrencyIntrinsicsAreUnsupportedBeforeExecution)
{
    ModuleRegistry registry;
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    ModuleLoader loader{registry, intrinsics};
    DiagnosticEngine diag;
    EXPECT_EQ(loader.compile_source("import Concurrency.awaitAll\n", "<concurrency>", diag),
              nullptr);
    ASSERT_TRUE(diag.has_errors());
    EXPECT_EQ(diag.diagnostics().back().message, "unsupported intrinsic 'Concurrency.awaitAll': "
                                                 "concurrency runtime is not implemented");
}

TEST(Checker, SelfImportReportsFixedCycle)
{
    test::TempModuleGraph files{"self_cycle"};
    files.write("A", "module A\nimport A\n");
    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    ModuleLoader loader{registry, intrinsics};
    DiagnosticEngine diag;
    EXPECT_EQ(loader.compile_module("A", diag), nullptr);
    ASSERT_TRUE(diag.has_errors());
    EXPECT_EQ(diag.diagnostics().back().message, "cyclic module import: A -> A");
}

TEST(Checker, MutualImportReportsFixedCycle)
{
    test::TempModuleGraph files{"mutual_cycle"};
    files.write("A", "module A\nimport B\n");
    files.write("B", "module B\nimport A\n");
    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    ModuleLoader loader{registry, intrinsics};
    DiagnosticEngine diag;
    EXPECT_EQ(loader.compile_module("A", diag), nullptr);
    ASSERT_TRUE(diag.has_errors());
    EXPECT_EQ(diag.diagnostics().back().message, "cyclic module import: A -> B -> A");
}

TEST(ModuleLimits, ImportDepthAcceptsAtLimitAndRejectsOverLimit)
{
    test::TempModuleGraph files{"import_depth_limit"};
    files.write("Leaf", "module Leaf\n");
    files.write("Middle", "module Middle\nimport Leaf\n");
    files.write("Root", "module Root\nimport Middle\n");
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    auto limits = std::make_shared<ExecutionLimits>();
    limits->import_depth = 2;

    ModuleRegistry accepted_registry;
    accepted_registry.add_search_path(files.root().string());
    ModuleLoader accepted_loader{accepted_registry, intrinsics, nullptr, {}, limits};
    DiagnosticEngine accepted_diag{limits};
    EXPECT_NE(accepted_loader.compile_module("Middle", accepted_diag), nullptr);
    EXPECT_FALSE(accepted_diag.has_errors());

    ModuleRegistry rejected_registry;
    rejected_registry.add_search_path(files.root().string());
    ModuleLoader rejected_loader{rejected_registry, intrinsics, nullptr, {}, limits};
    DiagnosticEngine rejected_diag{limits};
    EXPECT_EQ(rejected_loader.compile_module("Root", rejected_diag), nullptr);
    ASSERT_TRUE(rejected_diag.has_errors());
    EXPECT_EQ(rejected_diag.diagnostics().back().message, "import depth limit exceeded");
}

TEST(ModuleLimits, ModuleCountAcceptsAtLimitAndRejectsOverLimit)
{
    test::TempModuleGraph files{"module_count_limit"};
    files.write("B", "module B\n");
    files.write("C", "module C\n");
    files.write("Two", "module Two\nimport B\n");
    files.write("Three", "module Three\nimport B\nimport C\n");
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    auto limits = std::make_shared<ExecutionLimits>();
    limits->modules_per_run = 2;

    ModuleRegistry accepted_registry;
    accepted_registry.add_search_path(files.root().string());
    ModuleLoader accepted_loader{accepted_registry, intrinsics, nullptr, {}, limits};
    DiagnosticEngine accepted_diag{limits};
    EXPECT_NE(accepted_loader.compile_module("Two", accepted_diag), nullptr);
    EXPECT_FALSE(accepted_diag.has_errors());

    ModuleRegistry rejected_registry;
    rejected_registry.add_search_path(files.root().string());
    ModuleLoader rejected_loader{rejected_registry, intrinsics, nullptr, {}, limits};
    DiagnosticEngine rejected_diag{limits};
    EXPECT_EQ(rejected_loader.compile_module("Three", rejected_diag), nullptr);
    ASSERT_TRUE(rejected_diag.has_errors());
    EXPECT_EQ(rejected_diag.diagnostics().back().message, "module limit exceeded");
}

struct CountingExpansionObserver final : ExpansionObserver
{
    std::map<std::string, int> counts;

    void expanded(std::string_view module) override { ++counts[std::string{module}]; }
};

TEST(Checker, ModuleGraphExpandsEachProgramOnce)
{
    test::TempModuleGraph files{"one_expansion"};
    files.write("A", "module A\nimport B\n");
    files.write("B", "module B\nexport let value = 1\n");
    ModuleRegistry registry;
    registry.add_search_path(files.root().string());
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    CountingExpansionObserver observer;
    ModuleLoader loader{registry, intrinsics, &observer};
    DiagnosticEngine diag;
    ASSERT_NE(loader.compile_module("A", diag), nullptr);
    EXPECT_EQ(observer.counts["A"], 1);
    EXPECT_EQ(observer.counts["B"], 1);
}

TEST(Checker, SourceDerivedIntrinsicMetadataSurvivesRootChecking)
{
    ModuleRegistry registry;
    DiagnosticEngine setup;
    auto intrinsics = IntrinsicRegistry::from_standard_sources(setup);
    ModuleLoader loader{registry, intrinsics};
    DiagnosticEngine diag;

    auto compiled = loader.compile_source("import Core.isDict\n", "<intrinsic-metadata>", diag);

    ASSERT_NE(compiled, nullptr);
    EXPECT_FALSE(diag.has_errors());
    auto snapshot = registry.snapshot("Core");
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_TRUE(snapshot->exports.contains("isDict"));
}
