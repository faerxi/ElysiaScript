# ElysiaScript 系统性优化执行方案

> **供 agent 执行：**逐项使用复选框跟踪。涉及行为变更时必须先写失败测试，再做最小实现。除纯机械拆分外，每个任务应独立提交；不要把相邻重构混入同一提交。

**目标：**在暂不优化运行时间的前提下，优先消除未定义行为、生命周期漏洞和无界内存增长，再改善模块边界、测试门禁和长期可维护性。

**审查基线：**2026-07-13，`main@dbaf5e9`。静态审查覆盖 `Source/`、`Tools/VSCode/`、`Scripts/`、根 CMake/文档；排除 `Build/` 生成物与 `ThirdParty/` 第三方源码。现有 `Build/Mac/StructureCheck/elysc_tests --gtest_brief=1` 结果为 935/935 通过。该结果不能覆盖下述缺陷，因为 `CMakeLists.txt:82-86` 只给 `elysc` 加 sanitizer，没有给 `elysc_tests` 加。

**总体顺序：**
1. P0：先建立可观察的安全门禁。
2. P0：修复整数 UB、模块生命周期、循环导入和进程临时文件问题。
3. P1：引入统一资源预算并收紧运行时所有权。
4. P1：重做 `Value` 的安全载荷与集合复制语义。
5. P2：在行为锁定后拆分大文件、整理构建和编辑器扩展。

---

## 一、审查结论

### 已有良好基础
- AST 默认使用 `std::unique_ptr`，见 `Source/src/lang/ast/node.hpp:20-22`，树所有权清晰。
- 大多数可恢复错误已使用 `std::expected`/诊断对象传播；模块清单解析也会拒绝未知字段。
- `FetchContent` 的 GoogleTest 下载有 SHA-256 固定值，见 `CMakeLists.txt:114-119`。
- 编译警告集合较严格；现有测试数量充足，适合先锁定行为再重构。
- async 任务在 `Evaluator::~Evaluator()` 中进入 shutdown/wait 流程，未采用 detached thread。

### P0：必须先处理

1. **模块运行时存在可证的悬空引用路径。**
   - `register_builtins` 中的高阶 builtin 以 `[&ev]` 捕获 `Evaluator`，例如 `Source/src/lang/eval/builtins.cpp:396-655`。
   - import 时创建栈上 `Evaluator sub_eval`，随后只把 `sub_eval.global_env()` 存入 registry，见 `Source/src/lang/eval/evaluator.cpp:4424-4441`。
   - `sub_eval` 返回后析构，但模块环境及其中 native closure 仍可被调用。这会把已销毁的 evaluator 当作有效对象使用。

2. **整数边界会触发 C++ 有符号整数未定义行为。**
   - `+/-/*`、`INT64_MIN / -1`、`INT64_MIN % -1` 位于 `Source/src/lang/eval/evaluator.cpp:3931-3959`。
   - `-INT64_MIN` 位于 `Source/src/lang/eval/evaluator.cpp:3993-3999`。
   - `std::abs(INT64_MIN)` 位于 `Source/src/lang/eval/builtins.cpp:278-281`。
   - 当前测试没有覆盖这些边界。

3. **`run` 的 stderr 临时文件可预测且输出无界。**
   - 文件名由 PID + 非原子计数器组成，见 `Source/src/lang/eval/builtins.cpp:82-93`。
   - shell 在该路径上执行重定向，见 `Source/src/lang/eval/builtins.cpp:816-835`；这存在并发冲突和符号链接覆盖/截断风险。
   - stdout/stderr 都被完整读入 `std::string`，恶意或失控子进程可耗尽内存。

4. **Evaluator 的 import 没有使用已有 `loading` 状态做循环检测。**
   - `ModuleInfo::loading` 和 `reserve_module` 已存在，但 evaluator import 路径在执行子模块前未 reserve，见 `Source/src/lang/eval/evaluator.cpp:4389-4443`。
   - A→B→A 会递归创建 parser/evaluator，最终导致栈或内存耗尽。

5. **动态 import 绕过完整编译管线，未知模块还会静默成功。**
   - 主文件执行 parse → check → eval，见 `Source/src/driver/runner.cpp:33-52`；但 `Evaluator::eval_import` 对子模块只做 parse → eval，见 `Source/src/lang/eval/evaluator.cpp:4400-4427`。
   - `eval_import` 在模块未找到时返回 `ok(nil)`，见 `Source/src/lang/eval/evaluator.cpp:4468-4471`。这会让类型错误模块、拼写错误和未实现的 `Concurrency` 模块绕过明确诊断。

### P1：高收益结构改进

6. **运行时所有权图容易形成 `shared_ptr` 环。**
   - Environment 强持有 Value；closure/struct type 又强持有 Environment，见 `Source/src/lang/eval/environment.hpp:71-73` 与 `Source/src/lang/eval/value.hpp:114-136`。
   - 用户函数绑定到其捕获环境时形成 `Environment -> Value -> Closure -> Environment`。
   - `_program_keepalive` 保留整棵程序树，同时每个 closure 又通过 `clone_node` 克隆自己的 AST，见 `Source/src/lang/eval/evaluator.cpp:498`、`4344-4370`，闭包多时峰值内存会成倍增加。

