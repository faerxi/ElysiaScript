#include "diag/diagnostic.hpp"
#include "diag/source_manager.hpp"
#include "lang/eval/builtins.hpp"
#include "lang/eval/evaluator.hpp"
#include "lang/lexer/lexer.hpp"
#include "lang/meta/dsl_expander.hpp"
#include "lang/module/module_registry.hpp"
#include "lang/parser/parser.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <variant>

using namespace elysc;

// ── Helpers ───────────────────────────────────────────────────────────────────

struct EvalHarness
{
    SourceManager sm;
    DiagnosticEngine diag;
    Evaluator evaluator;

    explicit EvalHarness(std::string_view src) : sm{std::string{src}}, evaluator{diag} {}

    EvalResult run()
    {
        Lexer lex{sm, diag};
        Parser p{lex, diag};
        auto prog = p.parse_program();
        return evaluator.eval_program(std::move(prog));
    }
};

static Value eval_ok(std::string_view src)
{
    EvalHarness h{src};
    auto r = h.run();
    EXPECT_FALSE(h.diag.has_errors()) << "unexpected errors";
    EXPECT_TRUE(r.has_value()) << "unexpected signal";
    return r.value_or(Value::nil());
}

static bool eval_throws(std::string_view src)
{
    EvalHarness h{src};
    auto r = h.run();
    if (!r)
    {
        return std::holds_alternative<ThrowSignal>(r.error());
    }
    return false;
}

TEST(Eval, BuiltinsRegisteredInGlobalEnv)
{
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    EXPECT_TRUE(evaluator.global_env()->lookup("Int").has_value());
    EXPECT_TRUE(evaluator.global_env()->lookup("String").has_value());
    EXPECT_TRUE(evaluator.global_env()->lookup("print").has_value());
    EXPECT_TRUE(evaluator.global_env()->lookup("count").has_value());
    EXPECT_TRUE(evaluator.global_env()->lookup("map").has_value());
}

TEST(Eval, RegisterBuiltinsWritesEnvironment)
{
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    auto env = Environment::make_root();
    env->define_value_entity("probe", Value::nil());
    EXPECT_TRUE(env->lookup("probe").has_value());
    register_builtins(*env, evaluator);
    EXPECT_TRUE(env->lookup("print").has_value());
    EXPECT_TRUE(env->lookup("count").has_value());
    EXPECT_TRUE(env->lookup("map").has_value());
}

TEST(Eval, GenericStructAngleTypeAnnotationRuns)
{
    EXPECT_EQ(eval_ok("let Pair = struct <forall T, forall U> (.first T, .second U); "
                      "let p : Pair<Int, String> = Pair(.first 42, .second \"hi\"); p.first")
                  .as_int(),
              42);
}

TEST(Eval, GenericStructAngleInferHolesRun)
{
    EXPECT_EQ(eval_ok("let Pair = struct <forall T, forall U> (.first T, .second U); "
                      "let p : Pair<_, _> = Pair(.first 42, .second \"hi\"); p.second")
                  .as_string(),
              "hi");
}

TEST(Eval, GenericStructCallStyleUsesValueArguments)
{
    EXPECT_EQ(eval_ok("let Pair = struct <forall T, forall U> (.first T, .second U); "
                      "let p = Pair(Int, String); p.first")
                  .type_name(),
              "Int");
}

TEST(Eval, UseTypeAliasForGenericStructRuns)
{
    EXPECT_EQ(eval_ok("let Pair = struct <forall T, forall U> (.first T, .second U); "
                      "use IP = Pair<Int, String>; "
                      "let p : IP = Pair(.first 42, .second \"hi\"); p.second")
                  .as_string(),
              "hi");
}

TEST(Eval, UseTypeAliasConstructorRuns)
{
    EXPECT_EQ(eval_ok("let Pair = struct <forall T, forall U> (.first T, .second U); "
                      "use IP = Pair<Int, String>; "
                      "let p : IP = IP(.first 42, .second \"hi\"); p.first")
                  .as_int(),
              42);
}

TEST(Eval, UseExpressionAliasRuns)
{
    EXPECT_EQ(eval_ok("use max(x : Int, y : Int) = if x > y { x } else { y }; max(4, 9)").as_int(),
              9);
}

static std::string eval_runtime_error(std::string_view src)
{
    EvalHarness h{src};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
    if (r.has_value())
    {
        return "<value>";
    }
    if (!std::holds_alternative<RuntimeError>(r.error()))
    {
        if (std::holds_alternative<ThrowSignal>(r.error())) return "<throw-signal>";
        if (std::holds_alternative<ReturnSignal>(r.error())) return "<return-signal>";
        if (std::holds_alternative<GuardExitSignal>(r.error())) return "<guard-signal>";
        return "<signal-index-" + std::to_string(r.error().index()) + ">";
    }
    return std::get<RuntimeError>(r.error()).message;
}

static std::string eval_runtime_error_with_core_export(std::string_view src)
{
    EvalHarness h{src};
    ModuleRegistry registry;
    auto module_env = Environment::make_root();
    module_env->define_value_entity("x", Value::from_int(2));
    registry.register_module("App.Core", module_env, {"x"});
    h.evaluator.set_module_registry(&registry);

    auto r = h.run();
    EXPECT_FALSE(r.has_value());
    if (r.has_value())
    {
        return "<value>";
    }
    if (!std::holds_alternative<RuntimeError>(r.error()))
    {
        return "<non-runtime-error>";
    }
    return std::get<RuntimeError>(r.error()).message;
}

static Value eval_with_module_source(std::string_view module_src, std::string_view main_src)
{
    ModuleRegistry registry;
    EvalHarness module_h{module_src};
    module_h.evaluator.set_module_registry(&registry);
    auto module_result = module_h.run();
    EXPECT_TRUE(module_result.has_value());
    registry.register_module("App.Core", module_h.evaluator.global_env(),
                             module_h.evaluator.module_exports());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    EXPECT_TRUE(main_result.has_value());
    return main_result.value_or(Value::nil());
}

static Value eval_with_module_file_metadata(std::string_view module_src, std::string_view main_src)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_eval_import_file_test";
    fs::remove_all(root);
    fs::create_directories(root / "App");
    {
        std::ofstream out{root / "App" / "Core.ely"};
        out << module_src;
    }

    ModuleRegistry registry;
    registry.add_search_path(root.string());
    registry.register_module_exports("App.Core", {"x"});

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    fs::remove_all(root);
    EXPECT_TRUE(main_result.has_value());
    return main_result.value_or(Value::nil());
}

static Value eval_with_macro_module_file(std::string_view module_src, std::string_view main_src)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_eval_macro_import_file_test";
    fs::remove_all(root);
    fs::create_directories(root / "App");
    {
        std::ofstream manifest{root / "package.lang"};
        manifest << "package App\n";
    }
    {
        std::ofstream out{root / "App" / "Macros.ely"};
        out << module_src;
    }

    ModuleRegistry registry;
    registry.add_search_path(root.string());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    fs::remove_all(root);
    EXPECT_TRUE(main_result.has_value());
    return main_result.value_or(Value::nil());
}

static std::string eval_error_with_macro_package_manifest_module_file(std::string_view manifest_src,
                                                                      std::string_view module_src,
                                                                      std::string_view main_src)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_eval_macro_package_manifest_file_test";
    fs::remove_all(root);
    fs::create_directories(root / "App");
    {
        std::ofstream manifest{root / "package.lang"};
        manifest << manifest_src;
    }
    {
        std::ofstream out{root / "App" / "Macros.ely"};
        out << module_src;
    }

    ModuleRegistry registry;
    registry.add_search_path(root.string());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    fs::remove_all(root);
    EXPECT_FALSE(main_result.has_value());
    if (main_result.has_value())
    {
        return "<value>";
    }
    if (!std::holds_alternative<RuntimeError>(main_result.error()))
    {
        return main_h.diag.has_errors() ? main_h.diag.diagnostics().front().message
                                        : "<non-runtime-error>";
    }
    return std::get<RuntimeError>(main_result.error()).message;
}

static std::string eval_runtime_error_with_module_file(std::string_view module_src,
                                                       std::string_view main_src)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_eval_import_file_error_test";
    fs::remove_all(root);
    fs::create_directories(root / "App");
    {
        std::ofstream out{root / "App" / "Core.ely"};
        out << module_src;
    }

    ModuleRegistry registry;
    registry.add_search_path(root.string());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    fs::remove_all(root);
    EXPECT_FALSE(main_result.has_value());
    if (main_result.has_value())
    {
        return "<value>";
    }
    if (!std::holds_alternative<RuntimeError>(main_result.error()))
    {
        return "<non-runtime-error>";
    }
    return std::get<RuntimeError>(main_result.error()).message;
}

static Value eval_with_package_module_file(std::string_view module_src, std::string_view main_src)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_eval_package_import_file_test";
    fs::remove_all(root);
    fs::create_directories(root / "App");
    {
        std::ofstream manifest{root / "package.lang"};
        manifest << "package App\nversion \"0.1.0\"\n";
    }
    {
        std::ofstream out{root / "App" / "Core.ely"};
        out << module_src;
    }

    ModuleRegistry registry;
    registry.add_search_path(root.string());
    registry.set_current_package_root(root.string());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    fs::remove_all(root);
    EXPECT_TRUE(main_result.has_value());
    return main_result.value_or(Value::nil());
}

static std::string eval_runtime_error_with_cross_package_module_file(std::string_view module_src,
                                                                     std::string_view main_src)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_eval_cross_package_import_file_test";
    fs::remove_all(root);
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

    ModuleRegistry registry;
    registry.add_search_path((root / "pkg_lib").string());
    registry.set_current_package_root((root / "pkg_main").string());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    fs::remove_all(root);
    EXPECT_FALSE(main_result.has_value());
    if (main_result.has_value())
    {
        return "<value>";
    }
    if (!std::holds_alternative<RuntimeError>(main_result.error()))
    {
        return "<non-runtime-error>";
    }
    return std::get<RuntimeError>(main_result.error()).message;
}

static std::string eval_runtime_error_with_package_manifest_module_file(
    std::string_view manifest_src, std::string_view module_src, std::string_view main_src)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_eval_package_manifest_import_file_test";
    fs::remove_all(root);
    fs::create_directories(root / "App");
    {
        std::ofstream manifest{root / "package.lang"};
        manifest << manifest_src;
    }
    {
        std::ofstream out{root / "App" / "Core.ely"};
        out << module_src;
    }

    ModuleRegistry registry;
    registry.add_search_path(root.string());
    registry.set_current_package_root(root.string());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    fs::remove_all(root);
    EXPECT_FALSE(main_result.has_value());
    if (main_result.has_value())
    {
        return "<value>";
    }
    if (!std::holds_alternative<RuntimeError>(main_result.error()))
    {
        return "<non-runtime-error>";
    }
    return std::get<RuntimeError>(main_result.error()).message;
}

static std::string eval_runtime_error_with_module_source(std::string_view module_src,
                                                         std::string_view main_src)
{
    ModuleRegistry registry;
    EvalHarness module_h{module_src};
    module_h.evaluator.set_module_registry(&registry);
    auto module_result = module_h.run();
    EXPECT_TRUE(module_result.has_value());
    registry.register_module("App.Core", module_h.evaluator.global_env(),
                             module_h.evaluator.module_exports());

    EvalHarness main_h{main_src};
    main_h.evaluator.set_module_registry(&registry);
    auto main_result = main_h.run();
    EXPECT_FALSE(main_result.has_value());
    if (main_result.has_value())
    {
        return "<value>";
    }
    if (!std::holds_alternative<RuntimeError>(main_result.error()))
    {
        return "<non-runtime-error>";
    }
    return std::get<RuntimeError>(main_result.error()).message;
}

TEST(Eval, ModuleDeclaration_NotAtTopRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let x = 1; module App.Core"),
              "module declaration must appear at the top of the file");
}

TEST(Eval, ModuleDeclaration_DuplicateRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("module App.Core; module App.Other"),
              "module declaration may appear only once per file");
}

TEST(Eval, ModuleDeclaration_InsideBlockRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("{ module App.Core }"),
              "module declaration must appear at the top of the file");
}

TEST(Eval, ModuleDeclaration_TopOfFileOk)
{
    auto v = eval_ok("module App.Core; let x = 1; x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, ImportedModuleDeclarationMustMatchPathRuntimeError)
{
    EXPECT_EQ(eval_runtime_error_with_module_file("module App.Other; export let x = 5",
                                                  "import App.Core"),
              "module declaration 'App.Other' does not match import path 'App.Core'");
}

TEST(Eval, ImportedModuleFileMustDeclareModuleRuntimeError)
{
    EXPECT_EQ(eval_runtime_error_with_module_file("export let x = 5", "import App.Core"),
              "imported module file must declare module 'App.Core'");
}

TEST(Eval, ImportWildcardConflictsWithBindingRuntimeError)
{
    EXPECT_EQ(eval_runtime_error_with_core_export("let x = 1; import App.Core.*"),
              "import conflicts with existing binding 'x'");
}

TEST(Eval, ImportModuleConflictsWithBindingRuntimeError)
{
    EXPECT_EQ(eval_runtime_error_with_core_export("let x = 1; import App.Core"),
              "import conflicts with existing binding 'x'");
}

TEST(Eval, ImportSymbolFromModuleOk)
{
    EvalHarness h{"import App.Core.x; x"};
    ModuleRegistry registry;
    auto module_env = Environment::make_root();
    module_env->define_value_entity("x", Value::from_int(2));
    registry.register_module("App.Core", module_env, {"x"});
    h.evaluator.set_module_registry(&registry);

    auto r = h.run();
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->kind(), ValueKind::Int);
    EXPECT_EQ(r->as_int(), 2);
}

TEST(Eval, ImportSymbolAliasFromModuleOk)
{
    EvalHarness h{"import App.Core.x as y; y"};
    ModuleRegistry registry;
    auto module_env = Environment::make_root();
    module_env->define_value_entity("x", Value::from_int(3));
    registry.register_module("App.Core", module_env, {"x"});
    h.evaluator.set_module_registry(&registry);

    auto r = h.run();
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->kind(), ValueKind::Int);
    EXPECT_EQ(r->as_int(), 3);
}

