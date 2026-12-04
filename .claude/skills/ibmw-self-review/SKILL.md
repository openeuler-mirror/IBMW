---
name: ibmw-self-review
description: 在提交 IBMW 改动或发起 PR 前使用；运行本地自检，核对行为等价性、功能测试和目标板性能证据，并交由独立评审。
---

# IBMW 贡献者自检

先按 [代码风格](../ibmw-code-style/SKILL.md) 自查，再按 [测试与验证指南](../../../docs/contributing/testing.md) 选择与改动边界相符的验证。作者自检不能代替独立评审。

## 环境要求

- 必需：git；python3 3.8 或更高版本；clang-format 18（`pip install clang-format==18.1.8` 或发行版软件包，不在 `PATH` 上时用环境变量 `CLANG_FORMAT` 指定）；flake8、pylint 和 lizard，须安装到 `PATH` 上第一个 `python3` 中（`python3 -m pip install flake8 pylint lizard`），因为自检用这个解释器以 `python3 -m flake8`、`python3 -m pylint` 运行它们。
- 可选：clang-tidy 18（`pip install clang-tidy==18.1.8` 或发行版软件包，环境变量 `CLANG_TIDY`）加上以 `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` 配置的 CMake 构建目录，用于命名检查；PyYAML 和 jinja2，用于生成器检查。缺少可选项时对应检查显示 `SKIP` 或 `FAIL` 并说明原因，不算通过。

## 在仓库根目录运行

先 `git fetch`，确保 `origin/master` 与远端目标分支一致，并准备与改动兼容的 CMake 构建目录 `build-ci`。C/C++ 命名检查需要该目录下的 `compile_commands.json`（用 Ninja 或 Unix Makefiles 生成器配置 CMake，并启用 `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`；其他生成器不输出该文件）。直接复制：

```bash
bash scripts/codecheck/self_check.sh --base origin/master --build-dir build-ci
```

不传 `--base` 时，只有当前分支的上游分支是 `master` 或 `main`（如 `origin/master`）时才用它；否则依次使用 `origin/master`、`master`、`main`。执行过 `git push -u` 的分支以自己的远端分支为上游，此时上游会被跳过，避免范围悄悄缩小。这与 [现有门禁](../../../scripts/ci_check.sh) 不同：门禁依次使用上游分支、`master`、`main`，不判断上游是否为目标分支，所以运行门禁时显式传入 `--base`。输出的 `Scope` 行列出实际使用的分支名（`base=`）、其提交（`commit=`）和合并基点（`merge-base=`）。`--jobs N`（1–4，默认 4）限制并行的逐文件检查；入口脚本先探测 `nice -n 19` 和 `ionice -c3` 是否可用，可用时全部检查在这两个低优先级设置下运行。`--all` 把全部已跟踪和未忽略的文件视为新增，用于整体盘点。

[自检脚本](../../../scripts/codecheck/self_check.sh) 收集提交前的本地证据。范围是基线与工作区之间的差异，包括已暂存、未暂存和未忽略的新文件。

- Python：flake8（120 列）和完整 pylint（120 列，仅关闭需跨文件比较的 `duplicate-code`），只报告新增行上的消息；以下硬错误在整个文件中都判失败：flake8 的 `E9`、`F63`、`F7`、`F82`（语法错误、无效比较和语句、未定义名称），以及 pylint 的错误类（`E`）和致命类（`F`）消息，但依赖运行环境的导入错误 `E0401`、`E0611` 只在新增行上报告。pylint 3 及以上版本加 `--source-roots tools`，使 `tools/` 下的包（如 `mw_perf_collect`）能被解析。既有告警不阻塞，但不要在改动处新增。
- C/C++：改动文件做整文件 clang-format 比对和函数规模检查；命名只报告新增行中新引入的标识符。生成器输出目录（[`scripts/regen_in_tree.sh`](../../../scripts/regen_in_tree.sh) 写入的样例 `*_gen/` 目录和 `ibmw-template/my_ibmw_project/`）不做命名检查，显示为 `SKIP naming generated`。
- 逐行检测只看代码：C/C++ 去掉字符串、字符字面量和注释（块注释跨行跟踪），Python 用 `tokenize` 去掉注释。不安全函数和 lambda 默认捕获只检查 C/C++ 文件、生成器（`src/tools/ibmw_gen/`、`src/tools/ibmw_cli/`、`src/tools/*gen_rpc*/`）和 `*.j2`、`*.jinja2` 模板。各检测项括号中的数量是它适用的文件数。规则与替代写法见 [代码风格](../ibmw-code-style/SKILL.md) 的对照表。
- 提交：校验 `基线..HEAD` 中每个提交的消息；合并提交不要求 `Signed-off-by`，其余提交须有与作者一致的 `Signed-off-by`。
- 发布卫生与 `githooks/pre-commit` 一样只检查暂存区，新文件需 `git add` 后才会纳入；文档治理检查工作区。

逐项查看结果和覆盖范围，补验未编译的配置以及自动检查不能证明的运行行为。不要把缺少依赖、工具或编译记录的项目算作通过。

`commit-message` 和 `sign-off` 只检查 `基线..HEAD` 中已有的提交，看不到尚未提交的改动：分支上还没有提交时两项显示 `SKIP`；已有较早提交时只反映这些提交。完成定稿提交（包括 `git commit --amend` 或变基）后，再运行一次同一命令，以该次输出作为提交消息和 `Signed-off-by` 的证据。