7. **`Value` 的类型擦除接口允许类型混淆，集合复制语义不统一。**
   - `_payload` 是 `std::shared_ptr<void>`，访问使用无检查 `static_pointer_cast`，见 `Source/src/lang/eval/value.hpp:458-477`。
   - `as_range()`、`as_closure()` 等错误 kind 会直接解引用错误类型。
   - 普通 Value 拷贝共享可变集合，但 Environment lookup 又对整个值做 `deep_clone()`，见 `Source/src/lang/eval/environment.cpp:92-109`。这既隐藏别名语义，也制造高峰值复制。

8. **没有统一的不受信任输入预算。**
   - SourceManager 一次性读完整文件并复制到字符串，见 `Source/src/diag/source_manager.cpp:56-64`。
   - parser/checker/evaluator 的递归深度、AST 节点数、诊断数、import 数、文件读取和进程输出没有统一上限。
   - `cat`、`grep`、`ls`、range `collect` 可无界扩张集合；`collect` 在 `INT64_MAX` 端点还会发生计数溢出，见 `Source/src/lang/eval/builtins.cpp:465-478`、`910-1014`。
   - `field_index` 使用会抛异常的 `std::stoull`，见 `Source/src/lang/checker/checker.cpp:33`、`Source/src/lang/eval/evaluator.cpp:41`；超长数字字段可越过正常错误通道。
   - `SourceSpan` 的 column/length 只有 16 位，见 `Source/src/diag/span.hpp:10-27`，超长行会截断。

9. **ModuleRegistry 的锁并未形成完整线程安全边界。**
   - `find()`/`reserve_module()` 在解锁后返回内部可变对象裸指针，见 `Source/src/lang/module/module_registry.cpp:198-213`。
   - 调用方随后无锁读取/修改 `loaded/loading/env/exports`；接口声明的 mutex 因此不能保证并发安全。

10. **host-worker async 仍共享同一个 Evaluator。**
   - `select_async_run_policy` 只检查 ref 和 mutable binding，随后 `std::async` 通过 `AsyncExecutorContext` 调回 owner evaluator，见 `Source/src/lang/eval/evaluator.cpp:2080-2161`。
   - worker 与主线程仍可并发访问 evaluator 的诊断、实体表、全局环境和模块状态；现有局部 mutex 不能证明整个 evaluator 线程安全。

### P2：维护性与工程卫生

11. **核心实现文件职责过密。**
   - `checker.cpp` 5627 行、`evaluator.cpp` 4569 行、`parser.cpp` 2533 行。
   - 类型规则、模块加载、async、方法分派、表达式求值和元编程混在少数翻译单元中，增加改动冲突和审查成本。

12. **构建和 CI 与 CONTRIBUTING 的承诺不一致。**
    - `ELYSC_LIB_SOURCES` 被直接编入主程序和测试程序，而不是一个共享 library target，见 `CMakeLists.txt:39-78`、`125-134`。
    - `.gitignore:62-64` 忽略整个 `.github/`，仓库没有可跟踪的 CI workflow。
    - `CONTRIBUTING.md:165-173` 要求格式、clang-tidy、测试和 sanitizer，但当前没有自动门禁。

13. **测试临时目录不具备并行隔离和异常清理。**
    - `test_eval.cpp`、`test_checker.cpp` 使用固定的 `/tmp/elysia_*` 名称并手工 `remove_all`。
    - 并行测试会互相删除目录；断言/异常提前返回会遗留文件。

14. **VS Code 扩展缺少取消、超时和跨平台安全执行抽象。**
    - 每次保存可并发启动新的 compiler，`execFile` 没有 timeout/cancellation，见 `Tools/VSCode/src/extension.ts:101-125`。
    - terminal command 使用自制 `shellQuote`；Windows 的 `\"` 不是可靠的 `cmd.exe` 参数转义，见 `extension.ts:66-99`、`238-243`。
    - `package.json` 没有 test/lint 脚本。

---

## 二、执行规则和验收总线

- [ ] 每个行为修复先增加能在旧实现上稳定失败的测试。
- [ ] 不用“增加 timeout”掩盖生命周期或并发问题。
- [ ] 不在安全修复提交中顺手格式化整份大文件。
- [ ] 所有临时资源必须 RAII 清理；所有 OS handle 必须有唯一所有者。
- [ ] 对外部输入的限制统一放入一个配置类型，不散落 magic number。
- [ ] ASan/UBSan 与 TSan 使用独立 build，禁止把不兼容 sanitizer 混入一个目标。
- [ ] 每个阶段至少运行：

```sh
cmake -S . -B Build/Optimization \
  -DCMAKE_BUILD_TYPE=Debug \
  -DELYSC_BUILD_TESTS=ON \
  -DELYSC_ENABLE_SANITIZERS=ON \
  -DELYSC_WARNINGS_AS_ERRORS=ON
cmake --build Build/Optimization --target elysc_tests
ctest --test-dir Build/Optimization --output-on-failure
```

- [ ] VS Code 相关任务额外运行：

