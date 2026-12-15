<div align="center">
  <picture>
    <source
      media="(prefers-color-scheme: dark)"
      srcset="https://raw.githubusercontent.com/engrave-music/.github/main/assets/logo/engrave-music-dark-framed.svg"
    />
    <source
      media="(prefers-color-scheme: light)"
      srcset="https://raw.githubusercontent.com/engrave-music/.github/main/assets/logo/engrave-music-light-framed.svg"
    />
    <img
      alt="engrave-mcp"
      src="https://raw.githubusercontent.com/engrave-music/.github/main/assets/logo/engrave-music-light-framed.svg"
      width="128"
    />
  </picture>

  <h1>engrave-mcp</h1>

  <p>面向 LLM Agent 的原生 C++23 音乐制谱与音频合成 MCP 服务。</p>

  <p>
    <a href="https://github.com/engrave-music/engrave-mcp/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/engrave-music/engrave-mcp/actions/workflows/ci.yml/badge.svg" /></a>
    <a href="LICENSE"><img alt="License: GPL-3.0-only" src="https://img.shields.io/badge/License-GPL--3.0--only-blue.svg" /></a>
    <img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-00599C.svg" />
    <img alt="Bazel" src="https://img.shields.io/badge/Build-Bazel-43A047.svg" />
    <img alt="MCP: 2026-07-28 & 2025-11-25" src="https://img.shields.io/badge/MCP-2026--07--28%20%26%202025--11--25-7C3AED.svg" />
    <img alt="Platform: Windows | Linux" src="https://img.shields.io/badge/Platform-Windows%20%7C%20Linux-555555.svg" />
  </p>

  <p>
    <a href="README.md">English</a> · <strong>简体中文</strong>
  </p>
</div>

`engrave-mcp` 是一个原生 C++ MCP 服务，为 LLM Agent 提供真正的制谱引擎：通过
stdio JSON-RPC 创建、查询、编辑、排版并导出乐谱。