自检脚本自身的测试（[`scripts/tests/test_self_check.py`](../../../scripts/tests/test_self_check.py)）不依赖 pytest；缺少 clang-format 18、clang-tidy 18、flake8、pylint 或 lizard 时，依赖它们的用例显示为跳过并给出原因：

```bash
python3 -m unittest scripts/tests/test_self_check.py
```

提交完成、请求合并之前，另跑 [现有门禁](../../../scripts/ci_check.sh)。提交树的生成样例一致性检查要求门禁使用的 `python3` 能导入 PyYAML（`yaml`）；如复用已有 CMake 构建目录，先确认其 `CMakeCache.txt` 启用了 `IBMW_BUILD_TESTS=ON`：

```bash
bash scripts/ci_check.sh --base origin/master
```

门禁执行构建、单元测试、提交树的生成样例一致性、发布卫生和文档治理检查，并校验分支提交消息。测试证据须记录 CTest 实际执行的用例数（必须大于零）；仅有退出码为 0 或列出已发现的用例不算通过。`--skip-build` 只做策略检查，不能作为构建或测试证据。目标不是 `master` 时，将两个命令的 `--base` 改为实际目标分支引用。

## 核对行为与功能

- 记录对照版本和预期边界。改名、拆函数或替换底层拷贝也要核对正常、边界、失败路径；覆盖错误码、清理顺序、布局和字节输出，以及 ABI/API、配置和 CLI 等外部契约。涉及零拷贝时核对所有权、释放和拷贝次数，不引入隐式回退。
- 构建受影响的目标，运行针对性单元测试和适用的 `ctest`、集成测试或严格功能冒烟。写清配置、命令、验收断言和实际观察。进程未崩溃、超时退出或出现接收标记不等于功能或零拷贝通过。非平凡修复增加回归测试，不删除断言或放宽退出码来掩盖失败。
- 生成器改动跑 pytest 并重新生成，对比产物字节；说明有意差异并同步 golden。ABI 改动验证消费者和相关导出符号；传输或构建选项改动验证适用的启用/关闭组合和不支持组合的失败行为。公共接口、生成器、ABI 或传输改动按 [架构规则](../../../docs/contributing/architecture-rules.md) 比较前后红线。

## 热路径在目标板做对照

按 [传输基准指南](../../../docs/guides/transport-benchmark.md) 选择适用场景。A 是已接受的基线，B 是候选版本。记录提交、板卡与系统、构建选项、传输模式、绑核和频率、负载、预热、样本数和完整命令，保持条件一致。功能通过不能代替性能通过。

1. 热路径必须报告延迟 p99。每个场景先用同一基线做至少 3 次可比的 A/A 重复测量，记录自然波动；在看 A/B 结果前约定回归阈值和有效轮判据。接收（rx）基准中，接收数为 0 的轮次无效；查明原因并补跑，不纳入延迟统计。
2. 开始前为每个场景预先编号 A/B 对，按对交错运行（可交替 AB、BA），每个场景至少保留 3 对有效结果。一对中任一侧无效时，补跑该对或整对丢弃，不跨批次或跨对重新拼接。保留各轮原始指标，报告 A、B 各自的 p99 中位数及配对差值或百分比变化的中位数，写明恶化方向、有效对数及剔除理由。不要只挑结果较好的轮次。
3. 配对中位恶化同时超出约定阈值和 A/A 波动范围时，标记回归并调查；不要求每一轮都变慢，也不凭一次离群值判定。超出阈值但仍在 A/A 波动范围内时，结论是“证据不足”：增加对数或降低干扰后复测，不记为 `PASS`。逐场景列出未测模式；尤其未覆盖 iceoryx 时明确写 `SKIP — iceoryx 未覆盖` 及原因，不把其他模式的结果外推给它。

## 独立评审与提交报告

交由未参与本次改动编写的评审者核对定稿差异、外部契约、行为等价性、测试覆盖和证据。记录独立结论及未关闭项；必要检查失败或缺失时，先修复或说明阻塞，不自签通过。

提交消息沿用 [贡献指南](../../../CONTRIBUTING.md) 的 `Why / What / Compatibility / Verification / Refs`。在 `Verification` 写下实际命令及结果，并在 PR 中补齐：

| 条目 | 证据 |
| --- | --- |
| 改动与兼容性 | 目的、范围、基线与候选版本、受影响契约及行为对照 |
| 自检 / 合并门禁 | 两者各自的命令、退出码、分项状态及日志引用 |
| 构建 / 功能 | 配置、命令、断言与实际结果、未测的组合 |
| 目标板性能 | A/A 波动、A/B 配对结果、阈值、逐场景结论及未覆盖的模式（含 iceoryx） |
| 独立评审 | 评审者、结论、证据引用与未关闭项 |

每项写明 `PASS`（已运行且满足验收条件）、`FAIL`（已运行但不满足，附诊断及后续动作）或 `SKIP`（未运行或不适用，附原因、缺失覆盖和必要的补验计划）。附实际命令、配置和可访问的日志引用。不要引用机器专用路径或用历史结果替代本次证据；必需检查的 `SKIP` 不是通过。