```sh
npm --prefix Tools/VSCode ci
npm --prefix Tools/VSCode run compile
npm --prefix Tools/VSCode test
npm --prefix Tools/VSCode audit
```

---

## 三、分阶段实施计划

### Task 1（P0）：建立 sanitizer、warning 和回归测试门禁

**文件：**
- 修改：`CMakeLists.txt`
- 新增：`cmake/ElysiaOptions.cmake`
- 新增：`Scripts/check.sh`
- 修改：`.gitignore`
- 新增：`.github/workflows/ci.yml`

- [ ] 新增 `ELYSC_ENABLE_SANITIZERS`、`ELYSC_ENABLE_TSAN`、`ELYSC_WARNINGS_AS_ERRORS` 三个互斥/关联 option；用 interface target `elysc_project_options` 统一挂载 warning/sanitizer，确保 `elysc` 和 `elysc_tests` 都链接它。
- [ ] sanitizer 至少启用 `address,undefined` 和 `-fno-omit-frame-pointer`；不要继续依赖 `CMAKE_BUILD_TYPE STREQUAL Debug`。
- [ ] `Scripts/check.sh` 依次执行 format dry-run、clang-tidy、configure、build、ctest；脚本使用 `set -eu`，并允许通过环境变量覆盖编译器和 build 目录。
- [ ] 配置 CI 前先由仓库维护者确认一个在线 runner 同时具备 GCC 16、CMake 4 和仓库约定标签；workflow 必须使用该实际标签。若当前没有 runner，先交付 `Scripts/check.sh`，不要提交一个永久 queued 的 required check，也不要降级到不支持 reflection 的编译器。
- [ ] 从 `.gitignore` 删除 `.github/`；CI 分成 ASan+UBSan、TSan、Node 三个独立 job。TSan job 使用 `-DELYSC_ENABLE_TSAN=ON -DELYSC_ENABLE_SANITIZERS=OFF`。
- [ ] 验证 sanitizer 确实进入测试链接命令：

```sh
cmake --build Build/Optimization --target elysc_tests --verbose
```

**验收：**verbose 输出包含测试目标的 `-fsanitize=address,undefined`；故意加入一个局部越界测试时 CI 会失败，撤销该探针后全套测试通过。

**提交边界：**`build: enforce warnings and sanitizers for all targets`

### Task 2（P0）：消除整数 UB 和抛异常数字解析

**文件：**
- 修改：`Source/src/lang/eval/evaluator.cpp`
- 修改：`Source/src/lang/eval/builtins.cpp`
- 修改：`Source/src/lang/lexer/lexer.cpp`
- 修改：`Source/src/lang/checker/checker.cpp`
- 新增：`Source/src/util/checked_integer.hpp`
- 修改：`Source/tests/test_eval.cpp`
- 修改：`Source/tests/test_lexer.cpp`
- 修改：`Source/tests/test_checker.cpp`

- [ ] 先增加算术边界测试：`INT64_MAX + 1`、`INT64_MIN - 1`、乘法溢出、`INT64_MIN / -1`、`INT64_MIN % -1`、`-INT64_MIN`、`abs(INT64_MIN)`。
- [ ] 规定统一语言语义：上述算术溢出返回带源码 span 的 `RuntimeError("integer overflow")`，禁止 wraparound。
- [ ] 另加合法极值 range 测试：单元素 inclusive `INT64_MAX...INT64_MAX` 正常返回一个元素，空的 exclusive `INT64_MIN..INT64_MIN` 正常返回空集合；较大极值 range 只允许触发 Task 5 的集合预算，不得误报算术溢出。
- [ ] 在通用 `util/checked_integer.hpp` 封装 `__builtin_add_overflow`、`sub`、`mul`；除法、取模、取负显式判断 `INT64_MIN/-1`，避免 lexer 依赖 eval 层。
- [ ] 将 checker/evaluator 的 `field_index` 合并为一个基于 `std::from_chars` 的 helper；`result_out_of_range` 返回 `nullopt`，不得抛异常。
- [ ] hex/binary literal 不再用 `int64_t value = value * base + digit` 累加；复用 checked helper。分别测试 `INT64_MAX`、`INT64_MAX+1`、10,000 位输入；后两者产生与十进制一致的 `integer literal overflow` token。
- [ ] 加入含 10,000 位数字字段名的 parser/checker/evaluator 回归测试，期望正常诊断而非 terminate。

**验收：**UBSan 下全部边界测试通过且 stderr 无 runtime error；正常整数算术结果不变。

**提交边界：**`fix: make integer evaluation defined at numeric limits`

### Task 3（P0）：修复模块运行时生命周期和循环 import