TEST(Eval, ImportModuleAliasFromModuleOk)
{
    EvalHarness h{"import App.Core as Core; Core.x"};
    ModuleRegistry registry;
    auto module_env = Environment::make_root();
    module_env->define_value_entity("x", Value::from_int(4));
    registry.register_module("App.Core", module_env, {"x"});
    h.evaluator.set_module_registry(&registry);

    auto r = h.run();
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->kind(), ValueKind::Int);
    EXPECT_EQ(r->as_int(), 4);
}

TEST(Eval, ImportSymbolConflictsWithBindingRuntimeError)
{
    EXPECT_EQ(eval_runtime_error_with_core_export("let x = 1; import App.Core.x"),
              "import conflicts with existing binding 'x'");
}

TEST(Eval, ImportSymbolAliasConflictsWithBindingRuntimeError)
{
    EXPECT_EQ(eval_runtime_error_with_core_export("let y = 1; import App.Core.x as y"),
              "import conflicts with existing binding 'y'");
}

TEST(Eval, ExportLetImportedFromModuleSourceOk)
{
    auto v = eval_with_module_source("module App.Core; export let x = 5", "import App.Core.x; x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 5);
}

TEST(Eval, PrivateLetNotImportedFromModuleSource)
{
    EXPECT_EQ(
        eval_runtime_error_with_module_source("module App.Core; let x = 5", "import App.Core.x; x"),
        "imported symbol 'x' is not exported by module 'App.Core'");
}

TEST(Eval, InternalLetNotImportedAsPublicFromModuleSource)
{
    EXPECT_EQ(eval_runtime_error_with_module_source("module App.Core; internal let x = 5",
                                                    "import App.Core.x; x"),
              "imported symbol 'x' is not exported by module 'App.Core'");
}

TEST(Eval, PrivateSymbolAliasImportFailsAtImport)
{
    EXPECT_EQ(eval_runtime_error_with_module_source(
                  "module App.Core; export let public = 1; let x = 5", "import App.Core.x as y"),
              "imported symbol 'x' is not exported by module 'App.Core'");
}

TEST(Eval, InternalSymbolImportedFromSamePackageModuleFile)
{
    auto v = eval_with_package_module_file("module App.Core; internal let x = 5",
                                           "import App.Core.x; x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 5);
}

TEST(Eval, InternalWildcardImportedFromSamePackageModuleFile)
{
    auto v = eval_with_package_module_file("module App.Core; internal let x = 5",
                                           "import App.Core.*; x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 5);
}

TEST(Eval, InternalModuleImportedFromSamePackageModuleFile)
{
    auto v =
        eval_with_package_module_file("module App.Core; internal let x = 5", "import App.Core; x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 5);
}

TEST(Eval, InternalModuleAliasImportedFromSamePackageModuleFile)
{
    auto v = eval_with_package_module_file("module App.Core; internal let x = 5",
                                           "import App.Core as Core; Core.x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 5);
}

TEST(Eval, ImportMalformedPackageManifestFails)
{
    auto message = eval_runtime_error_with_package_manifest_module_file(
        "version \"0.1.0\"\n", "module App.Core; export let x = 5", "import App.Core.x; x");
    EXPECT_NE(message.find("must declare package <name>"), std::string::npos);
}

TEST(Eval, InternalSymbolImportFromDifferentPackageFails)
{
    EXPECT_EQ(eval_runtime_error_with_cross_package_module_file(
                  "module App.Core; internal let x = 5", "import App.Core.x"),
              "imported symbol 'x' is not exported by module 'App.Core'");
}

TEST(Eval, InternalSymbolImportWithoutPackageFails)
{
    EXPECT_EQ(eval_runtime_error_with_module_file("module App.Core; internal let x = 5",
                                                  "import App.Core.x"),
              "imported symbol 'x' is not exported by module 'App.Core'");
}

TEST(Eval, ImportLoadsModuleFileWhenRegistryOnlyHasExportMetadata)
{
    auto v =
        eval_with_module_file_metadata("module App.Core; export let x = 7", "import App.Core.x; x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, ImportedFunctionFromModuleFileSurvivesLoaderEvaluatorTeardown)
{
    auto v = eval_with_module_file_metadata(
        "module App.Core; export let add = func (.x Int) -> Int { x + 5 }",
        "import App.Core.add; add(3)");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 8);
}

TEST(Eval, ImportedFunctionDefaultArgumentSurvivesLoaderEvaluatorTeardown)
{
    auto v = eval_with_module_file_metadata(
        "module App.Core; export let add = func (.x Int, .y Int = 4) -> Int { x + y }",
        "import App.Core.add; add(3)");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, ImportedAsyncFunctionAnnotationSurvivesLoaderEvaluatorTeardown)
{
    auto v = eval_with_module_file_metadata(
        "module App.Core; export let next = func (.x Int) -> async Int { x + 1 }",
        "import App.Core.next; await next(3)");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 4);
}

TEST(Eval, ImportedCaseClosureSurvivesLoaderEvaluatorTeardown)
{
    auto v = eval_with_module_file_metadata(
        "module App.Core; export let pick = { case Int i where i > 0 -> i + 1; case _ -> 0 }",
        "import App.Core.pick; pick(3)");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 4);
}

TEST(Eval, ImportedClosureExpressionSurvivesLoaderEvaluatorTeardown)
{
    auto v = eval_with_module_file_metadata("module App.Core; export let inc = { x -> x + 1 }",
                                            "import App.Core.inc; inc(5)");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 6);
}

TEST(Eval, ImportedStructFromModuleFileSurvivesLoaderEvaluatorTeardown)
{
    auto v = eval_with_module_file_metadata("module App.Core; export let Box = struct (.x Int)",
                                            "import App.Core.Box; Box(.x 9).x");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 9);
}

// ── Literals ──────────────────────────────────────────────────────────────────
TEST(Eval, IntLit)
{
    auto v = eval_ok("42");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, FloatLit)
{
    auto v = eval_ok("3.14");
    EXPECT_EQ(v.kind(), ValueKind::Float);
    EXPECT_DOUBLE_EQ(v.as_float(), 3.14);
}

TEST(Eval, BoolTrue)
{
    auto v = eval_ok("true");
    EXPECT_EQ(v.kind(), ValueKind::Bool);
    EXPECT_TRUE(v.as_bool());
}

TEST(Eval, NilLit)
{
    auto v = eval_ok("nil");
    EXPECT_EQ(v.kind(), ValueKind::Nil);
}

TEST(Eval, StringLit)
{
    auto v = eval_ok("\"hello\"");
    EXPECT_EQ(v.kind(), ValueKind::String);
    EXPECT_EQ(v.as_string(), "hello");
}

TEST(Eval, DslBlockRequiresExpansion)
{
    EXPECT_EQ(eval_runtime_error("let x = #unknown {: from users :}"),
              "unexpanded expression DSL block '#unknown' cannot be evaluated");
}

TEST(Eval, StandardDslExpansionPhase8)
{
    auto shell = eval_ok("let r = try! #shell {: printf hi :}; r.stdout");
    EXPECT_EQ(shell.kind(), ValueKind::String);
    EXPECT_EQ(shell.as_string(), "hi");

    auto query = eval_ok("let xs = #query {: from x in 1...3 where x > 1 select x + 1 :}; xs");
    ASSERT_EQ(query.kind(), ValueKind::List);
    ASSERT_EQ(query.as_list().size(), 2u);
    EXPECT_EQ(query.as_list()[0].as_int(), 3);
    EXPECT_EQ(query.as_list()[1].as_int(), 4);

    auto nested = eval_ok(
        "if true { let xs = #query {: from x in 1...3 select x + 10 :}; at(xs, 0) } else { 0 }");
    EXPECT_EQ(nested.kind(), ValueKind::Int);
    EXPECT_EQ(nested.as_int(), 11);

    auto pipeline = eval_ok("let xs = #query {: from x in 1...5 where x > 1 select x + 10 order "
                            "by x take 3 drop 1 :}; xs");
    ASSERT_EQ(pipeline.kind(), ValueKind::List);
    ASSERT_EQ(pipeline.as_list().size(), 2u);
    EXPECT_EQ(pipeline.as_list()[0].as_int(), 13);
    EXPECT_EQ(pipeline.as_list()[1].as_int(), 14);

    auto tuple_source = eval_ok("let users = ((.name \"Amy\", .age 19), (.name \"Bob\", .age "
                                "17), (.name \"Cora\", .age 26)); let xs = #query {: from u "
                                "in users where u.age > 18 select u.name order by u.name :}; xs");
    ASSERT_EQ(tuple_source.kind(), ValueKind::List);
    ASSERT_EQ(tuple_source.as_list().size(), 2u);
    EXPECT_EQ(tuple_source.as_list()[0].as_string(), "Amy");
    EXPECT_EQ(tuple_source.as_list()[1].as_string(), "Cora");
}

TEST(Eval, CustomParserDslMacroRegistryPhase8)
{
    SourceManager sm{"let value = #double {: 21 :}; value"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();

    MacroRegistry registry;
    ParserDslMacro macro;
    macro.name = "double";
    macro.context = MacroContext::Expression;
    macro.capture = "all";
    macro.emit_template = "(@{tokens} + @{tokens})";
    registry.register_parser_dsl(std::move(macro));
    expand_macros(*program, diag, registry);

    Evaluator evaluator{diag};
    auto result = evaluator.eval_program(std::move(program));
    ASSERT_FALSE(diag.has_errors());
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->as_int(), 42);
}

TEST(Eval, ParserDslGeneratedNodesUseInvocationSpanPhase8)
{
    SourceManager sm{"let value = #missing {: ignored :}; value"};
    DiagnosticEngine diag;
    Lexer lexer{sm, diag};
    Parser parser{lexer, diag};
    auto program = parser.parse_program();
    ASSERT_TRUE(program->is<ast::Block>());
    const auto& stmt = program->get<ast::Block>().stmts.front();
    ASSERT_TRUE(stmt->is<ast::LetDecl>());
    SourceSpan invocation_span = stmt->get<ast::LetDecl>().value->span;

    MacroRegistry registry;
    ParserDslMacro macro;
    macro.name = "missing";
    macro.context = MacroContext::Expression;
    macro.capture = "all";
    macro.emit_template = "missingValue";
    registry.register_parser_dsl(std::move(macro));
    expand_macros(*program, diag, registry);

    Evaluator evaluator{diag};
    auto result = evaluator.eval_program(std::move(program));
    ASSERT_FALSE(result.has_value());
    ASSERT_TRUE(std::holds_alternative<RuntimeError>(result.error()));
    EXPECT_EQ(std::get<RuntimeError>(result.error()).span.offset, invocation_span.offset);
    EXPECT_EQ(std::get<RuntimeError>(result.error()).span.length, invocation_span.length);
}

TEST(Eval, DecoratorRequiresExpansion)
{
    EXPECT_EQ(eval_runtime_error("@logged let x = 1"),
              "unexpanded decorator '@logged' cannot be evaluated");
}

TEST(Eval, StandardCommandDecoratorExpandsBeforeEvaluationPhase8)
{
    EXPECT_EQ(eval_ok("@command let run = func () -> Int { 42 }; run()").as_int(), 42);
}

TEST(Eval, UserDefinedParserDslExpandsBeforeEvaluationPhase8)
{
    EXPECT_EQ(
        eval_ok(
            "static let twice = parserDsl(.context \"expression\", .capture \"all\", .emit \"quote "
            "\\{ (@\\{tokens\\} + @\\{tokens\\}) \\}\"); let value = #twice {: 21 :}; value")
            .as_int(),
        42);
    EXPECT_EQ(
        eval_ok("macro twice = parseDsl(.context \"expression\", .capture \"all\", .emit \"quote "
                "\\{ (@\\{tokens\\} + @\\{tokens\\}) \\}\"); let value = #twice {: 21 :}; value")
            .as_int(),
        42);
}

TEST(Eval, MacroExpansionRecursivelyExpandsGeneratedDslPhase9)
{
    EXPECT_EQ(eval_ok("macro wrap = parseDsl(.context \"expression\", .capture \"all\", .emit "
                      "\"(#twice \\{: 21 :\\})\"); macro twice = parseDsl(.context \"expression\", "
                      ".capture \"all\", .emit \"quote \\{ (@\\{tokens\\} + @\\{tokens\\}) \\}\"); "
                      "let value = #wrap {: ignored :}; value")
                  .as_int(),
              42);
}

TEST(Eval, UserMacroDefinitionsHaveNoRuntimeSideEffectsPhase8)
{
    EXPECT_EQ(eval_ok("static let noop = parserDsl(.context \"expression\", .capture \"all\", "
                      ".emit \"quote \\{ 0 \\}\"); 7")
                  .as_int(),
              7);
    EXPECT_EQ(eval_ok("static let logged = decorator(); @logged let value = 9; value").as_int(), 9);
    EXPECT_EQ(eval_ok("macro noop = parseDsl(.context \"expression\", .capture \"all\", .emit "
                      "\"quote \\{ 0 \\}\"); 7")
                  .as_int(),
              7);
    EXPECT_EQ(eval_ok("export macro logged = decorator(); @logged let value = 9; value").as_int(),
              9);
}

TEST(Eval, ImportedExportMacroExpandsBeforeEvaluationPhase10)
{
    EXPECT_EQ(eval_with_macro_module_file(
                  "module App.Macros\nexport macro twice = parseDsl(.context \"expression\", "
                  ".capture \"all\", .emit \"quote \\{ (@\\{tokens\\} + @\\{tokens\\}) \\}\")",
                  "import App.Macros\nlet value = #twice {: 21 :}; value")
                  .as_int(),
              42);
}

TEST(Eval, ImportedMacroMalformedPackageManifestFails)
{
    auto message = eval_error_with_macro_package_manifest_module_file(
        "version \"0.1.0\"\n",
        "module App.Macros\nexport macro answer = parseDsl(.context \"expression\", .capture "
        "\"all\", .emit \"quote \\{ 42 \\}\")",
        "import App.Macros\nlet value = #answer {: ignored :}; value");
    EXPECT_NE(message.find("must declare package <name>"), std::string::npos);
}

TEST(Eval, QuoteIntroducedNamesAreFreshPhase11)
{
    EXPECT_EQ(eval_ok("macro makeTemp = parseDsl(.context \"declaration\", .capture \"all\", "
                      ".emit \"quote \\{ let temp = 40 \\}\"); let temp = 1; #makeTemp {: "
                      "ignored :}; temp")
                  .as_int(),
              1);
}

TEST(Eval, FunctionDecoratorMacroCanEmitOriginalDeclarationPhase12)
{
    EXPECT_EQ(eval_ok("macro keep = func (.decl DeclNode) -> *DeclNode { emit; decl }; @keep let "
                      "value = 42; value")
                  .as_int(),
              42);
}

TEST(Eval, FunctionDecoratorMacroCanEmitQuoteDeclarationPhase12)
{
    EXPECT_EQ(eval_ok("macro addHelper = func (.decl DeclNode) -> *DeclNode { emit quote { let "
                      "helper = 1 }; decl }; @addHelper let value = 42; value")
                  .as_int(),
              42);
}

TEST(Eval, FunctionDecoratorMacroCanEmitMultipleQuoteDeclarationsPhase13)
{
    EXPECT_EQ(eval_ok("macro addHelpers = func (.decl DeclNode) -> *DeclNode { emit quote { let "
                      "helper = 1; let derived = helper + 1 }; decl }; @addHelpers let value = "
                      "42; value")
                  .as_int(),
              42);
}

TEST(Eval, BacktickQuoteNameEscapesHygienePhase13)
{
    EXPECT_EQ(eval_ok("macro inject = func (.decl DeclNode) -> *DeclNode { emit quote { let "
                      "`logger` = 41 }; decl }; @inject let value = logger + 1; value")
                  .as_int(),
              42);
}

TEST(Eval, FunctionDecoratorMacroCanSpliceDeclarationPhase13)
{
    EXPECT_EQ(eval_ok("macro identity = func (.decl DeclNode) -> *DeclNode { quote { "
                      "splice(decl) } }; @identity let value = 42; value")
                  .as_int(),
              42);
}

TEST(Eval, FunctionParserDslMacroCanReturnQuotePhase13)
{
    EXPECT_EQ(eval_ok("macro answer = func (.tokens TokenStream) -> ASTNode { quote { 42 } }; "
                      "let value = #answer {: ignored tokens :}; value")
                  .as_int(),
              42);
}

TEST(Eval, StaticMacroExecutorSupportsLetBoundAstPhase13)
{
    EXPECT_EQ(eval_ok("macro inject = func (.decl DeclNode) -> *DeclNode { let out = quote { let "
                      "`helper` = 41 }; emit out; decl }; @inject let value = helper + 1; value")
                  .as_int(),
              42);
}

TEST(Eval, FunctionParserDslMacroCanReturnLetBoundAstPhase13)
{
    EXPECT_EQ(eval_ok("macro answer = func (.tokens TokenStream) -> ASTNode { let out = quote { "
                      "42 }; out }; let value = #answer {: ignored tokens :}; value")
                  .as_int(),
              42);
}

TEST(Eval, ImportedFunctionMacroCanUseDefinitionSiteHelperPhase13)
{
    EXPECT_EQ(
        eval_with_macro_module_file(
            "module App.Macros\nlet hidden = func () -> Int { 41 }\nexport macro inject = func "
            "(.decl DeclNode) -> *DeclNode { emit quote { let `answer` = hidden() + 1 }; "
            "decl }",
            "import App.Macros\n@inject let value = answer; value")
            .as_int(),
        42);
}

TEST(Eval, ImportedParserDslCanUseDefinitionSiteHelperPhase13)
{
    EXPECT_EQ(eval_with_macro_module_file(
                  "module App.Macros\nlet hidden = func () -> Int { 41 }\nexport macro answer = "
                  "parseDsl(.context \"expression\", .capture \"all\", .emit \"quote \\{ "
                  "hidden() + 1 \\}\")",
                  "import App.Macros\nlet value = #answer {: ignored :}; value")
                  .as_int(),
              42);
}

TEST(Eval, FunctionMacroDeclarationIsCollectedBeforeEvaluationPhase12)
{
    EXPECT_EQ(eval_ok("macro logged = func (.decl DeclNode) -> *DeclNode { decl }; 1").as_int(), 1);
}

TEST(Eval, QuoteSpliceEmitRequireMacroContextPhase8)
{
    EXPECT_EQ(eval_runtime_error("quote { x + 1 }"),
              "quote expression requires static macro expansion context");
    EXPECT_EQ(eval_runtime_error("splice(original)"),
              "splice expression requires surrounding quote context");
    EXPECT_EQ(eval_runtime_error("emit(decl)"),
              "emit expression requires static macro expansion context");
}

// ── Arithmetic ────────────────────────────────────────────────────────────────
TEST(Eval, AddInts)
{
    EXPECT_EQ(eval_ok("1 + 2").as_int(), 3);
}
TEST(Eval, SubInts)
{
    EXPECT_EQ(eval_ok("5 - 3").as_int(), 2);
}
TEST(Eval, MulInts)
{
    EXPECT_EQ(eval_ok("3 * 4").as_int(), 12);
}
TEST(Eval, DivInts)
{
    EXPECT_EQ(eval_ok("10 / 4").as_int(), 2);
}
TEST(Eval, ModInts)
{
    EXPECT_EQ(eval_ok("10 % 3").as_int(), 1);
}
TEST(Eval, FloatArith)
{
    EXPECT_DOUBLE_EQ(eval_ok("1.5 + 2.5").as_float(), 4.0);
}
TEST(Eval, IntFloatMix)
{
    EXPECT_DOUBLE_EQ(eval_ok("1 + 2.0").as_float(), 3.0);
}

// ── Comparisons ───────────────────────────────────────────────────────────────
TEST(Eval, EqTrue)
{
    EXPECT_TRUE(eval_ok("1 = 1").as_bool());
}
TEST(Eval, EqFalse)
{
    EXPECT_FALSE(eval_ok("1 = 2").as_bool());
}
TEST(Eval, NEq)
{
    EXPECT_TRUE(eval_ok("1 != 2").as_bool());
}
TEST(Eval, Lt)
{
    EXPECT_TRUE(eval_ok("1 < 2").as_bool());
}
TEST(Eval, Gt)
{
    EXPECT_TRUE(eval_ok("2 > 1").as_bool());
}
TEST(Eval, LEq)
{
    EXPECT_TRUE(eval_ok("2 <= 2").as_bool());
}
TEST(Eval, GEq)
{
    EXPECT_TRUE(eval_ok("2 >= 2").as_bool());
}

// ── Boolean logic ─────────────────────────────────────────────────────────────
TEST(Eval, And_TT)
{
    EXPECT_TRUE(eval_ok("true and true").as_bool());
}
TEST(Eval, And_TF)
{
    EXPECT_FALSE(eval_ok("true and false").as_bool());
}
TEST(Eval, Or_FF)
{
    EXPECT_FALSE(eval_ok("false or false").as_bool());
}
TEST(Eval, Or_TF)
{
    EXPECT_TRUE(eval_ok("false or true").as_bool());
}
TEST(Eval, Not)
{
    EXPECT_FALSE(eval_ok("not true").as_bool());
}

// ── String concatenation ──────────────────────────────────────────────────────
TEST(Eval, StringConcat)
{
    auto v = eval_ok("\"foo\" + \"bar\"");
    EXPECT_EQ(v.as_string(), "foobar");
}

// ── Let binding ───────────────────────────────────────────────────────────────
TEST(Eval, LetBinding)
{
    auto v = eval_ok("let x = 10; x");
    EXPECT_EQ(v.as_int(), 10);
}

TEST(Eval, LetMut)
{
    auto v = eval_ok("let x : mut Int = 1; x = 2; x");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, MutFieldAssignWritesBack)
{
    auto v = eval_ok("let Box = struct (.x Int); let b : mut _ = Box(.x 1); b.x = 2; b.x");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, MutFieldAssignChainedWritesBack)
{
    auto v = eval_ok("let Box = struct (.x Int); let Outer = struct (.inner Box);"
                     " let o : mut _ = Outer(.inner Box(.x 1)); o.inner.x = 2; o.inner.x");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, MutFieldAssignImmutableBindingRuntimeError)
{
    EvalHarness h{"let Box = struct (.x Int); let b = Box(.x 1); b.x = 2"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}

TEST(Eval, MutFieldAssignDoesNotMutateSourceCopy)
{
    auto v = eval_ok("let Box = struct (.x Int); let b = Box(.x 1);"
                     " let c : mut _ = b; c.x = 2; b.x");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, MutIndexAssignWritesBack)
{
    auto v = eval_ok("let xs : mut *Int = (1, 2, 3); xs.0 = 9; xs.0");
    EXPECT_EQ(v.as_int(), 9);
}

TEST(Eval, MutIndexAssignChainedFieldWritesBack)
{
    auto v = eval_ok("let Box = struct (.xs *Int); let b : mut _ = Box(.xs (1, 2, 3));"
                     " b.xs.0 = 9; b.xs.0");
    EXPECT_EQ(v.as_int(), 9);
}

TEST(Eval, MutIndexAssignImmutableBindingRuntimeError)
{
    EvalHarness h{"let xs : *Int = (1, 2, 3); xs.0 = 9"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}

TEST(Eval, MutIndexAssignDoesNotMutateSourceCopy)
{
    auto v = eval_ok("let xs : *Int = (1, 2, 3); let ys : mut *Int = xs;"
                     " ys.0 = 9; xs.0");
    EXPECT_EQ(v.as_int(), 1);
}

// ── ref ─────────────────────────────────────────────────────────────────────
TEST(Eval, RefCall_WritesBackMutableBinding)
{
    auto v = eval_ok("let bump = func (.x ref mut Int) -> Int { x = x + 1; x };"
                     " let n : mut Int = 1; bump(ref n); n");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, RefCall_ReadOnlyReference)
{
    auto v = eval_ok("let get = func (.x ref Int) -> Int { x };"
                     " let n = 1; get(ref n)");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, RefCall_ReturnsUpdatedValue)
{
    auto v = eval_ok("let add = func (.x ref mut Int, .y Int) -> Int { x = x + y; x };"
                     " let n : mut Int = 3; add(ref n, 4)");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, RefCall_MissingRefMarkerRuntimeError)
{
    EvalHarness h{"let bump = func (.x ref mut Int) -> Int { x = x + 1; x };"
                  " let n : mut Int = 1; bump(n)"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}

TEST(Eval, RefCall_ImmutableRuntimeError)
{
    EvalHarness h{"let bump = func (.x ref mut Int) -> Int { x = x + 1; x };"
                  " let n = 1; bump(ref n)"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}

TEST(Eval, RefCall_NamedArgumentWritesBack)
{
    auto v = eval_ok("let add = func (.x ref mut Int, .y Int) -> Int { x = x + y; x };"
                     " let n : mut Int = 3; add(.y 4, .x ref n); n");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, RefCall_FieldWritesBackMutableBinding)
{
    auto v = eval_ok("let Box = struct (.x Int);"
                     " let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
                     " let b : mut _ = Box(.x 1); bump(ref b.x); b.x");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, RefCall_ChainedFieldWritesBackMutableBinding)
{
    auto v = eval_ok("let Box = struct (.x Int); let Outer = struct (.inner Box);"
                     " let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
                     " let o : mut _ = Outer(.inner Box(.x 1)); bump(ref o.inner.x); o.inner.x");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, RefCall_ListIndexWritesBackMutableBinding)
{
    auto v = eval_ok("let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
                     " let xs : mut *Int = (1, 2, 3); bump(ref xs.0); xs.0");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, RefCall_ChainedListIndexWritesBackMutableBinding)
{
    auto v = eval_ok("let Box = struct (.xs *Int);"
                     " let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
                     " let b : mut _ = Box(.xs (1, 2, 3)); bump(ref b.xs.0); b.xs.0");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, RefCall_ListIndexExpressionRuntimeError)
{
    EvalHarness h{"let bump = func (.v ref mut Int) -> Int { v = v + 1; v };"
                  " let xs : mut *Int = (1, 2, 3); bump(ref at(xs, 1))"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}

TEST(Eval, RefCall_NamedArgumentMissingRefMarkerRuntimeError)
{
    EvalHarness h{"let add = func (.x ref mut Int, .y Int) -> Int { x = x + y; x };"
                  " let n : mut Int = 3; add(.y 4, .x n)"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}

// ── Pack broadcast ───────────────────────────────────────────────────────────
TEST(Eval, PackBroadcast_BinaryScalar)
{
    auto v = eval_ok("let xs = (1, 2, 3); *(xs + 1)");
    ASSERT_EQ(v.kind(), ValueKind::List);
    ASSERT_EQ(v.as_list().size(), 3u);
    EXPECT_EQ(v.as_list()[0].as_int(), 2);
    EXPECT_EQ(v.as_list()[1].as_int(), 3);
    EXPECT_EQ(v.as_list()[2].as_int(), 4);
}

TEST(Eval, PackBroadcast_Elementwise)
{
    auto v = eval_ok("let xs = (1, 2, 3); let ys = (4, 5, 6); *(xs + ys)");
    ASSERT_EQ(v.kind(), ValueKind::List);
    ASSERT_EQ(v.as_list().size(), 3u);
    EXPECT_EQ(v.as_list()[0].as_int(), 5);
    EXPECT_EQ(v.as_list()[1].as_int(), 7);
    EXPECT_EQ(v.as_list()[2].as_int(), 9);
}

TEST(Eval, PackBroadcast_FieldAccess)
{
    auto v = eval_ok("let Point = struct (.x Int, .y Int);"
                     " let ps = (Point(.x 1, .y 2), Point(.x 3, .y 4));"
                     " *(ps.x)");
    ASSERT_EQ(v.kind(), ValueKind::List);
    ASSERT_EQ(v.as_list().size(), 2u);
    EXPECT_EQ(v.as_list()[0].as_int(), 1);
    EXPECT_EQ(v.as_list()[1].as_int(), 3);
}

TEST(Eval, StructNormalize_ReturnsNamedTuple)
{
    EXPECT_EQ(eval_ok("let Point = struct (.x Int, .y Int);"
                      " let p = Point(.x 3, .y 4);"
                      " let t = *p; t.x + t.y")
                  .as_int(),
              7);
}

TEST(Eval, StructPropertyGetter)
{
    EXPECT_EQ(eval_ok("let Point = struct (.x Int, .y Int);"
                      " extend Point { sum { get { self.x + self.y } } }"
                      " let p = Point(.x 3, .y 4); p.sum")
                  .as_int(),
              7);
}

TEST(Eval, StructPropertySetter)
{
    EXPECT_EQ(eval_ok("let Point = struct (.x Int, .y Int);"
                      " extend Point { sum { get { self.x + self.y } set(.v Int) { self.x = v } } }"
                      " let p : mut Point = Point(.x 3, .y 4); p.sum = 10; p.x")
                  .as_int(),
              10);
}

TEST(Eval, EnumCasesAndPayloadPatterns)
{
    EXPECT_EQ(eval_ok("let Color = enum { Red; Rgb(.r Int, .g Int, .b Int) };"
                      " let c : Color = Rgb(.r 1, .g 2, .b 3);"
                      " match c { case Red -> 0; case Rgb(.r, .g, .b) -> r + g + b }")
                  .as_int(),
              6);
}

TEST(Eval, FirstClassRefValue)
{
    EXPECT_EQ(eval_ok("let x : mut Int = 1; let r : ref Int = ref x; r.value = 4; x").as_int(), 4);
}

TEST(Eval, FirstClassRefFieldValue)
{
    EXPECT_EQ(eval_ok("let Point = struct (.x Int, .y Int);"
                      " let p : mut Point = Point(.x 1, .y 2);"
                      " let r : ref Int = ref p.x; r.value = 5; p.x")
                  .as_int(),
              5);
}

TEST(Eval, FirstClassRefReturnsCallerOrigin)
{
    EXPECT_EQ(eval_ok("let id = func (.x ref mut Int) -> ref Int { x };"
                      " let v : mut Int = 1; let r = id(.x ref v); r.value = 9; v")
                  .as_int(),
              9);
}

TEST(Eval, PackBroadcast_AsyncLaunchProducesAsyncPack)
{
    auto v = eval_ok(R"(
        let fetch = func (.id Int) -> async Int { id + 1 }
        let ids = (1, 2, 3)
        *(fetch(ids))
    )");
    ASSERT_EQ(v.kind(), ValueKind::List);
    ASSERT_EQ(v.as_list().size(), 3u);
    for (const auto& elem : v.as_list())
    {
        EXPECT_EQ(elem.kind(), ValueKind::Async);
        EXPECT_EQ(elem.as_async().run_policy, AsyncRunPolicy::HostWorkerEligible);
    }
}

TEST(Eval, PackBroadcast_AsyncLaunchDoesNotBlockBroadcastCreation)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fetch = func (.id Int) -> async Int { count = count + 1; id + 1 }
        let ids = (1, 2, 3)
        let results = *(fetch(ids))
        0
    )");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, PackBroadcast_AsyncLaunchCompletesDroppedMutableCaptureElements)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fetch = func (.id Int) -> async Int { count = count + 1; id + 1 }
        {
            let ids = (1, 2, 3)
            let results = *(fetch(ids))
            0
        }
        count
    )");
    EXPECT_EQ(v.as_int(), 3);
}

TEST(Eval, PackBroadcast_MutableCaptureUsesInlinePolicy)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fetch = func (.id Int) -> async Int { count = count + 1; id + 1 }
        let ids = (1, 2, 3)
        *(fetch(ids))
    )");
    ASSERT_EQ(v.kind(), ValueKind::List);
    ASSERT_EQ(v.as_list().size(), 3u);
    for (const auto& elem : v.as_list())
    {
        ASSERT_EQ(elem.kind(), ValueKind::Async);
        EXPECT_EQ(elem.as_async().run_policy, AsyncRunPolicy::InlineOnly);
    }
}

TEST(Eval, PackBroadcast_RetainedAsyncValueSurvivesEvaluatorTeardown)
{
    Value retained;
    {
        EvalHarness h{R"(
            let base = 10
            let fetch = func (.id Int) -> async Int { id + base }
            let ids = (1, 2, 3)
            *(fetch(ids))
        )"};
        auto r = h.run();
        ASSERT_TRUE(r.has_value());
        ASSERT_EQ(r->kind(), ValueKind::List);
        ASSERT_EQ(r->as_list().size(), 3u);
        retained = r->as_list()[0];
        ASSERT_EQ(retained.kind(), ValueKind::Async);
        EXPECT_EQ(retained.as_async().run_policy, AsyncRunPolicy::HostWorkerEligible);
    }

    SourceManager sm{""};
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    auto forced = evaluator.force_async(retained, SourceSpan{});
    ASSERT_TRUE(forced.has_value());
    EXPECT_EQ(forced->as_int(), 11);
}

TEST(Eval, PackBroadcast_RetainedRuntimeErrorSurvivesEvaluatorTeardown)
{
    Value retained;
    {
        EvalHarness h{R"(
            let fetch = func (.id Int) -> async Int { id / 0 }
            let ids = (1, 2, 3)
            *(fetch(ids))
        )"};
        auto r = h.run();
        ASSERT_TRUE(r.has_value());
        ASSERT_EQ(r->kind(), ValueKind::List);
        ASSERT_EQ(r->as_list().size(), 3u);
        retained = r->as_list()[0];
        ASSERT_EQ(retained.kind(), ValueKind::Async);
        EXPECT_EQ(retained.as_async().run_policy, AsyncRunPolicy::HostWorkerEligible);
    }

    SourceManager sm{""};
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    auto forced = evaluator.force_async(retained, SourceSpan{});
    ASSERT_FALSE(forced.has_value());
    ASSERT_TRUE(std::holds_alternative<RuntimeError>(forced.error()));
    EXPECT_EQ(std::get<RuntimeError>(forced.error()).message, "integer division by zero");
}

TEST(Eval, RetainedPendingAsyncCallSurvivesEvaluatorTeardown)
{
    Value retained;
    {
        EvalHarness h{R"(
            let base = 40
            let next = func () -> async Int { base + 2 }
            next()
        )"};
        auto r = h.run();
        ASSERT_TRUE(r.has_value());
        ASSERT_EQ(r->kind(), ValueKind::Async);
        retained = std::move(*r);
    }

    SourceManager sm{""};
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    auto forced = evaluator.force_async(retained, SourceSpan{});
    ASSERT_TRUE(forced.has_value());
    EXPECT_EQ(forced->as_int(), 42);
    EXPECT_EQ(retained.as_async().run_policy, AsyncRunPolicy::HostWorkerEligible);
}

TEST(Eval, PackBroadcast_AsyncLaunchAwaitJoin)
{
    auto v = eval_ok(R"(
        let fetch = func (.id Int) -> async Int { id + 1 }
        let ids = (1, 2, 3)
        let results = *(fetch(ids))
        await results
    )");
    ASSERT_EQ(v.kind(), ValueKind::List);
    ASSERT_EQ(v.as_list().size(), 3u);
    EXPECT_EQ(v.as_list()[0].as_int(), 2);
    EXPECT_EQ(v.as_list()[1].as_int(), 3);
    EXPECT_EQ(v.as_list()[2].as_int(), 4);
}

TEST(Eval, PackBroadcast_AsyncLaunchAwaitJoinCachesElements)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fetch = func (.id Int) -> async Int { count = count + 1; id + 1 }
        let ids = (1, 2, 3)
        let results = *(fetch(ids))
        let first = await results
        let second = await results
        count * 1000 + at(first, 0) * 100 + at(second, 2)
    )");
    EXPECT_EQ(v.as_int(), 3204);
}

TEST(Eval, PackBroadcast_AsyncLaunchCachesThrownElements)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fail = func (.id Int) -> async Int?IOError { count = count + 1; throw IOError }
        let ids = (1, 2, 3)
        let results = *(fail(ids))
        let first = try? await at(results, 0)
        let second = try? await at(results, 1)
        let third = try? await at(results, 2)
        count
    )");
    EXPECT_EQ(v.as_int(), 3);
}

