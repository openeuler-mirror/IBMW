---
name: ibmw-code-style
description: 编写或修改 IBMW 的 C/C++、Python、Shell、CMake、YAML、生成器或文档时使用；核对代码风格、命名、许可证和外部契约。
---

# IBMW 代码风格

改动前先读 [贡献指南](../../../CONTRIBUTING.md) 和 [架构规则](../../../docs/contributing/architecture-rules.md)。本技能整理 OpenHarmony DCP 静态检查中的可迁移规则；本地检查不是逐条复刻 DCP。提交前按 [贡献者自检](../ibmw-self-review/SKILL.md) 收集证据。查规则号和告警示例见 [规则速查](references/ci-rule-catalog.md)。

## 许可证与格式

- 新增自研源码、脚本和支持注释的配置使用项目 Apache-2.0 文件头，脚本的 shebang 保持在第一行；见 [文件头模板](references/license-headers.md) 和仓库 [LICENSE](../../../LICENSE)。第三方内容保留原版权和许可证，按 [OAT.xml](../../../OAT.xml) 和 [NOTICE](../../../NOTICE) 管理；不为消除告警重写第三方文件头。不要提交不必要的二进制或构建产物；对必要的测试数据说明来源、用途和适用的扫描例外。
- 以根目录 [`.editorconfig`](../../../.editorconfig) 和 [`.clang-format`](../../../.clang-format) 为准，使用 clang-format 18。检查按整个文件进行：贡献者自检要求每个改动的 C/C++ 文件全文符合 clang-format，合并门禁对 [`scripts/clang_format_files.txt`](../../../scripts/clang_format_files.txt) 列出的文件做全文件比对。改动既有文件前先确认其全文符合格式；不符合时先单独提交一个只做格式化的提交，再在其上做功能改动，避免格式噪声混进功能差异。
- C/C++：4 空格缩进，行宽不超过 120；每行一个声明或语句，控制体用大括号。函数体的左大括号另起一行，其他块依根配置；指针和引用符号紧跟类型。新 C++ 源和头文件通常用 `.cpp`、`.h`；保持第三方和公开路径约定。

## 命名与外部契约

| 对象 | 约定 |
| --- | --- |
| 类型、函数、方法 | `CamelCase`，如 `TransportDriver`、`RegisterHook` |
| 参数、局部变量、局部 `const` 和局部 `constexpr`、函数内 `static` 变量 | `camelBack`，如 `goalId`、`maxRetries` |
| 非静态数据成员 | `camelBack`；可加结尾 `_`，如 `publishCount_`（配置不区分访问级别，`public` 成员同样允许） |
| 命名空间作用域变量（含文件内 `static` 和匿名命名空间中的变量）、类的非 `const` 静态数据成员 | `g_` 加 `camelBack`，如 `g_shutdownRequested` |
| 命名空间作用域常量和 `constexpr`、类的静态常量、枚举值 | `UPPER_CASE`，不加 `k` 前缀，如 `DEFAULT_MAX_PENDING` |
| 宏 | 带项目前缀的 `UPPER_CASE`，如 `IBMW_ENABLE_COMM_TRACE` |

上表与 [clang-tidy 命名配置](../../../scripts/codecheck/clang-tidy-naming.yaml) 的实际判定一致：clang-tidy 把类的静态数据成员归入全局变量或全局常量，所以非 `const` 静态成员同样要求 `g_`；函数内的 `constexpr` 归入局部常量，要求 `camelBack`。宏、文件名和 Python 命名不由该配置检查，需人工核对。自检只报告本次新增的标识符；既有名称不合规时不要顺带批量改名。诊断与外部契约冲突时按下文的外部契约规则处理，不要为消除个别告警修改配置或放宽规则。

例外机制：