**文件：**
- 新增：`Source/src/lang/module/module_runtime.hpp`
- 新增：`Source/src/lang/module/module_runtime.cpp`
- 新增：`Source/src/lang/module/module_loader.hpp`
- 新增：`Source/src/lang/module/module_loader.cpp`
- 新增：`Source/src/lang/eval/intrinsic_registry.hpp`
- 新增：`Source/src/lang/eval/intrinsic_registry.cpp`
- 修改：`Source/src/lang/module/module_registry.hpp`
- 修改：`Source/src/lang/module/module_registry.cpp`
- 修改：`Source/src/lang/checker/checker.hpp`
- 修改：`Source/src/lang/checker/checker.cpp`
- 修改：`Source/src/lang/eval/evaluator.hpp`
- 修改：`Source/src/lang/eval/evaluator.cpp`
- 修改：`Source/src/lang/eval/builtins.cpp`
- 修改：`Source/src/driver/runner.cpp`
- 修改：`Source/src/driver/repl.cpp`
- 修改：`Source/tests/test_eval.cpp`
- 修改：`Source/tests/test_checker.cpp`
- 修改：`CMakeLists.txt`

- [ ] 先写 imported-module 生命周期测试：模块导出一个内部调用 `map`/`reduce` 的函数，完成 import 后再调用它。ASan 下必须无 use-after-free。
- [ ] 先写管线一致性测试：import 的子模块包含类型错误或未知 intrinsic 时必须在执行前失败；`import Missing.Module` 必须返回明确 diagnostic，不能返回 `nil`。
- [ ] 新增 A→B→A、A→A 两组文件级 import 测试，期望 `cyclic module import: A -> B -> A`，不得递归崩溃。
- [ ] `ModuleLoader` 成为 runner、REPL、checker、evaluator import 的唯一入口，但明确分成无副作用的 `compile/check` 与有副作用的 `instantiate/eval` 两阶段。checker 递归 import 时只编译/缓存依赖的 typed module；主程序及依赖全部检查通过后，evaluator 才按依赖顺序实例化，禁止检查阶段执行脚本。
- [ ] checker 和 evaluator 不得分别再次执行 `expand_program_macros`；expanded program 与宏 registry 由 pipeline 共享，保证一次编译只展开一次。
- [ ] `ModuleRuntime` 同时拥有模块专属 `DiagnosticEngine`、`Evaluator` 和顶层 Environment；成员声明顺序保证 diagnostic 比 evaluator 晚析构。
- [ ] `ModuleInfo` 强持有 `std::shared_ptr<ModuleRuntime>`，不再只保留从栈上 evaluator 逃逸的 environment。
- [ ] registry 状态机与两阶段 loader 对齐：`Absent -> Compiling -> Compiled -> Instantiating -> Loaded`，任一阶段可进入 `Failed`。compile 阶段再次遇到当前 compile stack 才是编译循环；instantiate 阶段按已编译依赖图处理。禁止用单一 `Loading` 同时表示两个阶段。
- [ ] builtin 不再裸捕获 `Evaluator&`。需要调用 closure 的 builtin 捕获弱 lifetime token；token 失效时返回 `NativeCallResult::runtime_error`。模块 runtime 正常存活时 token 必须有效。
- [ ] standard module 由明确的长期 `ModuleRuntime` 所有；“首个注册者获胜”不能作为生命周期方案。临时 sub-evaluator 不得覆盖或创建指向自己的标准模块 closure。
- [ ] 在本任务引入 `IntrinsicRegistry`，供 ModuleLoader/checker/evaluator 共同验证链接状态。`Source/stdlib/Concurrency.ely` 在实现前必须被标记为 unsupported 并明确报错；未知/未链接 intrinsic 也必须在 check 阶段失败，不能绑定为 `nil`。
- [ ] ModuleRuntime 增加 `Running -> Closing -> Closed` 生命周期、活动调用计数和 condition variable。关闭顺序固定为：拒绝新调用、等待活动调用和 async task、清空 registry 可见入口、销毁 evaluator/diagnostic。
- [ ] 把 registry 的 `begin_compile/complete_compile/begin_instantiate/complete_instantiate/fail` 原子状态迁移 API 一并在本任务实现；Task 8 继续收紧 snapshot、并发等待和 PackageContext。

**验收：**生命周期测试在 ASan 下通过；主文件与 import 子模块使用相同 check 规则；未知模块/未实现 intrinsic 明确失败；循环 import 在固定深度内返回诊断；`Compiled` 可没有 runtime/env，而 `Loaded` 必须同时具有 runtime/env，不存在混淆半状态。

**提交边界：**`fix: give imported modules an owned runtime`

### Task 4（P0）：隔离宿主能力并替换 `run` 的进程实现

**文件：**
- 新增：`Source/src/platform/process.hpp`
- 新增：`Source/src/platform/process_posix.cpp`
- 新增：`Source/src/runtime/host_capabilities.hpp`
- 新增：`Source/src/platform/sandbox_fs.hpp`
- 新增：`Source/src/platform/sandbox_fs_posix.cpp`
- 修改：`Source/src/lang/eval/builtins.cpp`
- 修改：`Source/src/driver/runner.hpp`
- 修改：`Source/src/driver/runner.cpp`
- 修改：`Source/src/driver/repl.cpp`
- 修改：`Source/src/main.cpp`
- 修改：`Source/tests/test_eval.cpp`
- 修改：`CMakeLists.txt`
- 修改：`Docs/LANGUAGE.md`
- 新增：`Docs/SECURITY.md`