TEST(Eval, PackBroadcast_AsyncLaunchRuntimeErrorSurfacesAtAwait)
{
    EXPECT_EQ(eval_runtime_error(R"(
        let fetch = func (.id Int) -> async Int { id / 0 }
        let ids = (1, 2, 3)
        let results = *(fetch(ids))
        await at(results, 0)
    )"),
              "integer division by zero");
}

TEST(Eval, PackBroadcast_LengthMismatchThrows)
{
    EvalHarness h{"let xs = (1, 2); let ys = (3, 4, 5); *(xs + ys)"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}

// ── Block ─────────────────────────────────────────────────────────────────────
TEST(Eval, BlockReturn)
{
    auto v = eval_ok("{ let x = 3; x * x }");
    EXPECT_EQ(v.as_int(), 9);
}

// ── If/else ───────────────────────────────────────────────────────────────────
TEST(Eval, IfTrue)
{
    EXPECT_EQ(eval_ok("if true { 1 } else { 2 }").as_int(), 1);
}
TEST(Eval, IfFalse)
{
    EXPECT_EQ(eval_ok("if false { 1 } else { 2 }").as_int(), 2);
}
TEST(Eval, IfNoElse_Nil)
{
    auto v = eval_ok("if false { 1 }");
    EXPECT_TRUE(v.is_nil());
}

// ── Function + call ───────────────────────────────────────────────────────────
TEST(Eval, FuncCall)
{
    auto v = eval_ok(R"(
        let double = func (.x Int) -> Int { x * 2 }
        double(21)
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, FuncDefaultArg)
{
    auto v = eval_ok(R"(
        let add = func (.x Int, .y Int = 2) -> Int { x + y }
        add(40)
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, FuncDefaultArg_NamedArgumentUsesDefault)
{
    auto v = eval_ok(R"(
        let add = func (.x Int, .y Int = 2) -> Int { x + y }
        add(.x 40)
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, FuncCall_NamedArgumentsCanBeReorderedByName)
{
    auto v = eval_ok(R"(
        let choose = func (.x Int, .y String) -> String { y }
        choose(.y "ok", .x 1)
    )");
    EXPECT_EQ(v.as_string(), "ok");
}

TEST(Eval, FuncCall_NamedArgumentForPositionalFunctionRuntimeError)
{
    EXPECT_EQ(eval_runtime_error(R"(
        let f = func (Int) -> Int { 1 }
        f(.x 1)
    )"),
              "unknown named argument 'x'");
}

TEST(Eval, FuncDefaultArg_MixedNamedAndPositionalMissingNamedRequiredArg)
{
    EXPECT_EQ(eval_runtime_error(R"(
        let add = func (.x Int, .y Int = 2) -> Int { x + y }
        add(.y 2, 40)
    )"),
              "missing named argument 'x'");
}

TEST(Eval, FuncDefaultArg_UnknownNamedArgumentRuntimeError)
{
    EXPECT_EQ(eval_runtime_error(R"(
        let add = func (.x Int, .y Int = 2) -> Int { x + y }
        add(.x 40, .z 2)
    )"),
              "unknown named argument 'z'");
}

TEST(Eval, FuncDefaultArg_DuplicateNamedArgumentRuntimeError)
{
    EXPECT_EQ(eval_runtime_error(R"(
        let add = func (.x Int, .y Int = 2) -> Int { x + y }
        add(.x 40, .x 41)
    )"),
              "duplicate named argument 'x'");
}

TEST(Eval, FuncRecursion)
{
    auto v = eval_ok(R"(
        let fib = func (.n Int) -> Int {
            if n <= 1 { n } else { fib(n - 1) + fib(n - 2) }
        }
        fib(5)
    )");
    EXPECT_EQ(v.as_int(), 5);
}

TEST(Eval, ReturnEarly)
{
    auto v = eval_ok(R"(
        let sign = func (.n Int) -> Int {
            if n > 0 { return 1 }
            if n < 0 { return -1 }
            0
        }
        sign(-5)
    )");
    EXPECT_EQ(v.as_int(), -1);
}

// ── Closures ──────────────────────────────────────────────────────────────────
TEST(Eval, ClosureBasic)
{
    auto v = eval_ok(R"(
        let add = { x, y -> x + y }
        add(3, 4)
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, ClosureCapture)
{
    auto v = eval_ok(R"(
        let offset = 10
        let add_offset = { x -> x + offset }
        add_offset(5)
    )");
    EXPECT_EQ(v.as_int(), 15);
}

TEST(Eval, ClosureArgShorthand)
{
    auto v = eval_ok(R"(
        let double = { $0 * 2 }
        double(21)
    )");
    EXPECT_EQ(v.as_int(), 42);
}

// ── List ──────────────────────────────────────────────────────────────────────
TEST(Eval, ListLit)
{
    auto v = eval_ok("(1, 2, 3)");
    EXPECT_EQ(v.kind(), ValueKind::List);
    EXPECT_EQ(v.as_list().size(), 3u);
}

TEST(Eval, ListAt)
{
    auto v = eval_ok("at((10, 20, 30), 1)");
    EXPECT_EQ(v.as_int(), 20);
}

TEST(Eval, ListAppend)
{
    auto v = eval_ok("count(append((1, 2), 3))");
    EXPECT_EQ(v.as_int(), 3);
}

// ── Dict ──────────────────────────────────────────────────────────────────────
TEST(Eval, DictLit)
{
    auto v = eval_ok("[\"a\" 1, \"b\" 2]");
    EXPECT_EQ(v.kind(), ValueKind::Dict);
    EXPECT_EQ(v.as_dict().size(), 2u);
}

// ── Range ─────────────────────────────────────────────────────────────────────
TEST(Eval, RangeCollect)
{
    auto v = eval_ok("collect(1..5)");
    EXPECT_EQ(v.kind(), ValueKind::List);
    EXPECT_EQ(v.as_list().size(), 4u); // 1,2,3,4 exclusive
}

TEST(Eval, RangeInclusiveCollect)
{
    auto v = eval_ok("collect(1...5)");
    EXPECT_EQ(v.kind(), ValueKind::List);
    EXPECT_EQ(v.as_list().size(), 5u); // 1,2,3,4,5
}

// ── Pattern matching ──────────────────────────────────────────────────────────
TEST(Eval, MatchWildcard)
{
    auto v = eval_ok("match 42 { case _ -> \"any\" }");
    EXPECT_EQ(v.as_string(), "any");
}

TEST(Eval, MatchIntValue)
{
    auto v = eval_ok("match 2 { case 1 -> \"one\"; case 2 -> \"two\"; case _ -> \"other\" }");
    EXPECT_EQ(v.as_string(), "two");
}

TEST(Eval, MatchBind)
{
    auto v = eval_ok("match 42 { case n -> n + 1 }");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchTypePatternConcrete)
{
    auto v = eval_ok(
        "match 42 { case : String -> \"string\"; case : Int -> \"int\"; case _ -> \"other\" }");
    EXPECT_EQ(v.as_string(), "int");
}

TEST(Eval, MatchTypePatternPredicate)
{
    auto v = eval_ok("match 42 { case : any Numeric -> \"numeric\"; case _ -> \"other\" }");
    EXPECT_EQ(v.as_string(), "numeric");
}

TEST(Eval, MatchStrictTypePatternBinds)
{
    auto v = eval_ok("match 42 { case String s -> 0; case Int i -> i + 1 }");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchGuardBoolCondition)
{
    auto v = eval_ok("match 42 { case Int i where i > 0 -> i + 1; case _ -> 0 }");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchGuardAsyncBoolCondition)
{
    auto v = eval_ok(R"(
        let ready = func () -> async Bool { true }
        match 42 { case Int i where ready() -> i + 1; case _ -> 0 }
    )");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchGuardNonBoolRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("match 42 { case Int i where i -> i; case _ -> 0 }"),
              "match guard must be Bool, got Int");
}

TEST(Eval, CaseClosureGuardNonBoolRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let f = { case Int i where i -> i; case _ -> 0 }; f(42)"),
              "case guard must be Bool, got Int");
}

TEST(Eval, CaseClosureGuardFalseFallsThrough)
{
    auto v = eval_ok("let f = { case Int i where i < 0 -> i; case _ -> 0 }; f(42)");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, CaseClosureGuardAsyncBoolCondition)
{
    auto v = eval_ok(R"(
        let ready = func () -> async Bool { true }
        let f = { case Int i where ready() -> i + 1; case _ -> 0 }
        f(42)
    )");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchOptionalSomeStrictTypePattern)
{
    auto v = eval_ok("let value : Int? = 42; match value { case Int i -> i + 1; case Nil n -> 0 }");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchOptionalNilStrictTypePattern)
{
    auto v =
        eval_ok("let value : Int? = nil; match value { case Int i -> i + 1; case Nil n -> 0 }");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, MatchThrowableSuccessStrictTypePattern)
{
    auto v = eval_ok(R"(
        let read = func () -> Int?IOError { 42 }
        match read() { case Int i -> i + 1; case IOError e -> 0 }
    )");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchThrowableErrorStrictTypePattern)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?String { throw "oops" }
        match fail() { case Int i -> i; case String e -> e }
    )");
    EXPECT_EQ(v.as_string(), "oops");
}

TEST(Eval, MatchThrowableUnionErrorStrictTypePattern)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?(IOError | ParseError) { throw ParseError "bad" }
        match fail() { case Int i -> i; case IOError e -> 0; case ParseError e -> e }
    )");
    EXPECT_EQ(v.as_string(), "bad");
}

TEST(Eval, MatchThrowableUnmatchedErrorRuntimeError)
{
    EXPECT_EQ(eval_runtime_error(R"(
        let fail = func () -> Int?ParseError { throw ParseError }
        match fail() { case Int i -> i; case IOError e -> 0 }
    )"),
              "no matching case arm for ParseError(<error ParseError: nil>)");
}

TEST(Eval, MatchNestedBindTypePattern)
{
    auto v = eval_ok("match 42 { case x : Int -> x + 1; case _ -> 0 }");
    EXPECT_EQ(v.as_int(), 43);
}

TEST(Eval, MatchNestedTupleTypePattern)
{
    auto v = eval_ok("match (.x 3, .y \"ok\") { case (.x : Int, .y : String) -> x; case _ -> 0 }");
    EXPECT_EQ(v.as_int(), 3);
}

TEST(Eval, MatchWholePatternTypeConstraint)
{
    auto v = eval_ok(R"(
        let Point = struct (.x Int, .y Int)
        let p = Point(.x 3, .y 4)
        match p { case (.x, .y) : Point -> x + y; case _ -> 0 }
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, MatchNestedPercentPattern)
{
    auto v = eval_ok("match (.x 1, .y 2) { case p%(.x, .y) -> x + y; case _ -> 0 }");
    EXPECT_EQ(v.as_int(), 3);
}

TEST(Eval, MatchListPatternWithMiddlePack)
{
    auto v = eval_ok("match (1, 2, 3, 4) { case (head, *middle%(a, b), last) -> head + a + b + "
                     "last; case _ -> 0 }");
    EXPECT_EQ(v.as_int(), 10);
}

TEST(Eval, MatchListPatternLengthMismatchFallsThrough)
{
    auto v = eval_ok("match (1, 2) { case (head, *middle, last, extra) -> 0; case _ -> 9 }");
    EXPECT_EQ(v.as_int(), 9);
}

TEST(Eval, LetNestedPercentPatternBinding)
{
    auto v = eval_ok(R"(
        let (u, v%(.x, .y)) = (42, (.x 0, .y "abc"))
        u + x
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, LetNamedTupleFieldNestedPercentPatternBinding)
{
    auto v = eval_ok(R"(
        let (.x%(a, b), .y) = (.x (42, 0), .y "abc")
        a + b
    )");
    EXPECT_EQ(v.as_int(), 42);
}

// ── Struct ────────────────────────────────────────────────────────────────────
TEST(Eval, StructCreate)
{
    auto v = eval_ok(R"(
        let Point = struct (.x Int, .y Int)
        let p = Point(.x 3, .y 4)
        p.x + p.y
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, DuplicateField_NamedTupleRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("(.x 1, .x 2)"), "duplicate field 'x'");
}

TEST(Eval, DuplicateField_StructRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let Box = struct (.x Int, .x String)"), "duplicate field 'x'");
}

TEST(Eval, DuplicateField_StructConstructorRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let Box = struct (.x Int); Box(.x 1, .x 2)"),
              "duplicate field 'x'");
}

TEST(Eval, UnknownField_StructConstructorRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let Box = struct (.x Int); Box(.z 1)"), "unknown field 'z'");
}

TEST(Eval, DuplicateMethod_TraitRuntimeError)
{
    EXPECT_EQ(
        eval_runtime_error(
            "trait <forall T> Speaker { speak(.self T) -> String; speak(.self T) -> String }"),
        "duplicate method 'speak'");
}

TEST(Eval, DuplicateTraitMember_AssociatedTypeRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("trait <forall T> Queryable { associated ElementType = T; "
                                 "associated ElementType = T.Inner }"),
              "duplicate trait member 'ElementType'");
}

TEST(Eval, DuplicateTraitMember_AssociatedTypeAndMethodRuntimeError)
{
    EXPECT_EQ(eval_runtime_error(
                  "trait <forall T> Queryable { associated next = T; next(.self T) -> T }"),
              "duplicate trait member 'next'");
}

TEST(Eval, DuplicateTraitMember_MethodAndAssociatedTypeRuntimeError)
{
    EXPECT_EQ(eval_runtime_error(
                  "trait <forall T> Queryable { next(.self T) -> T; associated next = T }"),
              "duplicate trait member 'next'");
}

TEST(Eval, DuplicateBinding_TraitAndValueRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("trait <forall T> Marker { }; let Marker = 1"),
              "duplicate binding 'Marker'");
}