引擎是 **engrave**，即 MuseScore 5.0 核心的固定硬分叉
（[github.com/engrave-music/engrave](https://github.com/engrave-music/engrave)，以子模块
`vendor/engrave` 引入），直接编译为独立原生 C++ 二进制。运行时不需要 Node.js、WASM，
也不需要安装桌面版 MuseScore。

目标是互操作，而不是历史兼容：Agent 制作的乐谱要能在 MuseScore 中打开并继续编辑，
MuseScore 的乐谱也要能被 Agent 打开并继续编辑。读取器接受 MuseScore 4.60 至 5.00 格式的乐谱，
高于 5.00 或低于 4.60 的版本均会被拒绝。包含内嵌图像的 MSCZ 与 MusicXML 输入会被拒绝。
默认 MSCZ 写入 5.00 格式；需要与 MuseScore 4.x 互通时，可在文档规定的子集内使用面向 MuseScore 4.7.0–4.7.6 的有界 4.70 写入器。

## 能力

- 通过 stdio JSON-RPC 同时支持现代无状态 MCP（`2026-07-28`）与旧版会话 MCP（`2025-11-25` / `2025-06-18`）。
- 打开 MSCZ/MSCX、MusicXML/MXL、MIDI、Guitar Pro（GP1–GP7/GPX/PTB）与 MNX。
- 使用模板或乐器列表创建乐谱，并指定调号、拍号、速度和小节数。
- 用 `score_read_music` 读取乐谱内容，`score_query` 查询源数据且不触发布局，`score_layout` 查询排版结果或与检查点比较。
- `score_edit` 将音乐编辑、属性和样式修改合并为 34 种操作，按执行顺序解析引用。批次默认原子执行，`atomic: false` 可提交成功的前缀，`include_ids: true` 可在计数之外返回 ID。可用命名检查点回滚。
- 小节、谱表、声部、声部组、音符与页码从 1 开始；只有请求中的位置（`ops[i]`、`from_op`、`item`）从 0 开始。
- 从**内存中的实时文档**直接导出乐谱文件、PDF/PNG/SVG 矢量与栅格页面、合成音频
  （WAV/FLAC/Opus/MP3）与排版位置数据，并保证持久化发布。
- 运行时热加载字体、替换 SoundFont（`runtime_configure`）。

## 快速开始（Windows）

环境要求：Git 与 [Pixi](https://pixi.sh/)（Bazelisk 与隔离的 `xclang` C++23 工具链会自动配置）。

克隆时使用 `--recursive`，或者在安装前初始化引擎子模块：

```powershell
git submodule update --init
pixi install --locked
pixi run python scripts/bootstrap.py --soundfont
pixi run python scripts/prepare.py
pwsh -NoProfile -File scripts/build-native.ps1 -Jobs 12
```

对构建产物运行协议冒烟测试：

```powershell
$env:ENGRAVE_MCP_BINARY   = "$PWD/build/release/engrave-mcp.exe"
$env:ENGRAVE_MCP_RESOURCES = "$PWD/.runtime/assets"
$env:ENGRAVE_MCP_SOUNDFONT = "$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3"
pixi run python tests/integration/test_mcp_smoke.py
```

手动启动开发构建产物时需显式传入资源目录；`--soundfont` 可选：

```powershell
build/release/engrave-mcp.exe --resources .runtime/assets `
  --soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3
```

打包后的产物会自动查找同级的 `assets/` 目录：

- **日常开发构建**：使用 `scripts/bbuild.py --profile <release|dist|debug|releasedbg|asan|tsan> -j 12 build engrave_mcp`（输出到 `build/<profile>`，共享缓存在 `build/.bazel_repo_cache` 与 `build/.bazel_disk_cache`；`tsan` 仅支持 Linux/macOS）。`scripts/build-native.ps1` 与 `scripts/build-native.sh` 会重置 `vendor/engrave`，仅在固定引擎提交上做干净构建时使用。
- **验收测试道**：使用 `tests/run_lanes.py`（自动构建所需目标；`--no-build` 跳过构建，`--profile` 选择 `build/<profile>`，`--list-lanes` 打印调度列表），并将 `--output` 指向 `notes/runs/<name>`。

## 工具

| 工具                 | 作用                                                                                                                                                             |
| -------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `score_open`         | 从 `path` 或 base64 `data` 打开（可带 `format`、`filename_hint`、`strict_ids`）。                                                                                |
| `score_create`       | 用 `template_id` 或 `template_path` 创建。可用 `parts` 替换模板乐器，并指定 `title`、`subtitle`、`composer`、`lyricist`、`key`、`meter`、`tempo` 和 `measures`。 |
| `score_close`        | 关闭文档并释放内存。                                                                                                                                             |
| `score_outline`      | 标题/元数据、声部、小节、拍号调号、页数、版本号。                                                                                                                |
| `score_query`        | `elements`、`properties`、`describe`（传入 `type` 查询属性修改类别）、`audio_mix`（含音轨列表）和仅检查源数据的 `lint`。                                         |
| `score_layout`       | `pages` 返回页数和谱表系统，`boxes` 返回元素边框及从 1 开始的页码，`lint` 同时检查排版与源数据，`drift` 与指定的 `checkpoint` 比较。                             |
| `score_read_music`   | 从 `measure` 开始读取 `text`、`events` 或 `both`。可选 `count`、`staves`、`voices`、`excerpt` 和 `include_ids`。                                                 |
| `score_edit`         | 同批执行最多 1,024 条音乐与 DOM 操作。属性目标可用 `{owner, role, ordinal?, subordinal?}` 指定子元素。                                                           |
| `score_export`       | 将指定 `format`（`mscz`、`pdf`、`png`、`svg`、`wav`、`flac`、`opus`、`mp3`、位置数据等）导出到 `path`。                                                          |
| `runtime_info`       | 查询能力、配额与目录（`scope`：`overview`、`templates`、`instruments`、`types`、`type`、`styles`、`ops`）。                                                      |
| `runtime_configure`  | 运行时热加载字体（`add_font`）和/或替换有序 `soundfonts` 列表。                                                                                                  |
| `checkpoint`         | 保存文档的命名内存快照。                                                                                                                                         |
| `restore_checkpoint` | 恢复命名快照，并清除中毒状态。                                                                                                                                   |
| `drop_checkpoint`    | 删除命名快照。                                                                                                                                                   |

成功结果带 `ok: true`；失败结果带 `ok: false` 与
`error: {code, message, ...}`，并设置 MCP 的 `isError` 标志。生成的工具 schema 见 [engrave_mcp/tools.json](engrave_mcp/tools.json)。

### 读取和编辑乐谱

`expected_revision` 可传整数或十进制字符串，返回的版本号为十进制字符串。可选参数传 `null` 等同于省略。以全音符为单位的时值可传整数或 `"0"`、`"3/8"` 等字符串。

省略 `count` 时，按 32 KiB 的记谱文本预算读取完整小节。将返回的 `next_measure` 作为下一次的 `measure` 继续读取。`format: "events"` 仅返回一行范围摘要，事件保存在 `structuredContent` 中。源元素与排版边框使用相同的 `query` 筛选条件。两个查询工具均为只读，漂移比较不会改写检查点。

`write_phrase` 的 `measure` 和 `set_mix` 的 `part` 支持执行时的序号、EID 或 `{from_op, item}`。下面的操作在同一批次中插入小节、写入音符和歌词、设置力度记号样式并更新标题。调用 `score_edit` 时请加入文档句柄。

```json
{
  "ops": [
    { "op": "insert_measures", "before": 1, "count": 1 },
    {
      "op": "write_phrase",
      "lanes": [
        { "measure": { "from_op": 0, "item": 0 }, "content": "C4 D4 E4 F4 |" }
      ]
    },
    { "op": "add_lyrics", "at": { "measure": 1 }, "text": "Hel-lo _" },
    {
      "op": "add_mark",
      "type": "dynamic",
      "at": { "measure": 1 },
      "value": "mf",
      "set": { "placement": "below" }
    },
    { "op": "set_score_info", "title": "月亮与星星" }
  ]
}
```

`add_mark` 使用与事件读回相同的类型名，如 `ornament`、`slur`、`hairpin` 和 `text_line`。单个歌词记号用 `melisma` 表示延音时值。自定义力度用 `custom_text`，可搭配 `value: "other-dynamics"`。`add_mark` 和 `set_tempo` 均可通过 `set` 指定位置、偏移、颜色与可见性。用 `set_score_info` 写入纯 Unicode 文本。

以下示例展示调用参数与返回的 `structuredContent`。

```json
{"method":"tools/call","params":{"name":"score_create",
  "arguments":{"template_id":"Treble_Clef","title":"Prelude"}}}
{"ok":true,"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1","revision":"1","outline":{"...":"..."},"diagnostics":[]}
```

```json
{"method":"tools/call","params":{"name":"score_export",
  "arguments":{"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1",
    "format":"pdf","path":"C:/Scores/prelude.pdf"}}}
{"ok":true,"source_revision":"1",
 "artifacts":[{"path":"C:/Scores/prelude.pdf","mime":"application/pdf","size":48213}]}
```

## 客户端配置

打包后（例如输出到 `artifacts/windows-next`），在客户端配置中使用绝对路径注册服务。
打包产物会自动发现同级 `assets/` 目录；如果打包时一并包含了 `soundfonts/FluidR3Mono_GM.sf3`，
也会自动加载该文件（未打包该 SoundFont 或需使用其他 SoundFont 时，请传 `--soundfont`
或调用 `runtime_configure`）：

```json
{
  "mcpServers": {
    "engrave-mcp": {
      "command": "C:/path/to/engrave-mcp/artifacts/windows-next/engrave-mcp.exe"
    }
  }
}
```

在 Windows 10/11 上，打包后的二进制文件已静态链接所有第三方 C/C++ 库和 C++ 运行时，仅依赖系统自带的 Windows 系统库与 Universal CRT（无需额外安装 Visual C++ Redistributable）。

## 架构概览

- **单引擎、单 DOM owner 线程 + 后台音频通道。** 乐谱 DOM 操作在单个专用 owner 线程上串行执行（最多同时打开 16 个共享同一引擎的文档，不支持并发编辑同一文档）。音频导出在 owner 线程完成准备后移交到专用的串行后台音频通道合成并编码，期间查询、编辑与 `score_close` 可并发推进；引擎内部的无 DOM 工作线程池并行处理按轨合成、异步音频编码与多页 PNG 编码。
- **内存实时导出。** 导出直接作用于内存中的实时文档，避免保存再打开引起的排版重排，
  并尽可能降低导出延迟。
- **持久化发布。** 输出先写入私有暂存目录并刷盘，再原子重命名到目标位置。多文件
  导出按文件原子发布，并在出错时精确报告哪些文件已发布。
- **协作式取消与看门狗。** 长操作轮询取消标志。在发布开始前取消不会发布任何文件；发布一旦开始，
  迟到的取消仍可能成功完成或报告已发布的文件。若被取消的实时导出持续阻塞，5 秒看门狗定时器到期后
  会等待同步报告交付全程持有的发布锁（未读 stdout 会无限期推迟退出），之后以退出码 70 退出进程，而不是异步强杀线程。
- **明确的配额限制。** 请求行 4 MiB、64 个在途调用、响应 16 MiB 上限、导出预算 1 GiB、
  解码输入上限 8 MiB（未压缩 `.mscx`/`.musicxml`/`.xml` 本地文件路径上限 64 MiB）、最多 16 个打开文档。

## 范围与非目标

支持范围：Windows 与 Linux 上普通的单用户本地文件系统、普通继承权限、文档规定的路径
语法，以及 MuseScore 4.6 及以后版本的乐谱。

明确的非目标：MuseScore 1.x–4.5 读取器、桌面完整功能同等性、服务内置文件系统沙箱或已废弃的
MCP `roots` 边界强制（工作区隔离由宿主侧 OS 沙箱与客户端工具审批负责）、复杂/受保护的
DACL 与 ACL 合并、SMB 网络共享认证、设备命名空间与超长路径、跨卷或多文件事务发布、
交互式/流式播放。

## 仓库结构

```
engrave_mcp/     MCP 传输、工具注册表、JSON 编解码、实时导出、发布
vendor/engrave/  固定的 engrave 引擎（子模块，按提交固定）
licenses/        打包时随产物分发的第三方与运行时许可证声明
MODULE.bazel     Bzlmod 依赖与 xclang 工具链配置
BUILD.bazel      宿主构建目标；从 vendor/engrave 引入 @engrave
clice.toml       宿主与引擎共享的编辑器、格式化与静态检查配置
scripts/         引导、Bazel 构建封装、打包等开发工具
tests/           验收测试道、集成测试、支持库、性能基准、测试数据
```

## 文档索引

- [English README](README.md)