- [ ] 先写测试：并发 `run` 不互相覆盖；stdout/stderr 超限返回 `IOError`; 子进程被 signal 终止时 exit code 保持当前约定。
- [ ] POSIX 实现使用 `pipe` + `posix_spawn`/`fork+exec` 管理 stdout/stderr；不创建可预测路径。子进程进入独立进程组；父进程以 non-blocking fd + `poll`/`select` 同时排空两条流，处理 `EINTR`、部分读取和任一流先关闭。所有 fd 用 RAII wrapper，任何错误路径都关闭。
- [ ] 保留当前“命令字符串由 shell解释”的语言语义时，显式执行 `/bin/sh -c <command>`，不要拼接重定向字符串。若未来提供 argv API，另加 `runArgs(Path, *String)`，不要静默改变 `run`。
- [ ] `HostCapabilities` 明确区分 shell、进程、环境变量读取、package-root 内文件读写、root 外文件访问。安全默认禁止 shell、`env`/`envOr` 和 package root 外访问；CLI 通过 `--allow-shell`、`--allow-env`、`--allow-fs-outside-root` 显式授权，不能靠调用者记住“脚本可信”。
- [ ] runner 与 REPL 都从同一 HostCapabilities/逻辑 cwd 创建 runtime；REPL 每次输入不得绕过 ModuleLoader、资源预算或 capability。
- [ ] `cd` 只更新 runtime 的逻辑 cwd，不调用进程级 `std::filesystem::current_path`。若 allowed root 是安全边界，不能只做 `weakly_canonical` 后普通打开；POSIX 路径访问通过预先打开的 root directory fd 与逐段 `openat`/`mkdirat`（拒绝 `..`，需要时使用 `O_NOFOLLOW`）完成，避免校验后 symlink 替换的 TOCTOU。
- [ ] stdout、stderr 分别设置默认 16 MiB 上限；超限后先终止整个进程组，有限宽限期后强杀整个进程组，持续排空/关闭 pipe 并 `waitpid` 回收，返回包含 `output limit exceeded` 的 IOError。
- [ ] `Docs/SECURITY.md` 明确：ElysiaScript 当前不是 sandbox；运行不受信任脚本等价于运行本机程序，OS/进程 builtin 拥有宿主权限。

**验收：**默认配置拒绝 shell、`env`/`envOr`、`..`、root 外路径、中间 symlink 和并发 symlink 替换；显式 capability 后保持现有功能；两个 runtime 的 `cd` 不互相影响；临时目录中不再出现 `elysia_run_stderr_*`；独立 ASan/UBSan 与 TSan 配置均不报告问题；双流同时洪泛、spawn 失败、EINTR、输出超限和带孙进程场景都能在有限时间内回收。

**提交边界：**`fix: capture process output without predictable temp files`

### Task 5（P1）：引入统一资源预算

**文件：**
- 新增：`Source/src/runtime/execution_limits.hpp`
- 修改：`Source/src/diag/source_manager.hpp`
- 修改：`Source/src/diag/source_manager.cpp`
- 修改：`Source/src/diag/diagnostic.hpp`
- 修改：`Source/src/lang/parser/parser.hpp`
- 修改：`Source/src/lang/parser/parser.cpp`
- 修改：`Source/src/lang/checker/checker.hpp`
- 修改：`Source/src/lang/checker/checker.cpp`
- 修改：`Source/src/lang/eval/evaluator.hpp`
- 修改：`Source/src/lang/eval/evaluator.cpp`
- 修改：`Source/src/lang/eval/builtins.cpp`
- 修改：`Source/src/lang/module/module_registry.hpp`
- 修改：`Source/src/driver/runner.cpp`
- 修改：`Source/tests/test_lexer.cpp`
- 修改：`Source/tests/test_parser.cpp`
- 修改：`Source/tests/test_eval.cpp`

- [ ] 定义默认值：source/单文件读取 64 MiB、单行 1 MiB、诊断 200、语法/检查/求值递归 256、AST 节点 1,000,000、import 深度 64、单次运行加载模块 1,024、集合元素 1,000,000、目录项 100,000、`cat`/`grep` 累计内容 64 MiB、进程每流输出 16 MiB。
- [ ] `run_source` 创建一份 limits 并传给各阶段；测试可注入很小的 limits 以稳定触发边界。
- [ ] SourceManager 在分配完整缓冲前检查文件大小；流式读取时也要防 TOCTOU 后继续增长。
- [ ] `run_file` 不再执行 `SourceManager -> string_view -> 新 SourceManager` 的整份源码二次复制；增加接收可移动 SourceManager 的内部 pipeline。
- [ ] DiagnosticEngine 达上限后只追加一次 `too many diagnostics`，之后不再保存新消息。
- [ ] parser/checker/evaluator 使用 RAII depth guard，保证提前返回也会减计数。
- [ ] AST 节点工厂通过 parse context 计数；不要在每个 parse 函数散落计数。
- [ ] `cat`、`grep`、`ls`、range `collect` 在扩容前检查对应预算；range 迭代不得以 `++INT64_MAX` 结束循环。
- [ ] `SourceSpan` 保持 32 位 offset（64 MiB source 上限足够），将 column/length 扩为 `uint32_t`；所有窄化转换显式检查，避免把每个 AST span 膨胀为含 `size_t` 的 24 字节对象。