TEST(Eval, DuplicateBinding_ValueAndTraitRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let Marker = 1; trait <forall T> Marker { }"),
              "duplicate binding 'Marker'");
}

TEST(Eval, DuplicateBinding_TraitAndTraitAliasRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("trait <forall T> Marker { }; trait Marker = Printable"),
              "duplicate binding 'Marker'");
}

TEST(Eval, DuplicateBinding_TraitAliasRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("trait Alias = Printable; trait Alias = Hashable"),
              "duplicate binding 'Alias'");
}

TEST(Eval, DuplicateBinding_TraitAliasAndValueRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("trait Alias = Printable; let Alias = 1"),
              "duplicate binding 'Alias'");
}

TEST(Eval, DuplicateBinding_TraitRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("trait <forall T> Marker { }; trait <forall T> Marker { }"),
              "duplicate binding 'Marker'");
}

TEST(Eval, DuplicateMethod_ExtendRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let Box = struct (.x Int); extend Box { get(.self Box) -> Int { "
                                 "self.x } get(.self Box) -> Int { 0 } }"),
              "duplicate method 'get'");
}

TEST(Eval, DuplicateMethod_ConstrainedExtendRuntimeError)
{
    EXPECT_EQ(eval_runtime_error(
                  "trait <forall Q> Queryable { next(.self Q) -> Int } extend <any Queryable C> C "
                  "{ peek(.self C) -> Int { self.next() } peek(.self C) -> Int { 0 } }"),
              "duplicate method 'peek'");
}

