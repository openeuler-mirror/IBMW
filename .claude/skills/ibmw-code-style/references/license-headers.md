# 文件头模板（OAT 合规）

版权行固定写作（年份后不加逗号，结尾带句号）：

```
Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
```

许可证统一为 Apache-2.0，与仓库根目录 `LICENSE` 一致。不要写 Mulan PSL、`All rights reserved.` 或其他许可证。
项目自研文件使用上述版权行；需要更新年份时，与仓库的许可证检查及生成模板一并调整，不在单个文件中自行换用其他年份格式。

## C / C++（.c .cc .cpp .cxx .h .hh .hpp .hxx .inc .ipp，以及 .idl .map .js）

```cpp
/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
```

`.idl`、`.map`、`.js` 使用相同的 `/* */` 形式；`.stg` 使用 `//` 行注释。

## `#` 注释类（.py .sh .bash .cmake CMakeLists.txt .txt .yaml .yml .msg .srv .action .spec .cfg .toml .ini .clang-format，以及以 shebang 开头的文件）

shebang 和 `# -*- coding -*-` 行保留在文件开头，文件头紧跟其后。

```sh
# Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
```

## 其他

- 文件名以 `.in` 结尾时按去掉 `.in` 后的后缀选择注释形式。
- XML / launch 文件：用 `<!-- ... -->` 包裹同样内容，放在 `<?xml ...?>` 声明之后。
- HTML 文件不加文件头（工具的排除列表含 `*.html`），在 `OAT.xml` 中登记过滤器并写明原因。
- Jinja2 模板：用 `{# ... #}` 包裹，**不会**输出到生成文件；仓内模板在文件头注释之后另起一行写 `{# This is the template file, do not Edit it! -#}`，用 `-#}` 去掉其后的换行。生成文件自己的文件头由模板正文输出。
- Markdown 文档不加文件头（OAT 不检查）。
- JSON 不支持注释：在 `OAT.xml` 的过滤器中登记，写明原因。
- 测试数据和二进制（`.mcap`、`.db3`、`.lz4`、golden 期望输出等）：不加文件头，在 `OAT.xml` 中按路径过滤并写明原因。

## 检查与补齐

[`scripts/codecheck/apply_license_header.py`](../../../../scripts/codecheck/apply_license_header.py) 是上述规则的实现。默认只检查并列出需要修改的文件（退出码 1），不写文件；加 `--write` 才改写：

```bash
python3 scripts/codecheck/apply_license_header.py PATH...          # 只检查
python3 scripts/codecheck/apply_license_header.py --write PATH...  # 写入文件头
```

未列出的后缀不加文件头，也不受检查；需要文件头的新后缀先加入该工具和本页。

## 第三方代码

从外部复制的代码保留原版权和原许可证，不改成本项目的文件头；放进独立目录，并在 `OAT.xml` 中登记许可证和路径，同时更新 `NOTICE`。