**验收：**每一种预算都有“恰好低于上限”和“高于上限”测试；实现必须在超限规模分配之前返回诊断，不栈溢出。

**提交边界：**`feat: bound compiler and evaluator resource usage`

### Task 6（P1）：收紧 Environment 生命周期并消除闭包环

**文件：**
- 新增：`Source/src/lang/eval/environment_domain.hpp`
- 修改：`Source/src/lang/eval/environment.hpp`
- 修改：`Source/src/lang/eval/environment.cpp`
- 修改：`Source/src/lang/eval/evaluator.hpp`
- 修改：`Source/src/lang/eval/evaluator.cpp`
- 修改：`Source/src/lang/eval/value.hpp`
- 修改：`Source/src/lang/checker/checker.hpp`
- 修改：`Source/src/lang/checker/checker.cpp`
- 修改：`Source/tests/test_eval.cpp`
- 修改：`Source/tests/test_checker.cpp`

- [ ] 先添加 weak-probe 测试：创建全局递归函数、嵌套递归 closure、struct type 后销毁 owning runtime，所有 Environment weak_ptr 最终 expired。
- [ ] 由 `EnvironmentDomain` 登记该 runtime 创建的所有 environment；runtime 析构前执行一次幂等 teardown，清空 binding/alias，再释放 root。
- [ ] ModuleRuntime 持有 domain，确保导出函数仍可使用时不会提前 teardown；teardown 使用 Task 3 的 Closing/活动调用协议，不能与 async 或 native call 并发清空环境。
- [ ] 明确 `EvalResult` 中 closure 的生命周期契约：若允许 evaluator 外调用，则结果必须持有 ModuleRuntime；否则 API 返回类型禁止这种逃逸。不要保留“偶尔可用”的裸约定。
- [ ] 给 Environment 增加 `clear_for_teardown()`，仅 domain 可调用；并发 teardown 与 async 调用必须由 Task 3 的 runtime 状态串行化。
- [ ] closure AST 不再逐个 `clone_node`。让 closure 保存“程序 owner + Node 指针”的 aliasing reference；宏生成节点也必须进入同一 program owner，禁止悬空。
- [ ] `GenericStructDef::fields` 不再保存指向 AST vector 的裸指针；注册时持有 owned immutable definition 或共享 program owner，并增加“check 后释放原 AST 再查询定义”的 sanitizer 测试。
- [ ] 保留现有“立即返回/并行执行”语义：HostWorkerEligible 任务使用 Task 8 的不可变环境/实体/module snapshot，结果通过 terminal 汇合。含直接或嵌套 `Ref`、borrow、未完成 COW 的 mutable payload 时沿用 `InlineOnly`；普通值按 Task 7 的 COW snapshot 复制；HostCapabilities 作为不可变只读 policy 共享。不得将全部任务降为 InlineOnly，也不能仅给少数 map 加锁后继续共享 owner evaluator。
- [ ] 增加语义与 TSan 测试：普通 async 仍并发；直接/嵌套 ref 保持 inline 与写回语义；snapshot 后主线程修改集合不影响 worker 已捕获值；worker 不能提升宿主 capability。

**验收：**weak-probe 全部 expired；大量闭包程序的 allocator live bytes 明显下降；GenericStruct sanitizer 测试无 UAF；TSan 下 async 压力测试无报告；模块导出 closure 在 registry 持有 runtime 时仍可正确调用。

**提交边界：**`refactor: make evaluation lifetime an explicit domain`

### Task 7（P1）：替换 `shared_ptr<void>` 并统一集合值语义

**文件：**
- 修改：`Source/src/lang/eval/value.hpp`
- 修改：`Source/src/lang/eval/value.cpp`
- 修改：`Source/src/lang/eval/environment.cpp`
- 修改：`Source/src/lang/eval/evaluator.cpp`
- 修改：`Source/src/lang/eval/builtins.cpp`
- 修改：`Source/tests/test_eval.cpp`

- [ ] 先补测试：错误 kind accessor 在 Debug 中确定失败；列表/字典/tuple 在赋值、传参、lookup、append、字段写入后的别名行为一致。
- [ ] 用有类型的 payload variant 替代 `shared_ptr<void>`；payload tag 与 `ValueKind` 只保留一个事实来源，禁止两者漂移。
- [ ] 选择并文档化集合语义：推荐 Value 拷贝共享不可变 storage，首次写入时 `ensure_unique()` 深复制（copy-on-write）。
- [ ] 删除可逃逸的公开 mutable-reference accessor。集合修改通过受控 mutator/proxy 完成，mutator 在同一临界操作中检查 kind、执行 `ensure_unique()` 并写入；禁止“取得引用后复制 Value，再用旧引用写入”绕过 COW。
- [ ] Environment lookup 返回廉价 Value 拷贝，删除无条件递归 `deep_clone()`；显式语言级 clone 才深复制。
- [ ] `deep_clone` 增加 cycle/depth 防护，并复用 Task 5 的预算。