TEST(Eval, DuplicateMethod_ExtendAcrossBlocksRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let Box = struct (.x Int); extend Box { get(.self Box) -> Int { "
                                 "self.x } } extend Box { get(.self Box) -> Int { 0 } }"),
              "duplicate method 'get'");
}

TEST(Eval, DuplicateMethod_ConstrainedExtendAcrossBlocksRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("trait <forall Q> Queryable { next(.self Q) -> Int } extend <any "
                                 "Queryable C> C { peek(.self C) -> Int { self.next() } } extend "
                                 "<any Queryable C> C { peek(.self C) -> Int { 0 } }"),
              "duplicate method 'peek'");
}

// ── Error propagation ─────────────────────────────────────────────────────────
TEST(Eval, ThrowLiteral)
{
    EXPECT_TRUE(eval_throws("throw \"oops\""));
}

TEST(Eval, ThrowLowercaseIdentifierPayload)
{
    auto v = eval_ok(R"(
        let message = "oops"
        try { throw message }
        catch String msg { msg }
    )");
    EXPECT_EQ(v.as_string(), "oops");
}

TEST(Eval, TryCatch)
{
    auto v = eval_ok(R"(
        try { throw "oops" }
        catch String msg { "caught: " + msg }
    )");
    EXPECT_EQ(v.as_string(), "caught: oops");
}

TEST(Eval, AwaitAsyncReturnTransparent)
{
    auto v = eval_ok("let f = func () -> async Int { 41 + 1 }; await f()");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AsyncFunctionReturnsAsyncValue)
{
    auto v = eval_ok("let f = func () -> async Int { 42 }; f()");
    EXPECT_EQ(v.kind(), ValueKind::Async);
}

TEST(Eval, AsyncFunctionCallIsLazyUntilAwait)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let next = func () -> async Int { count = count + 1; count }
        let pending = next()
        count
    )");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, AwaitAsyncFunctionForcesLazyCall)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let next = func () -> async Int { count = count + 1; count }
        let pending = next()
        await pending
    )");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, AwaitAsyncFunctionCachesLazyResult)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let next = func () -> async Int { count = count + 1; count }
        let pending = next()
        let first = await pending
        let second = await pending
        count * 100 + first * 10 + second
    )");
    EXPECT_EQ(v.as_int(), 111);
}

TEST(Eval, AsyncRefMutCallIsLazyUntilAwait)
{
    auto v = eval_ok(R"(
        let bump = func (.x ref mut Int) -> async Int { x = x + 1; x }
        let n : mut Int = 1
        let pending = bump(ref n)
        n
    )");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, AsyncRefMutCallUsesInlineRunPolicyAtAwait)
{
    EvalHarness h{R"(
        let bump = func (.x ref mut Int) -> async Int { x = x + 1; x }
        let n : mut Int = 1
        bump(ref n)
    )"};
    Lexer lex{h.sm, h.diag};
    Parser p{lex, h.diag};
    auto prog = p.parse_program();
    auto r = h.evaluator.eval_program(std::move(prog));
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->kind(), ValueKind::Async);

    auto forced = h.evaluator.force_async(*r, SourceSpan{});
    ASSERT_TRUE(forced.has_value());
    EXPECT_EQ(forced->as_int(), 2);
    EXPECT_EQ(r->as_async().run_policy, AsyncRunPolicy::InlineOnly);
    auto n = h.evaluator.global_env()->lookup("n");
    ASSERT_TRUE(n.has_value());
    EXPECT_EQ(n->as_int(), 2);
}

TEST(Eval, AwaitAsyncRefMutCallWritesBackOnce)
{
    auto v = eval_ok(R"(
        let bump = func (.x ref mut Int) -> async Int { x = x + 1; x }
        let n : mut Int = 1
        let pending = bump(ref n)
        let first = await pending
        let second = await pending
        n * 100 + first * 10 + second
    )");
    EXPECT_EQ(v.as_int(), 222);
}