- 语言、标准库或第三方库按名字查找的函数和方法已在配置的 `FunctionIgnoredRegexp`、`MethodIgnoredRegexp` 中豁免：协程的 `await_ready`、`await_suspend`、`await_resume`、`get_return_object`、`initial_suspend`、`final_suspend`、`unhandled_exception`、`return_value`、`return_void`、`yield_value`；容器和范围的 `begin`、`end`、`cbegin`、`cend`、`rbegin`、`rend`、`crbegin`、`crend`、`size`、`empty`、`data`、`swap`、`hash`、`front`、`back`、`clear`、`push_back`、`emplace_back`、`pop_back`、`max_size`；智能指针和分配器的 `get`、`reset`、`release`、`allocate`、`deallocate`；yaml-cpp `convert<>` 的 `encode`、`decode`，nlohmann::json 的 `to_json`、`from_json`，以及 `serialize`、`deserialize`。覆写外部基类的虚函数不受检查。
- 其他确需保留的名称，在声明行写 `// NOLINT(readability-identifier-naming)` 并在同一注释中写明原因（契约、第三方接口或兼容性依据），只作用于该行。
- 已知问题：生成器输出（样例的 `*_gen/` 目录和 `ibmw-template/my_ibmw_project/`）中的命名由生成器决定，部分不符合本表；自检不对这些目录做命名检查。生成代码的命名需在生成器中单独处理，不要手改生成区。

声明与定义的参数名一致，不遮蔽外层标识符，不使用 C/C++ 保留标识符。区分内部命名与 [外部契约](../../../docs/reference/compatibility.md)：不为通过命名检查重命名公开 API/ABI（包括 `IbmwPkgEntryV2`）、C 符号、第三方回调、序列化字段、配置键、CLI 选项、生成接口或 Python 关键字参数。确需变更时按兼容性流程处理；确认误报时记录规则、位置、契约或命名约定依据和范围受限的例外，不批量屏蔽。

## C/C++ 函数、宏和资源

- 普通函数原则上不超过 50 个有效行（不计空行和注释），嵌套不超过 4 层，圈复杂度不超过 20；短内联函数不超过 10 行。用早返回和具名辅助函数控制复杂度，同时保持退出路径、错误码、锁和资源析构顺序。
- 检查调用返回值；有意忽略时显式处理并说明必要理由。逐项列出 lambda 捕获。变量就近初始化，常量保留原类型、单位和值；用具名常量表达容量、超时、退出码和移位量。头文件中的命名空间常量优先使用 `inline constexpr`。
- 优先用函数、模板或 `constexpr`。必要宏控制在 10 行内；表达式参数与整体括起（类型参数等语法例外需说明），不捕获调用方局部变量、不重复求值、不带尾分号，不隐藏 `return`、`goto`、`break` 或 `continue`。`IBMW_HAS_<TRANSPORT>` 只用于编译期选择。
- 用 RAII 管理资源并覆盖错误路径；显式指定创建文件和目录所需权限，检查长度、整数溢出、除零与缓冲区边界。替换底层拷贝或解析函数时核对重叠、字节与元素单位、终止符及输入语义，不假定性能不变。
- 注释写公开约定及不直观的理由；不保留注释掉的代码和待办占位。空 `catch` 要解释为何可忽略，运行期错误不能仅靠调试断言处理。

## 检查规则与可用替代写法

下表对应 [自检脚本](../../../scripts/codecheck/self_check.py) 的检测项（检测定义见 [`changes.py`](../../../scripts/codecheck/changes.py) 和 [`fn_metrics.py`](../../../scripts/codecheck/fn_metrics.py)）。替换底层函数时仍按上节核对重叠、单位、终止符和错误路径。