**验收：**ASan/UBSan 下 accessor 测试通过；现有 935 个测试语义不变；新增别名测试明确证明 COW。

**提交边界：**`refactor: make runtime values type-safe and copy-on-write`

### Task 8（P1）：封闭 ModuleRegistry 的 snapshot 与并发等待接口

**文件：**
- 修改：`Source/src/lang/module/module_registry.hpp`
- 修改：`Source/src/lang/module/module_registry.cpp`
- 修改：`Source/src/lang/eval/evaluator.cpp`
- 修改：`Source/src/lang/checker/checker.cpp`
- 新增：`Source/src/lang/module/standard_modules.hpp`
- 修改：`Source/tests/test_eval.cpp`
- 修改：`Source/tests/test_checker.cpp`

- [ ] 删除返回内部 `ModuleInfo*` 的 `find`/`reserve_module`。
- [ ] 读操作返回不可变 environment/entity/module snapshot 或 `shared_ptr<const ModuleInfo>`；复用 Task 3 已完成的两阶段状态机，本任务不得再定义第二套状态机。snapshot API 是 Task 6 async 隔离的前置依赖。
- [ ] current package 信息聚合成单一不可变 `PackageContext`，一次复制，避免三个字符串被分别观察到不同版本。
- [ ] 加入并发 begin-load 测试，保证同一模块只有一个 loader，其余调用收到已有 future/state。
- [ ] standard module/export/intrinsic 元数据只有一个事实来源；复用 Task 3 的 IntrinsicRegistry，checker 与 evaluator 都从 registry 读取，禁止继续维护两份手写 export 列表。
- [ ] 为长生命周期 REPL/session 增加 `unload/clear_session`，仅在无活动调用和无外部 runtime handle 时释放模块；Task 5 的 module-count budget 到达时必须拒绝新模块，而非无界增长。

**验收：**TSan 下 module registry 测试无数据竞争；调用方不再持有 registry 容器内部裸指针。

**提交边界：**`refactor: make module registry state transitions atomic`

### Task 9（P2）：先提取 library target，再机械拆分核心大文件

**文件：**
- 修改：`CMakeLists.txt`
- 新增：`Source/src/lang/eval/evaluator_core.cpp`
- 新增：`Source/src/lang/eval/evaluator_calls.cpp`
- 新增：`Source/src/lang/eval/evaluator_async.cpp`
- 新增：`Source/src/lang/eval/evaluator_modules.cpp`
- 新增：`Source/src/lang/checker/checker_core.cpp`
- 新增：`Source/src/lang/checker/checker_types.cpp`
- 新增：`Source/src/lang/checker/checker_calls.cpp`
- 新增：`Source/src/lang/checker/checker_modules.cpp`

- [ ] 创建 `elysc_lib` target；`elysc` 只编译 `main.cpp` 并链接 library，`elysc_tests` 只编译测试并链接同一 library。
- [ ] 删除不存在的 `Source/include` include path，并从源列表移除只被 include 的 `util/overload.hpp`；target include path 和 install interface 必须反映真实目录。
- [ ] 第一个提交只改变 CMake target，不移动实现；验证符号和测试。
- [ ] 按 evaluator 的 core/calls/async/modules 职责机械移动函数，不改签名和逻辑。
- [ ] 按 checker 的 core/types/calls/modules 职责机械移动函数，不改规则。
- [ ] 每次只拆一个翻译单元并运行全套测试；禁止同时“大规模改名”。

**验收：**主程序与测试只构建一份核心源码定义；拆分前后测试数量和结果一致；每个新 `.cpp` 有单一职责。

**提交边界：**先 `build: share core sources through elysc_lib`，再按文件各提交一次机械拆分。

### Task 10（P2）：测试隔离、fuzz 与内存回归

**文件：**
- 新增：`Source/tests/support/temp_directory.hpp`
- 新增：`Source/tests/support/pipeline_harness.hpp`
- 修改：`Source/tests/test_eval.cpp`
- 修改：`Source/tests/test_checker.cpp`
- 新增：`Source/fuzz/fuzz_lexer_parser.cpp`
- 新增：`Source/fuzz/fuzz_module_manifest.cpp`
- 修改：`CMakeLists.txt`
- 修改：`Scripts/check.sh`

- [ ] TempDirectory 使用 `mkdtemp`/随机唯一目录并在析构中 `remove_all(error_code)`；替换所有固定 `/tmp/elysia_*` helper。
- [ ] `PipelineHarness` 默认复用 Task 3 的完整 ModuleLoader 管线；仅 evaluator 内部控制流测试可显式选择 eval-only。新增 `test_runner.cpp`/`test_module_loader.cpp` 覆盖主文件与 import 一致性。
- [ ] fuzz target 默认关闭，通过 `ELYSC_BUILD_FUZZERS=ON` 开启；输入经过 Task 5 小预算，避免“fuzzer 本身无限运行”。
- [ ] seed corpus 至少包含字符串插值、深层括号、超长数字、DSL、package manifest、循环 import 描述。
- [ ] 增加 runtime 重复创建/销毁 1,000 次的内存回归；以 allocator live-object/allocated-byte counter 作为门禁。RSS 受 allocator cache 影响，只记录为非门禁观测，禁止用“必须下降”判定泄漏。