TEST(Eval, AsyncThrowableFunctionIsLazyUntilAwait)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fail = func () -> async Int?IOError { count = count + 1; throw IOError }
        let pending = fail()
        count
    )");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, AwaitAsyncThrowableFunctionCachesError)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fail = func () -> async Int?IOError { count = count + 1; throw IOError }
        let pending = fail()
        let first = try? await pending
        let second = try? await pending
        count
    )");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, CatchHandlesAwaitAsyncThrowableError)
{
    auto v = eval_ok(R"(
        let fail = func () -> async Int?IOError { throw IOError }
        await fail() catch IOError e { 7 }
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, PlainTryPropagatesAwaitAsyncThrowableThroughAsyncReturn)
{
    auto v = eval_ok(R"(
        let fail = func () -> async Int?IOError { throw IOError }
        let run = func () -> async Int?IOError { try await fail() }
        try? await run()
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, PlainTryPropagatesSyncThrowableThroughAsyncReturn)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?IOError { throw IOError }
        let run = func () -> async Int?IOError { try fail() }
        try? await run()
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, TryOptionalHandlesAsyncThrowableWithoutExplicitAwait)
{
    auto v = eval_ok(R"(
        let fail = func () -> async Int?IOError { throw IOError }
        let run = func () -> async Int? { try? fail() }
        await run()
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, CatchHandlesAsyncThrowableWithoutExplicitAwait)
{
    auto v = eval_ok(R"(
        let fail = func () -> async Int?IOError { throw IOError }
        let run = func () -> async Int { fail() catch IOError e { 7 } }
        await run()
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, CatchAsyncThrowablePreservesUnhandledErrorForAwait)
{
    auto v = eval_ok(R"(
        let fail = func () -> async Int?IOError { throw IOError }
        let pending = fail() catch ParseError e { 7 }
        try? await pending
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, CatchHandlesCachedAwaitAsyncThrowableError)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fail = func () -> async Int?IOError { count = count + 1; throw IOError }
        let pending = fail()
        let first = await pending catch IOError e { 10 }
        let second = await pending catch IOError e { 20 }
        count * 100 + first + second
    )");
    EXPECT_EQ(v.as_int(), 130);
}

TEST(Eval, AwaitPackForcesLazyAsyncCalls)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let next = func () -> async Int { count = count + 1; count }
        let values = await (next(), next(), next())
        count * 100 + at(values, 0) * 10 + at(values, 2)
    )");
    EXPECT_EQ(v.as_int(), 313);
}

TEST(Eval, AwaitNonAsyncRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("await 1"), "await operand is not async");
}

TEST(Eval, AwaitAsyncFieldAccess)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async (.name String) { (.name "Ada") }
        let pending = fetch()
        await pending.name
    )");
    EXPECT_EQ(v.as_string(), "Ada");
}

TEST(Eval, AwaitAsyncOptionalChainFieldAccess)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async (.name String)? { (.name "Ada") }
        let pending = fetch()
        await pending?.name
    )");
    EXPECT_EQ(v.as_string(), "Ada");
}

TEST(Eval, AwaitAsyncOptionalChainNilFieldAccess)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async (.name String)? { nil }
        let pending = fetch()
        await pending?.name
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, AwaitAsyncMethodCall)
{
    auto v = eval_ok(R"(
        extend Int { double(.self Int) -> Int { self * 2 } }
        let fetch = func () -> async Int { 21 }
        let pending = fetch()
        await pending.double()
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AwaitAsyncFunctionArgument)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 41 }
        let inc = func (.x Int) -> Int { x + 1 }
        await inc(fetch())
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AsyncFunctionArgumentCachesPending)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fetch = func () -> async Int { count = count + 1; 41 }
        let inc = func (.x Int) -> Int { x + 1 }
        let pending = fetch()
        let first = await inc(pending)
        let second = await inc(pending)
        count * 100 + first + second
    )");
    EXPECT_EQ(v.as_int(), 184);
}

TEST(Eval, AsyncFunctionArgumentForcesEvenWhenUnused)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fetch = func () -> async Int { count = count + 1; 41 }
        let ignore = func (.x Int) -> Int { 7 }
        let pending = fetch()
        let result = await ignore(pending)
        count * 10 + result
    )");
    EXPECT_EQ(v.as_int(), 17);
}

TEST(Eval, AwaitAsyncMethodArgument)
{
    auto v = eval_ok(R"(
        extend Int { add(.self Int, .other Int) -> Int { self + other } }
        let fetch = func () -> async Int { 41 }
        await 1.add(fetch())
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AsyncMethodArgumentCachesPending)
{
    auto v = eval_ok(R"(
        extend Int { add(.self Int, .other Int) -> Int { self + other } }
        let count : mut Int = 0
        let fetch = func () -> async Int { count = count + 1; 41 }
        let pending = fetch()
        let first = await 1.add(pending)
        let second = await 1.add(pending)
        count * 100 + first + second
    )");
    EXPECT_EQ(v.as_int(), 184);
}

TEST(Eval, AsyncMethodArgumentForcesEvenWhenUnused)
{
    auto v = eval_ok(R"(
        extend Int { ignore(.self Int, .other Int) -> Int { self + 6 } }
        let count : mut Int = 0
        let fetch = func () -> async Int { count = count + 1; 41 }
        let result = await 1.ignore(fetch())
        count * 10 + result
    )");
    EXPECT_EQ(v.as_int(), 17);
}

TEST(Eval, AwaitAsyncOptionalMethodCallNilSkipsArguments)
{
    auto v = eval_ok(R"(
        extend Int { add(.self Int, .other Int) -> Int { self + other } }
        let fetch = func () -> async Int? { nil }
        let fail = func () -> Int?IOError { throw IOError }
        let pending = fetch()
        await pending?.add(try! fail())
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, AwaitAsyncArithmetic)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 21 }
        let pending = fetch()
        await (pending + 1)
    )");
    EXPECT_EQ(v.as_int(), 22);
}

TEST(Eval, AsyncArithmeticCachesSharedPendingOperand)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let next = func () -> async Int { count = count + 1; count }
        let pending = next()
        let value = await (pending + pending)
        count * 10 + value
    )");
    EXPECT_EQ(v.as_int(), 12);
}

TEST(Eval, AwaitAsyncLogicalAndShortCircuitsFalse)
{
    auto v = eval_ok(R"(
        let flag = func () -> async Bool { false }
        let fail = func () -> Int?IOError { throw IOError }
        let pending = flag()
        await (pending and try! fail())
    )");
    EXPECT_FALSE(v.as_bool());
}

TEST(Eval, AwaitAsyncLogicalOrShortCircuitsTrue)
{
    auto v = eval_ok(R"(
        let flag = func () -> async Bool { true }
        let fail = func () -> Int?IOError { throw IOError }
        let pending = flag()
        await (pending or try! fail())
    )");
    EXPECT_TRUE(v.as_bool());
}

TEST(Eval, AwaitAsyncLogicalCachesLeftOperand)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let flag = func () -> async Bool { count = count + 1; true }
        let pending = flag()
        let first = await (pending and true)
        let second = await (pending or false)
        count
    )");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, AwaitAsyncLogicalForcesRightOperandWhenNeeded)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let flag = func () -> async Bool { count = count + 1; true }
        let pending = flag()
        let first = await (true and pending)
        let second = await (false or pending)
        count
    )");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, AwaitAsyncLogicalSkipsRightOperandWhenShortCircuited)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let flag = func () -> async Bool { count = count + 1; true }
        let pending = flag()
        let first = false and pending
        let second = true or pending
        count
    )");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, AwaitAsyncComparison)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 21 }
        let pending = fetch()
        await (pending > 1)
    )");
    EXPECT_TRUE(v.as_bool());
}

TEST(Eval, AwaitAsyncUnaryNegation)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 21 }
        let pending = fetch()
        await -pending
    )");
    EXPECT_EQ(v.as_int(), -21);
}

TEST(Eval, AwaitAsyncUnaryNot)
{
    auto v = eval_ok(R"(
        let flag = func () -> async Bool { true }
        let pending = flag()
        await not pending
    )");
    EXPECT_FALSE(v.as_bool());
}

TEST(Eval, AwaitAsyncIsExpr)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 21 }
        let pending = fetch()
        await (pending is Int)
    )");
    EXPECT_TRUE(v.as_bool());
}

TEST(Eval, AwaitAsyncIfCondition)
{
    auto v = eval_ok(R"(
        let flag = func () -> async Bool { true }
        await (if flag() { 21 } else { 0 })
    )");
    EXPECT_EQ(v.as_int(), 21);
}

TEST(Eval, AwaitAsyncMatchSubject)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 21 }
        let pending = fetch()
        await (match pending { case Int i -> i + 1; case _ -> 0 })
    )");
    EXPECT_EQ(v.as_int(), 22);
}

TEST(Eval, AwaitPackOfAsyncValuesJoins)
{
    auto v = eval_ok(R"(
        let f = func (.n Int) -> async Int { n + 1 }
        let xs = (f(1), f(2), f(3))
        await xs
    )");
    ASSERT_EQ(v.kind(), ValueKind::List);
    ASSERT_EQ(v.as_list().size(), 3u);
    EXPECT_EQ(v.as_list()[0].as_int(), 2);
    EXPECT_EQ(v.as_list()[1].as_int(), 3);
    EXPECT_EQ(v.as_list()[2].as_int(), 4);
}

TEST(Eval, AwaitPackRequiresAsyncElements)
{
    EXPECT_EQ(eval_runtime_error("await (1, 2)"), "await pack element is not async");
}

TEST(Eval, TryOptionalConvertsThrowToNil)
{
    auto v = eval_ok("let fail = func () -> Int?IOError { throw IOError }; try? fail()");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, TryOptionalUnwrapsSuccessfulThrowable)
{
    auto v = eval_ok("let read = func () -> Int?IOError { 7 }; try? read()");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, TryForceUnwrapsSuccessfulThrowable)
{
    auto v = eval_ok("let read = func () -> Int?IOError { 7 }; try! read()");
    EXPECT_EQ(v.kind(), ValueKind::Int);
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, TryForceRuntimeErrorOnThrow)
{
    EXPECT_EQ(
        eval_runtime_error("let fail = func () -> Int?IOError { throw IOError }; try! fail()"),
        "try! failed: <error IOError: nil>");
}

TEST(Eval, TypedCatchMatchesErrorType)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?IOError { throw IOError }
        fail() catch IOError e { 7 }
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, TypedCatchNonMatchRethrows)
{
    EXPECT_TRUE(eval_throws(R"(
        let fail = func () -> Int?IOError { throw IOError }
        fail() catch ParseError e { 0 }
    )"));
}

TEST(Eval, CatchDefaultHandlesThrow)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?IOError { throw IOError }
        fail() catch { 7 }
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, CatchDefaultPassesThroughSuccess)
{
    auto v = eval_ok(R"(
        let read = func () -> Int?IOError { 3 }
        read() catch { try! (func () -> Int?IOError { throw IOError })() }
    )");
    EXPECT_EQ(v.as_int(), 3);
}

TEST(Eval, TypedCatchWithoutBindingHandlesMatchingError)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?IOError { throw IOError }
        fail() catch IOError { 8 }
    )");
    EXPECT_EQ(v.as_int(), 8);
}

TEST(Eval, TypedCatchUnionPatternHandlesMatchingError)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?(IOError | ParseError) { throw ParseError }
        fail() catch (IOError | ParseError) { 8 }
    )");
    EXPECT_EQ(v.as_int(), 8);
}

TEST(Eval, CatchArmsMatchInOrder)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?ParseError { throw ParseError }
        fail() catch IOError { 1 } catch ParseError { 2 } catch { 3 }
    )");
    EXPECT_EQ(v.as_int(), 2);
}

TEST(Eval, CatchAllHandlerBindingReceivesErrorValue)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?String { throw "oops" }
        fail() catch { e -> e }
    )");
    EXPECT_EQ(v.as_string(), "oops");
}

TEST(Eval, CatchAllHandlerBindingCanUseBlockBody)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?String { throw "oops" }
        fail() catch { e -> e; let msg = e; msg }
    )");
    EXPECT_EQ(v.as_string(), "oops");
}

TEST(Eval, PlainTryPropagatesToOuterCatch)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?IOError { throw IOError }
        let run = func () -> Int?IOError { try fail() }
        run() catch IOError e { 9 }
    )");
    EXPECT_EQ(v.as_int(), 9);
}

// ── Pipe ──────────────────────────────────────────────────────────────────────
TEST(Eval, PipeSimple)
{
    auto v = eval_ok(R"(
        let double = { $0 * 2 }
        21 |> double
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AwaitAsyncPipeIdent)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 41 }
        let inc = func (.x Int) -> Int { x + 1 }
        await (fetch() |> inc)
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AwaitAsyncPipePlaceholderCall)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int { 41 }
        let add = func (.a Int, .b Int) -> Int { a + b }
        await (fetch() |> add(1, _))
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AsyncPipeCachesLeftOperand)
{
    auto v = eval_ok(R"(
        let count : mut Int = 0
        let fetch = func () -> async Int { count = count + 1; 41 }
        let inc = func (.x Int) -> Int { x + 1 }
        let pending = fetch()
        let first = await (pending |> inc)
        let second = await (pending |> inc)
        count * 100 + first + second
    )");
    EXPECT_EQ(v.as_int(), 184);
}

// ── Null coalescing ───────────────────────────────────────────────────────────
TEST(Eval, NullCoalNil)
{
    auto v = eval_ok("nil ?? 42");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, NullCoalNilUsesFallbackValue)
{
    auto v = eval_ok("let x : String? = nil; x ?? \"fallback\"");
    EXPECT_EQ(v.as_string(), "fallback");
}

TEST(Eval, NullCoalNonNil)
{
    auto v = eval_ok("10 ?? 42");
    EXPECT_EQ(v.as_int(), 10);
}

TEST(Eval, NullCoalNonNilSkipsFallback)
{
    auto v = eval_ok("let x : Int? = 10; x ?? try! (func () -> Int?IOError { throw IOError })()");
    EXPECT_EQ(v.as_int(), 10);
}