| 检查规则 | 可用替代写法 |
| --- | --- |
| `unsafe-functions`：`memcpy` | `std::copy_n`，源和目标使用同一字节类型（如都为 `std::byte` 或 `unsigned char`）；对象整体复制用赋值或拷贝构造 |
| `unsafe-functions`：`memmove` | 区间可能重叠时按方向用 `std::copy` 或 `std::copy_backward` |
| `unsafe-functions`：`memset` | `std::fill_n`，或值初始化（`T value{}`、`std::array<T, N> buf{}`） |
| `unsafe-functions`：`strcpy`、`strcat` | `std::string`（赋值、`append`），只读参数用 `std::string_view` |
| `unsafe-functions`：`sprintf`、`snprintf`、`vsprintf` | 数值转文本用 `std::to_chars`；所在模块已使用 fmt 时（如 `src/base/log_util.h`）用 `fmt::format` 或 `fmt::format_to_n`；简单拼接用 `std::string` |
| `unsafe-functions`：`sscanf` | `std::from_chars`，配合 `std::string_view` 切分 |
| `function-metrics`：函数有效行 > 50 | 拆出具名辅助函数，用早返回减少分支。有效行为 lizard 统计的非空、非注释行 |
| `function-metrics`：嵌套 > 4 | 早返回、提取循环体；深度为 lizard 的最大嵌套结构数加 1（if、else if、for、while、do、switch、try、catch，lambda 计入） |
| `function-metrics`：圈复杂度 > 20 | 表驱动或拆分函数；复杂度为 lizard 的 CCN 加函数体（去掉注释后）中 `else` 关键字的个数，与 CI 的计法一致 |
| `function-metrics`：文件规模 | `.h`、`.hpp` 头文件不超过 500 个有效行，其他 C/C++ 文件不超过 2000 个有效行；超出时按职责拆分文件 |
| `new-cc-hpp-files`：新增 `.cc`、`.cxx`、`.hh`、`.hpp`、`.hxx` 文件 | 直接判 `FAIL`；新文件用 `.cpp`、`.h`。改名已有文件时同类后缀配对（源对源、头对头）视为改名，只检查改动行 |
| `todo-markers`：新增行中的 `TODO`、`TBD`、`FIXME` | 完成实现，或在 issue 中跟踪并在代码中说明当前行为；注释中同样检测 |
| `lambda-default-capture`：`[&]`、`[=]`、`[&, ...]`、`[=, ...]` | 逐项列出捕获，如 `[this, &state]`、`[count]` |
| `unsafe-exec`：C/C++ `system()`；Python `shell=True`、`os.system()`、不带 `SafeLoader` 的 `yaml.load()` | `subprocess.run([...])` 等参数列表形式，C/C++ 用 `posix_spawn` 或 `fork`/`exec` 系列；`yaml.safe_load` |
| `private-paths`：Linux 和 macOS 的个人主目录、GOPATH 式的 go 根目录和个人临时目录等机器专用绝对路径 | 相对仓库根的路径、环境变量或命令行参数 |

## 生成代码与其他语言

- 查到问题先改生成器或模板，再运行 [`scripts/regen_in_tree.sh`](../../../scripts/regen_in_tree.sh) 并检查差异；不要只手改 `_gen` 或 `ibmw-template` 中的生成区。同步有意变动的 golden，保留用户编辑区和标记，检查 YAML `user_code` 片段以及长短名称的布局、宏续行、许可证、可重复生成与字节一致性。用 [`scripts/codecheck/gen_format_check.py`](../../../scripts/codecheck/gen_format_check.py) 辅助核对格式，不能用生成后批量格式化代替修模板。
- Python：4 空格、120 列，按标准库、第三方、本仓分组导入。避免遮蔽内置名、闭包迟绑定、重复捕获异常；转换异常用 `raise ... from err`，文件句柄用 `with` 或 `try/finally`。保留 `bool` 与 `int` 的既有判断语义。用参数列表调用子进程，避免 `shell=True`；用 `yaml.safe_load`。按需要运行 flake8 和 pylint。
- Shell、CMake、YAML：保持同目录约定和配置语义；Shell 引用变量、检查必要退出码；不要写入机器专用路径。文档和日志用准确、一致的术语，避免宣传性断言，使用 `allowlist` / `denylist`。