**验收：**测试可 `ctest -j 8` 稳定运行；fuzzer smoke 60 秒无 sanitizer 报告；重复 runtime 测试不存在单调增长。

**提交边界：**`test: isolate filesystem fixtures and add fuzz boundaries`

### Task 11（P2）：加固 VS Code 扩展的进程和内存生命周期

**文件：**
- 新增：`Tools/VSCode/src/compilerProcess.ts`
- 修改：`Tools/VSCode/src/extension.ts`
- 新增：`Tools/VSCode/src/test/compilerProcess.test.ts`
- 新增：`Tools/VSCode/src/test/diagnostics.test.ts`
- 修改：`Tools/VSCode/package.json`

- [ ] 每个 document 只保留一个诊断进程；新请求先取消旧请求，并用 document version 丢弃迟到结果。
- [ ] 未信任 workspace 禁止所有 workspace 可控 executable，包括配置 `compilerPath`、自动发现的 `Build/.../elysc`、保存/打开诊断以及 Run 命令；只能使用扩展自身受信来源中的 compiler，若没有则不启动子进程并提示用户建立信任。
- [ ] `execFile` 增加 10 秒 timeout、1 MiB buffer 上限的明确错误提示和 extension deactivation 清理。
- [ ] run file/selection 不再通过 `terminal.sendText` 拼 shell 命令。使用 VS Code Task 的 process execution：file 参数为 `[filePath]`，selection 保持现有表达式语义并传 argv `["-e", selectionText]`，不得改成文件模式。
- [ ] 抽离 diagnostics parser 和 process runner，使用 Node test runner 覆盖 Unix/Windows 路径、冒号路径、取消、超时、超大输出。
- [ ] 实现 `maxDiagnostics` 配置：解析时达到上限即停止保留更多诊断，并追加一条截断提示，不能只在最后 `.slice()` 后继续占用内存。
- [ ] 增加 `test`、`lint` 脚本并纳入 CI；不要把 dev dependency 的 audit 结果误报为扩展运行时漏洞，需区分打包内容。

**验收：**连续保存 20 次最多有一个活动 compiler；未信任 workspace 的打开、保存、诊断和 Run 均不启动 workspace 子进程；`maxDiagnostics=N` 最多保留 N 条实际诊断加一条截断提示；Windows 特殊字符路径不经过 shell；deactivate 后无 child process 和临时文件。

**提交边界：**`fix(vscode): bound and cancel compiler processes`

---

## 四、建议的 agent 分工

- **Agent A（安全正确性）：**Task 1、2；完成后为其它任务提供 sanitizer 基线。
- **Agent B（模块生命周期）：**Task 3；独占 module/evaluator import 文件，避免与拆分任务冲突。
- **Agent C（进程与资源预算）：**Task 4、5；Task 4 在 Task 3 稳定 RuntimeContext/runner/REPL 构造接口后执行，避免并行修改同一组文件。
- **Agent D（运行时内存）：**Task 3 和 Task 5 后先执行 Task 7 建立带预算的 COW 值语义；等待 Agent E 完成 Task 8 snapshot 后，再执行 Task 6 的生命周期与 async 隔离。
- **Agent E（并发 API）：**Task 8；依赖 Task 3 的 ModuleRuntime 状态模型和 Task 7 的 COW 值语义。
- **Agent F（工程整理）：**Task 9、10；等 P0/P1 行为稳定后开始。
- **Agent G（VS Code）：**Task 11；除 CI 文件外可与 C++ 工作并行。

依赖主链：`1 -> 2`，`1 -> 3 -> 4 -> 5`，`3+5 -> 7 -> 8 -> 6`，`2+3+4+5+6+7+8 -> 9 -> 10`。Task 11 仅依赖 Task 1 的 CI 约定。Task 1 的 CI workflow 还受“实际 GCC 16 runner 已确认在线”这一外部前置条件约束。

---

## 五、完成定义

- [ ] P0/P1 所列回归测试在旧实现上确实失败、在新实现上通过。
- [ ] C++ 全套测试在 ASan+UBSan 下通过；registry/process 并发测试在 TSan 独立配置下通过。
- [ ] 循环 import、深层语法、超长数字、文件/进程输出洪泛都返回受控诊断。
- [ ] imported module 的高阶 builtin 调用不引用已析构 evaluator。
- [ ] runtime 销毁后 Environment weak-probe 全部 expired，重复创建/销毁内存不单调增长。
- [ ] `Value` 不再使用 `shared_ptr<void>`，集合别名规则有测试和文档。
- [ ] `elysc` 与 `elysc_tests` 共享 `elysc_lib`，CI 实际执行格式、warning、测试和 sanitizer。
- [ ] VS Code 扩展没有遗留 compiler 子进程，路径/selection 不经过手写 shell quoting。
- [ ] 更新 `README.md`、`CONTRIBUTING.md`、`Docs/SECURITY.md`，使安全边界、限制和验证命令与实现一致。