TEST(Eval, AwaitAsyncNullCoalNilUsesFallback)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int? { nil }
        let pending = fetch()
        await (pending ?? 42)
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, AwaitAsyncNullCoalNonNilSkipsFallback)
{
    auto v = eval_ok(R"(
        let fetch = func () -> async Int? { 10 }
        let fail = func () -> Int?IOError { throw IOError }
        let pending = fetch()
        await (pending ?? try! fail())
    )");
    EXPECT_EQ(v.as_int(), 10);
}

TEST(Eval, OptionalChainNilReturnsNil)
{
    auto v = eval_ok("let user : (.name String)? = nil; user?.name");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, OptionalChainNonNilReturnsField)
{
    auto v = eval_ok("let user : (.name String)? = (.name \"Ada\"); user?.name");
    EXPECT_EQ(v.as_string(), "Ada");
}

TEST(Eval, OptionalChainMethodCallNilReturnsNil)
{
    auto v = eval_ok(R"(
        extend Int { double(.self Int) -> Int { self * 2 } }
        let x : Int? = nil
        x?.double()
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, OptionalChainMethodCallNonNilDispatches)
{
    auto v = eval_ok(R"(
        extend Int { double(.self Int) -> Int { self * 2 } }
        let x : Int? = 21
        x?.double()
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, OptionalChainMethodCallNilSkipsArguments)
{
    auto v = eval_ok(R"(
        extend Int { add(.self Int, .other Int) -> Int { self + other } }
        let fail = func () -> Int?IOError { throw IOError }
        let x : Int? = nil
        x?.add(try! fail())
    )");
    EXPECT_TRUE(v.is_nil());
}

TEST(Eval, GuardLetBindsNonNilOptional)
{
    auto v = eval_ok("let f = func () -> Int { let maybe : Int? = 7; guard let x = maybe else { "
                     "return 0 }; x }; f()");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, GuardLetRunsElseForNil)
{
    auto v = eval_ok("let f = func () -> Int { let maybe : Int? = nil; guard let x = maybe else { "
                     "return 0 }; x }; f()");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, GuardElseFallthroughRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("guard false else { 0 }"), "guard else block must exit");
}

TEST(Eval, GuardElseThrowPropagates)
{
    EXPECT_TRUE(eval_throws("guard false else { throw IOError }"));
}

TEST(Eval, GuardLetElseFallthroughRuntimeError)
{
    EXPECT_EQ(eval_runtime_error("let maybe : Int? = nil; guard let x = maybe else { 0 }; x"),
              "guard else block must exit");
}

TEST(Eval, AsyncGuardConditionPasses)
{
    auto v = eval_ok(R"(
        let flag = func () -> async Bool { true }
        let f = func () -> Int { guard flag() else { return 0 }; 1 }
        f()
    )");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, AsyncGuardConditionRunsElse)
{
    auto v = eval_ok(R"(
        let flag = func () -> async Bool { false }
        let f = func () -> Int { guard flag() else { return 0 }; 1 }
        f()
    )");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, AsyncGuardLetBindsNonNilOptional)
{
    auto v = eval_ok(R"(
        let maybe = func () -> async Int? { 7 }
        let f = func () -> Int { guard let x = maybe() else { return 0 }; x }
        f()
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, AsyncGuardLetRunsElseForNil)
{
    auto v = eval_ok(R"(
        let maybe = func () -> async Int? { nil }
        let f = func () -> Int { guard let x = maybe() else { return 0 }; x }
        f()
    )");
    EXPECT_EQ(v.as_int(), 0);
}

TEST(Eval, ReturnSkipsLaterRuntimeFailure)
{
    auto v = eval_ok(R"(
        let fail = func () -> Int?IOError { throw IOError }
        let f = func () -> Int { return 1; try! fail() }
        f()
    )");
    EXPECT_EQ(v.as_int(), 1);
}

TEST(Eval, ThrowSkipsLaterRuntimeFailure)
{
    EXPECT_TRUE(eval_throws(R"(
        let fail = func () -> Int?IOError { throw IOError }
        let f = func () -> Int?IOError { throw IOError; try! fail() }
        f()
    )"));
}

// ── String interpolation ──────────────────────────────────────────────────────
TEST(Eval, StringInterp)
{
    auto v = eval_ok("let x = 5; \"x is {x}\"");
    EXPECT_EQ(v.as_string(), "x is 5");
}

// ── Builtins ──────────────────────────────────────────────────────────────────
TEST(Eval, Builtin_sqrt)
{
    auto v = eval_ok("sqrt(9.0)");
    EXPECT_DOUBLE_EQ(v.as_float(), 3.0);
}

TEST(Eval, Builtin_count)
{
    auto v = eval_ok("count((1, 2, 3, 4))");
    EXPECT_EQ(v.as_int(), 4);
}

TEST(Eval, Builtin_map)
{
    auto v = eval_ok("map((1, 2, 3), { $0 * 2 })");
    EXPECT_EQ(v.kind(), ValueKind::List);
    EXPECT_EQ(v.as_list().size(), 3u);
    EXPECT_EQ(v.as_list()[0].as_int(), 2);
    EXPECT_EQ(v.as_list()[2].as_int(), 6);
}

TEST(Eval, Builtin_filter)
{
    auto v = eval_ok("filter((1, 2, 3, 4), { $0 > 2 })");
    EXPECT_EQ(v.as_list().size(), 2u);
}

TEST(Eval, Builtin_reduce)
{
    auto v = eval_ok("reduce((1, 2, 3, 4), 0, { acc, x -> acc + x })");
    EXPECT_EQ(v.as_int(), 10);
}

TEST(Eval, Builtin_toString)
{
    auto v = eval_ok("toString(42)");
    EXPECT_EQ(v.as_string(), "42");
}

TEST(Eval, Builtin_toInt)
{
    auto v = eval_ok("toInt(\"123\")");
    EXPECT_EQ(v.as_int(), 123);
}

TEST(Eval, PathPhase1)
{
    const char* old_home = std::getenv("HOME");
    std::optional<std::string> old_home_value;
    if (old_home)
    {
        old_home_value = old_home;
    }
    setenv("HOME", "/tmp/elysia_phase1_home", 1);

    auto home_path = eval_ok("'~' / 'Documents' / \"Project\"");
    EXPECT_EQ(home_path.kind(), ValueKind::Path);
    EXPECT_EQ(home_path.as_string(), "/tmp/elysia_phase1_home/Documents/Project");

    auto relative = eval_ok("'.' / 'src'");
    EXPECT_EQ(relative.as_string(), "./src");

    auto string_lhs = eval_ok("\"root\" / 'child'");
    EXPECT_EQ(string_lhs.kind(), ValueKind::Path);
    EXPECT_EQ(string_lhs.as_string(), "root/child");

    if (old_home_value)
    {
        setenv("HOME", old_home_value->c_str(), 1);
    }
    else
    {
        unsetenv("HOME");
    }
}

TEST(Eval, EnvPhase1)
{
    const char* name = "ELYSIA_PHASE1_ENV";
    unsetenv(name);
    EXPECT_TRUE(eval_ok("$ELYSIA_PHASE1_ENV").is_nil());
    EXPECT_TRUE(eval_ok("env(\"ELYSIA_PHASE1_ENV\")").is_nil());
    EXPECT_EQ(eval_ok("envOr(\"ELYSIA_PHASE1_ENV\", \"fallback\")").as_string(), "fallback");

    setenv(name, "present", 1);
    EXPECT_EQ(eval_ok("$ELYSIA_PHASE1_ENV").as_string(), "present");
    EXPECT_EQ(eval_ok("env(\"ELYSIA_PHASE1_ENV\")").as_string(), "present");
    EXPECT_EQ(eval_ok("envOr(\"ELYSIA_PHASE1_ENV\", \"fallback\")").as_string(), "present");
    unsetenv(name);
}

TEST(Eval, ProcessResultAndIOErrorPhase2)
{
    auto code = eval_ok("let r = processResult(\"out\", \"err\", 3); r.code");
    EXPECT_EQ(code.as_int(), 3);

    auto stdout_text = eval_ok("let r = processResult(\"out\", \"err\", 3); r.stdout");
    EXPECT_EQ(stdout_text.as_string(), "out");

    auto message = eval_ok("let e = ioError(\"missing\", 2, 'file'); e.message");
    EXPECT_EQ(message.as_string(), "missing");

    auto path = eval_ok("let e = ioError(\"missing\", 2, 'file'); e.path");
    EXPECT_EQ(path.kind(), ValueKind::Path);
    EXPECT_EQ(path.as_string(), "file");
}

TEST(Eval, NativeIOErrorThrowPhase2)
{
    auto message = eval_ok("failIO(\"disk missing\") catch IOError e { e.message }");
    EXPECT_EQ(message.as_string(), "disk missing");

    auto optional = eval_ok("try? failIO(\"disk missing\")");
    EXPECT_TRUE(optional.is_nil());

    auto matched = eval_ok(R"(
        match failIO("disk missing") {
            case Nil n -> "ok"
            case IOError e -> e.message
        }
    )");
    EXPECT_EQ(matched.as_string(), "disk missing");
}

TEST(Eval, FilesystemQueriesPhase3)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_phase3_fs_queries";
    fs::remove_all(root);
    fs::create_directories(root / "dir");
    {
        std::ofstream out{root / "file.txt"};
        out << "contents";
    }

    auto path_literal = [](const fs::path& path) { return "'" + path.string() + "'"; };

    auto current = eval_ok("try! pwd()");
    EXPECT_EQ(current.kind(), ValueKind::Path);
    EXPECT_FALSE(current.as_string().empty());

    EXPECT_TRUE(eval_ok("exists(" + path_literal(root) + ")").as_bool());
    EXPECT_TRUE(eval_ok("isDir(" + path_literal(root / "dir") + ")").as_bool());
    EXPECT_TRUE(eval_ok("isFile(" + path_literal(root / "file.txt") + ")").as_bool());
    EXPECT_FALSE(eval_ok("exists(" + path_literal(root / "missing") + ")").as_bool());
    EXPECT_FALSE(eval_ok("isFile(" + path_literal(root / "dir") + ")").as_bool());
    EXPECT_FALSE(eval_ok("isDir(" + path_literal(root / "file.txt") + ")").as_bool());

    fs::remove_all(root);
}

TEST(Eval, FilesystemEffectsPhase4)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_phase4_fs_effects";
    fs::remove_all(root);
    fs::create_directories(root / "input");
    {
        std::ofstream out{root / "input" / "a.txt"};
        out << "alpha";
    }
    {
        std::ofstream out{root / "input" / "b.txt"};
        out << "beta";
    }

    auto path_literal = [](const fs::path& path) { return "'" + path.string() + "'"; };

    auto listed = eval_ok("try! ls(" + path_literal(root / "input") + ")");
    ASSERT_EQ(listed.kind(), ValueKind::List);
    ASSERT_EQ(listed.as_list().size(), 2u);
    EXPECT_EQ(listed.as_list()[0].as_string(), (root / "input" / "a.txt").string());
    EXPECT_EQ(listed.as_list()[1].as_string(), (root / "input" / "b.txt").string());

    auto contents = eval_ok("try! cat(" + path_literal(root / "input" / "a.txt") + ", " +
                            path_literal(root / "input" / "b.txt") + ")");
    EXPECT_EQ(contents.kind(), ValueKind::String);
    EXPECT_EQ(contents.as_string(), "alphabeta");

    auto made = eval_ok("try! mkdir(" + path_literal(root / "created" / "nested") + ", true)");
    EXPECT_EQ(made.kind(), ValueKind::Path);
    EXPECT_TRUE(fs::is_directory(root / "created" / "nested"));

    auto missing_message =
        eval_ok("cat((" + path_literal(root / "missing.txt") + ")) catch IOError e { e.path }");
    EXPECT_EQ(missing_message.kind(), ValueKind::Path);
    EXPECT_EQ(missing_message.as_string(), (root / "missing.txt").string());

    std::error_code error;
    auto original = fs::current_path(error);
    ASSERT_FALSE(error);
    struct CurrentPathGuard
    {
        fs::path path;
        ~CurrentPathGuard()
        {
            std::error_code restore_error;
            fs::current_path(path, restore_error);
        }
    } guard{original};

    auto previous = eval_ok("try! cd(" + path_literal(root / "input") + ")");
    EXPECT_EQ(previous.kind(), ValueKind::Path);
    EXPECT_EQ(previous.as_string(), original.string());
    EXPECT_EQ(fs::weakly_canonical(fs::current_path()), fs::weakly_canonical(root / "input"));

    fs::current_path(original, error);
    ASSERT_FALSE(error);
    fs::remove_all(root);
}

TEST(Eval, ProcessExecutionPhase5)
{
    auto stdout_text = eval_ok("let r = try! run(\"printf phase5\"); r.stdout");
    EXPECT_EQ(stdout_text.kind(), ValueKind::String);
    EXPECT_EQ(stdout_text.as_string(), "phase5");

    auto stderr_text = eval_ok("let r = try! run(\"printf err >&2; exit 7\"); r.stderr");
    EXPECT_EQ(stderr_text.kind(), ValueKind::String);
    EXPECT_EQ(stderr_text.as_string(), "err");

    auto code = eval_ok("let r = try! run(\"printf err >&2; exit 7\"); r.code");
    EXPECT_EQ(code.kind(), ValueKind::Int);
    EXPECT_EQ(code.as_int(), 7);

    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "elysia_phase5_process";
    fs::remove_all(root);
    fs::create_directories(root);
    {
        std::ofstream out{root / "input.txt"};
        out << "alpha\n";
        out << "beta\n";
        out << "alphabet\n";
    }

    auto path_literal = [](const fs::path& path) { return "'" + path.string() + "'"; };

    auto lines = eval_ok("try! grep(\"alpha\", " + path_literal(root / "input.txt") + ")");
    ASSERT_EQ(lines.kind(), ValueKind::List);
    ASSERT_EQ(lines.as_list().size(), 2u);
    EXPECT_EQ(lines.as_list()[0].as_string(), "alpha");
    EXPECT_EQ(lines.as_list()[1].as_string(), "alphabet");

    auto missing_path = eval_ok("grep(\"alpha\", " + path_literal(root / "missing.txt") +
                                ") catch IOError e { e.path }");
    EXPECT_EQ(missing_path.kind(), ValueKind::Path);
    EXPECT_EQ(missing_path.as_string(), (root / "missing.txt").string());

    fs::remove_all(root);
}

TEST(Eval, QueryPipelineHelpersPhase6)
{
    auto flat = eval_ok("flatMap((1, 2), { x -> (x, x + 10) })");
    ASSERT_EQ(flat.kind(), ValueKind::List);
    ASSERT_EQ(flat.as_list().size(), 4u);
    EXPECT_EQ(flat.as_list()[0].as_int(), 1);
    EXPECT_EQ(flat.as_list()[1].as_int(), 11);
    EXPECT_EQ(flat.as_list()[2].as_int(), 2);
    EXPECT_EQ(flat.as_list()[3].as_int(), 12);

    auto sorted = eval_ok("sort((3, 1, 2), { a, b -> a < b })");
    ASSERT_EQ(sorted.kind(), ValueKind::List);
    ASSERT_EQ(sorted.as_list().size(), 3u);
    EXPECT_EQ(sorted.as_list()[0].as_int(), 1);
    EXPECT_EQ(sorted.as_list()[1].as_int(), 2);
    EXPECT_EQ(sorted.as_list()[2].as_int(), 3);

    auto default_sorted = eval_ok("sort((\"b\", \"a\", \"c\"))");
    ASSERT_EQ(default_sorted.kind(), ValueKind::List);
    ASSERT_EQ(default_sorted.as_list().size(), 3u);
    EXPECT_EQ(default_sorted.as_list()[0].as_string(), "a");
    EXPECT_EQ(default_sorted.as_list()[2].as_string(), "c");

    auto key_sorted = eval_ok("sortBy(((.name \"Bob\"), (.name \"Amy\")), { x -> x.name })");
    ASSERT_EQ(key_sorted.kind(), ValueKind::List);
    ASSERT_EQ(key_sorted.as_list().size(), 2u);
    EXPECT_EQ(key_sorted.as_list()[0].as_named_tuple().at("name").as_string(), "Amy");

    auto groups = eval_ok("groupBy((1, 2, 3, 4), { x -> x < 3 })");
    ASSERT_EQ(groups.kind(), ValueKind::List);
    ASSERT_EQ(groups.as_list().size(), 2u);
    EXPECT_TRUE(eval_ok("let gs = groupBy((1, 2, 3, 4), { x -> x < 3 }); at(gs, 0).key").as_bool());
    EXPECT_EQ(
        eval_ok("let gs = groupBy((1, 2, 3, 4), { x -> x < 3 }); count(at(gs, 0).values)").as_int(),
        2);
    EXPECT_FALSE(
        eval_ok("let gs = groupBy((1, 2, 3, 4), { x -> x < 3 }); at(gs, 1).key").as_bool());
    EXPECT_EQ(
        eval_ok("let gs = groupBy((1, 2, 3, 4), { x -> x < 3 }); count(at(gs, 1).values)").as_int(),
        2);

    auto zipped = eval_ok("zip((1, 2, 3), (\"a\", \"b\"))");
    ASSERT_EQ(zipped.kind(), ValueKind::List);
    ASSERT_EQ(zipped.as_list().size(), 2u);
    EXPECT_EQ(zipped.as_list()[0].as_list()[0].as_int(), 1);
    EXPECT_EQ(zipped.as_list()[0].as_list()[1].as_string(), "a");
    EXPECT_EQ(zipped.as_list()[1].as_list()[0].as_int(), 2);
    EXPECT_EQ(zipped.as_list()[1].as_list()[1].as_string(), "b");

    auto taken = eval_ok("take((1, 2, 3, 4), 2)");
    ASSERT_EQ(taken.kind(), ValueKind::List);
    ASSERT_EQ(taken.as_list().size(), 2u);
    EXPECT_EQ(taken.as_list()[0].as_int(), 1);
    EXPECT_EQ(taken.as_list()[1].as_int(), 2);

    auto dropped = eval_ok("drop((1, 2, 3, 4), 2)");
    ASSERT_EQ(dropped.kind(), ValueKind::List);
    ASSERT_EQ(dropped.as_list().size(), 2u);
    EXPECT_EQ(dropped.as_list()[0].as_int(), 3);
    EXPECT_EQ(dropped.as_list()[1].as_int(), 4);

    auto side_effect = eval_ok(R"(
        let total : mut Int = 0
        forEach((1, 2, 3), { x -> total = total + x })
        total
    )");
    EXPECT_EQ(side_effect.kind(), ValueKind::Int);
    EXPECT_EQ(side_effect.as_int(), 6);
}

TEST(Eval, StandardLibraryModulesPhase7)
{
    {
        EvalHarness h{"import Core as Core; Core.toString(42)"};
        ModuleRegistry registry;
        h.evaluator.set_module_registry(&registry);
        auto result = h.run();
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(result->as_string(), "42");
    }
    {
        EvalHarness h{"import OS as OS; let p = try! OS.pwd(); isDir(p)"};
        ModuleRegistry registry;
        h.evaluator.set_module_registry(&registry);
        auto result = h.run();
        ASSERT_TRUE(result.has_value());
        EXPECT_TRUE(result->as_bool());
    }
    {
        EvalHarness h{
            "import OS.Shell as Shell; let r = try! Shell.run(\"printf module\"); r.stdout"};
        ModuleRegistry registry;
        h.evaluator.set_module_registry(&registry);
        auto result = h.run();
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(result->as_string(), "module");
    }
    {
        EvalHarness h{
            "import Collections.Query as Query; let xs = Query.drop((1, 2, 3), 1); at(xs, 0)"};
        ModuleRegistry registry;
        h.evaluator.set_module_registry(&registry);
        auto result = h.run();
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(result->as_int(), 2);
    }
    {
        EvalHarness h{
            "import Collections.Query as Query; let xs = Query.take((1, 2, 3), 2); count(xs)"};
        ModuleRegistry registry;
        h.evaluator.set_module_registry(&registry);
        auto result = h.run();
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(result->as_int(), 2);
    }
}

TEST(Eval, NativeResultRuntimeError)
{
    SourceManager sm{""};
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    ClosureVal cv;
    cv.native = [](std::vector<Value>)
    {
        return std::make_unique<NativeCallResult>(NativeCallResult::runtime_error("native failed"));
    };
    Value fn = Value::from_closure(std::move(cv));

    auto result = evaluator.invoke(fn.as_closure(), {});
    ASSERT_FALSE(result.has_value());
    ASSERT_TRUE(std::holds_alternative<RuntimeError>(result.error()));
    EXPECT_EQ(std::get<RuntimeError>(result.error()).message, "native failed");
}

TEST(Eval, NativeResultThrow)
{
    SourceManager sm{""};
    DiagnosticEngine diag;
    Evaluator evaluator{diag};
    ClosureVal cv;
    cv.native = [](std::vector<Value>)
    {
        return std::make_unique<NativeCallResult>(
            NativeCallResult::throw_value(Value::from_string("boom")));
    };
    Value fn = Value::from_closure(std::move(cv));

    auto result = evaluator.invoke(fn.as_closure(), {});
    ASSERT_FALSE(result.has_value());
    ASSERT_TRUE(std::holds_alternative<ThrowSignal>(result.error()));
    EXPECT_EQ(std::get<ThrowSignal>(result.error()).error.as_string(), "boom");
}

// ── Method dispatch (extend) ──────────────────────────────────────────────────
TEST(Eval, ExtendMethod_Self)
{
    auto v = eval_ok(R"(
        extend Int { double(.self Int) -> Int { self * 2 } }
        let x = 21
        x.double()
    )");
    EXPECT_EQ(v.as_int(), 42);
}

TEST(Eval, ExtendMethod_WithArg)
{
    auto v = eval_ok(R"(
        extend Int { add(.self Int, .other Int) -> Int { self + other } }
        let x = 10
        x.add(5)
    )");
    EXPECT_EQ(v.as_int(), 15);
}

TEST(Eval, ExtendMethod_OnStruct)
{
    auto v = eval_ok(R"(
        let Point = struct (.x Int, .y Int)
        extend Point { sum(.self Point) -> Int { self.x + self.y } }
        let p = Point(.x 3, .y 4)
        p.sum()
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, UFCS_FreeFunction)
{
    auto v = eval_ok(R"(
        let inc = func (.n Int) -> Int { n + 1 }
        let x = 41
        x.inc()
    )");
    EXPECT_EQ(v.as_int(), 42);
}

// ── some Trait — dynamic dispatch (vtable) ────────────────────────────────────
TEST(Eval, Some_DynamicDispatch)
{
    auto v = eval_ok(R"(
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let Cat = struct (.name String)
        extend Cat { speak(.self Cat) -> String { "meow" } }
        let a : some Speaker = Dog(.name "Rex")
        a.speak()
    )");
    EXPECT_EQ(v.as_string(), "woof");
}

TEST(Eval, Some_TraitAliasDynamicDispatch)
{
    auto v = eval_ok(R"(
        trait <forall T> Speaker { speak(.self T) -> String }
        trait Talker = Speaker
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let a : some Talker = Dog(.name "Rex")
        a.speak()
    )");
    EXPECT_EQ(v.as_string(), "woof");
}

TEST(Eval, Some_DispatchSelectsImpl)
{
    auto v = eval_ok(R"(
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let Cat = struct (.name String)
        extend Cat { speak(.self Cat) -> String { "meow" } }
        let b : some Speaker = Cat(.name "Tom")
        b.speak()
    )");
    EXPECT_EQ(v.as_string(), "meow");
}

TEST(Eval, Some_FieldAccessDerefs)
{
    auto v = eval_ok(R"(
        let Dog = struct (.name String)
        let a : some Animal = Dog(.name "Rex")
        a.name
    )");
    EXPECT_EQ(v.as_string(), "Rex");
}

// ── Ownership / ARC (owned, shared, weak) ─────────────────────────────────────
TEST(Eval, Owned_FieldAccess)
{
    auto v = eval_ok(R"(
        let Box = struct (.v Int)
        let b : owned Box = Box(.v 7)
        b.v
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, Shared_MethodDispatch)
{
    auto v = eval_ok(R"(
        let Box = struct (.v Int)
        extend Box { get(.self Box) -> Int { self.v } }
        let b : shared Box = Box(.v 9)
        b.get()
    )");
    EXPECT_EQ(v.as_int(), 9);
}

TEST(Eval, Weak_AliveYieldsValue)
{
    auto v = eval_ok(R"(
        let Box = struct (.v Int)
        let s : shared Box = Box(.v 5)
        let w : weak Box = s
        w.value
    )");
    EXPECT_EQ(v.kind(), ValueKind::StructInstance);
    EXPECT_EQ((*v.as_struct_instance().fields)["v"].as_int(), 5);
}

TEST(Eval, Weak_ReleasedYieldsNil)
{
    auto v = eval_ok(R"(
        let Box = struct (.v Int)
        let makeWeak = func () -> weak Box {
            let s : shared Box = Box(.v 1)
            let w : weak Box = s
            w
        }
        let w = makeWeak()
        w.value
    )");
    EXPECT_EQ(v.kind(), ValueKind::Nil);
}

TEST(Eval, ConstrainedExtend_QueryableDispatch)
{
    auto v = eval_ok(R"(
        trait <forall Q> Queryable { next(.self Q) -> Int }
        let Box = struct (.v Int)
        extend Box { next(.self Box) -> Int { self.v } }
        extend <any Queryable C> C { peek(.self C) -> Int { self.next() } }
        let q : some Queryable = Box(.v 7)
        q.peek()
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, AssociatedTypeTraitDispatch)
{
    auto v = eval_ok(R"(
        trait <forall Q> Queryable {
            associated ElementType = Q
            next(.self Q) -> Int
        }
        let Box = struct (.v Int)
        extend Box { next(.self Box) -> Int { self.v } }
        let q : some Queryable = Box(.v 7)
        q.next()
    )");
    EXPECT_EQ(v.as_int(), 7);
}

TEST(Eval, TraitQualification_DispatchesExplicitTrait)
{
    auto v = eval_ok(R"(
        trait <forall T> Pretty { format(.self T) -> String }
        trait <forall T> Debug { format(.self T) -> String }
        let Box = struct (.v Int)
        extend Box { format(.self Box) -> String { "box" } }
        let b = Box(.v 1)
        Pretty.format(b)
    )");
    EXPECT_EQ(v.as_string(), "box");
}

TEST(Eval, TraitAliasQualification_DispatchesTargetTrait)
{
    auto v = eval_ok(R"(
        trait <forall T> Speaker { speak(.self T) -> String }
        trait Talker = Speaker
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let d = Dog(.name "Rex")
        Talker.speak(d)
    )");
    EXPECT_EQ(v.as_string(), "woof");
}

TEST(Eval, TraitAliasTypePatternMatchesTargetTrait)
{
    auto v = eval_ok(R"(
        trait <forall T> Speaker { speak(.self T) -> String }
        trait Talker = Speaker
        let Dog = struct (.name String)
        extend Dog { speak(.self Dog) -> String { "woof" } }
        let d = Dog(.name "Rex")
        match d { case : Talker -> "yes"; case _ -> "no" }
    )");
    EXPECT_EQ(v.as_string(), "yes");
}

TEST(Eval, TraitQualification_UnqualifiedAmbiguousFails)
{
    EvalHarness h{R"(
        trait <forall T> Pretty { format(.self T) -> String }
        trait <forall T> Debug { format(.self T) -> String }
        let Box = struct (.v Int)
        extend Box { format(.self Box) -> String { "box" } }
        let b = Box(.v 1)
        b.format()
    )"};
    auto r = h.run();
    EXPECT_FALSE(r.has_value());
}
