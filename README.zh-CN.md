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

## 安装（`v0.1.0` 预览版）

**Windows x64** 与 **Linux x64** 预编译压缩包发布在
[GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases)。

每个压缩包开箱即用，**无需任何 CLI 参数**：内含独立原生可执行文件 `engrave-mcp`、同级
`assets/`（谱面字体、模板与乐器目录）、`soundfonts/FluidR3Mono_GM.sf3`（MIT）以及
`licenses/`。不传参数启动时，服务会自动发现同级 `assets/` 目录并加载
`soundfonts/FluidR3Mono_GM.sf3`。

### Windows x64

1. 从 [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases) 下载
   `engrave-mcp-v0.1.0-windows-x86_64.zip`（可选下载 `SHA256SUMS.txt` 校验哈希）。
2. 解压到固定目录，例如 `C:\Tools\engrave-mcp\`：
   ```powershell
   Expand-Archive -LiteralPath engrave-mcp-v0.1.0-windows-x86_64.zip -DestinationPath C:\Tools\
   ```
3. 验证可执行文件：
   ```powershell
   C:\Tools\engrave-mcp-v0.1.0-windows-x86_64\engrave-mcp.exe --version
   ```

在 Windows 10/11 上，所有第三方 C/C++ 库和工具链运行时均已静态链接，仅依赖系统自带的
Windows 系统 DLL 与 Universal CRT（无需安装 Visual C++ Redistributable）。

### Linux x64

1. 从 [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases) 下载
   `engrave-mcp-v0.1.0-linux-x86_64.tar.gz`（可选下载 `SHA256SUMS.txt` 校验哈希）。
2. 解压到固定目录，例如 `~/.local/share/engrave-mcp/`：
   ```bash
   mkdir -p ~/.local/share/engrave-mcp
   tar -xzf engrave-mcp-v0.1.0-linux-x86_64.tar.gz -C ~/.local/share/engrave-mcp
   ~/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp --version
   ```

- **glibc 兼容性**：Linux 发行版产物使用隔离的 `xclang` 工具链基于 glibc 2.17 sysroot 编译，并在 **Ubuntu 24.04（glibc 2.39+）** 上完成打包与验证。压缩包内的 `manifest.json` 记录了二进制实际要求的最高 `GLIBC_*` 符号版本及打包宿主基线。
- **Linux 系统字体与中文字体**：乐谱符号字体已随 `assets/` 打包；常规文本与中日韩（CJK）歌词/标题使用系统字体。精简 Linux 环境下请安装系统字体包（如 `fonts-dejavu-core`、`fonts-noto-cjk`），或在运行时调用 `runtime(scope: "configure", add_font: "/path/to/font.ttf")` 热加载 `.ttf`/`.otf` 字体文件。

## MCP 客户端配置

使用解压后可执行文件的绝对路径注册服务，**无需额外命令行参数**（仅在需要替换内置
`FluidR3Mono_GM.sf3` 时传入 `--soundfont /path/to/custom.sf2`）。

### Claude Desktop

在 `claude_desktop_config.json`（Windows：`%APPDATA%\Claude\claude_desktop_config.json`；Linux：`~/.config/Claude/claude_desktop_config.json`）中添加 `engrave`：

- **Windows**：
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "C:/Tools/engrave-mcp-v0.1.0-windows-x86_64/engrave-mcp.exe"
      }
    }
  }
  ```
- **Linux**：
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "/home/<user>/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
      }
    }
  }
  ```

### Claude Code

- **Windows（PowerShell）**：
  ```powershell
  claude mcp add engrave -- C:\Tools\engrave-mcp-v0.1.0-windows-x86_64\engrave-mcp.exe
  ```
- **Linux**：
  ```bash
  claude mcp add engrave -- "$HOME/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
  ```

### Cursor

在 `<project>/.cursor/mcp.json`（或全局 `~/.cursor/mcp.json`）中添加 `engrave`：

- **Windows**：
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "C:/Tools/engrave-mcp-v0.1.0-windows-x86_64/engrave-mcp.exe"
      }
    }
  }
  ```
- **Linux**：
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "/home/<user>/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
      }
    }
  }
  ```

### Codex

在 `~/.codex/config.toml` 中添加 `[mcp_servers.engrave]`：

- **Windows**：
  ```toml
  [mcp_servers.engrave]
  command = "C:/Tools/engrave-mcp-v0.1.0-windows-x86_64/engrave-mcp.exe"
  ```
- **Linux**：
  ```toml
  [mcp_servers.engrave]
  command = "/home/<user>/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
  ```

## 能力

- 通过 stdio JSON-RPC 同时支持现代无状态 MCP（`2026-07-28`）与旧版会话 MCP（`2025-11-25` / `2025-06-18`）。
- 打开 MSCZ/MSCX、MusicXML/MXL、MIDI、Guitar Pro（GP1–GP7/GPX/PTB）与 MNX。
- 使用模板或乐器列表创建乐谱，并指定调号（五度圈整数 `-7..7` 或调名字符串如 `"Eb"`、`"F#m"`）、拍号、速度、小节数及可选弱起小节（`pickup`）。
- 用 `score_read` 读取记谱内容（`music`，支持 `pitch_mode`：`concert`/`written`/`both`）、`outline`、`elements`、`properties`、`audio_mix` 和 `styles`；用 `score_layout` 查询排版页/谱表系统（`pages`）、元素边框（`boxes`）、统一校验（`lint`，传 `layout: false` 仅做源数据检查）或与检查点比较（`drift`）。
- `score_edit` 将音乐编辑、属性和样式修改合并为 28 种操作，按执行顺序解析引用。批次默认原子执行，`atomic: false` 可提交成功的前缀，`include_ids: true` 可在计数之外返回 ID。可用命名检查点（`score_checkpoint`）保存、恢复、删除或列出快照。
- 物理小节、谱表、声部、声部组、音符与页码从 1 开始；印刷小节号 `bar` 为 0（弱起）或 1..N；只有请求中的位置（`ops[i]`、`from_op`、`item`）从 0 开始。
- 从**内存中的实时文档**直接导出单份或批量（`outputs[]`）乐谱文件、PDF/PNG/SVG 矢量与栅格页面（目录或单页 `.png`/`.svg`，并自动清理旧 `page-*` 残留文件）、合成音频（WAV/FLAC/Opus/MP3）与排版位置数据，并保证持久化发布。
- 通过 `runtime` 查询能力、目录与操作 schema，或在运行时热加载字体、替换 SoundFont。

## 工具

| 工具               | 作用                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| ------------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `score_open`       | 从 `path` 或 base64 `data` 打开（可带 `format`、`filename_hint`、`strict_ids`）。                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `score_create`     | 用 `template_id`（默认 `Treble_Clef`）或 `template_path` 创建。可用 `parts` 替换模板乐器，并指定 `title`、`subtitle`、`composer`、`lyricist`、`key`（五度圈整数或 `"C"`/`"Eb"`/`"F#m"`）、`meter`、`tempo`、`measures` 和 `pickup`。                                                                                                                                                                                                                                                                                                                |
| `score_read`       | 读取 `music`（默认；`text`/`events`/`both`，支持 `measure` 或印刷 `bar`、`pitch_mode`：`concert`/`written`/`both`，截断时返回 `truncated`/`next_bar`/`next_measure`）、`outline`（可选 `include_ids`）、`elements`、`properties`（`Lyrics` 支持 1 基 `verse` 与 `syllabic` 字符串词元）、`audio_mix`（含已解析 `soundfont`/`bank`/`program`）或 `styles`。                                                                                                                                                                                          |
| `score_layout`     | `pages` 返回页数和谱表系统（含印刷 `first_bar`/`last_bar` 与物理 `first_measure`/`last_measure`），`boxes` 返回元素边框（坐标单位 `1/1200 in` / `units_per_inch: 1200`，除以 4 对应 300 DPI PNG，含 `visible` 与跨度元素边框）及从 1 开始的页码，`lint` 执行统一校验（`layout: false` 仅检查源数据，含 `lyric_on_tied_note`；排版校验含 `lyric_crowding`、`lyric_hyphen_barline_collision`、`tuplet_articulation_collision`、`inter_system_proximity`，并返回结构化 `gap_sp`/`threshold_sp`/`page`/`system`），`drift` 与指定的 `checkpoint` 比较。 |
| `score_edit`       | 同批执行最多 1,024 条音乐与 DOM 操作（`write_phrase` 支持 `replace_tuplets`、`add_lyrics`、`add_mark`、`set_tempo`、`set_key`、`set_mix` 支持按轨 `soundfont`、`generate_excerpts`、`add_spanner`、属性与样式；目标支持 `{owner, role, ordinal?, subordinal?}`）。                                                                                                                                                                                                                                                                                  |
| `score_checkpoint` | 通过 `action`（`save`、`restore`、`drop`、`list`）管理文档命名内存快照；`restore` 可清除中毒状态并推进版本号。                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `score_export`     | 导出单个（`format` + `path` + `options`）或批量 `outputs[]`（`mscz`、`pdf`、`png`、`svg`、`wav`、`flac`、`opus`、`mp3`、位置数据等；`expand_repeats`；WAV/FLAC `bit_depth` 支持 `"float32"`/`"16"`/`"24"`/`"32"`）。MIDI 导出与混音无关（忽略 `set_mix` 的 solo/mute，若存在静音/独奏会附加提示警告）。                                                                                                                                                                                                                                             |
| `score_close`      | 关闭文档、释放其检查点并回收内存。                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| `runtime`          | 查询 `overview`、`templates`、`instruments`、`types`、`type`、`styles`、`ops`（默认返回紧凑索引；传 `op` 或 `include_schemas: true` 查看完整 schema），或在运行时通过 `configure`（或直接传 `add_font`/`soundfonts`）热加载字体与替换有序 `soundfonts` 列表。                                                                                                                                                                                                                                                                                       |

成功结果带 `ok: true`；失败结果带 `ok: false` 与
`error: {code, message, ...}`，并设置 MCP 的 `isError` 标志。生成的工具 schema 见 [engrave_mcp/tools.json](engrave_mcp/tools.json)。

### 读取和编辑乐谱

在 `score_edit`、`score_checkpoint` 或 `score_export` 中将最新版本号以字符串形式传入 `expected_revision`（如 `"1"`）；只读工具（`score_read`、`score_layout`）不接受 `expected_revision`。以全音符为单位的分数时值在 schema 中声明为字符串（如 `"0"`、`"1/4"`、`"3/8"`）。可选参数传 `null` 等同于省略。

在 `score_read`（默认 `mode: "music"`）中，无论是否显式传入 `count`，响应均受 32 KiB 记谱文本预算限制并在完整小节边界截断；截断时响应会标记 `truncated: true`，返回 1 基物理 `next_measure` 以及（当该小节可通过 `bar` 唯一寻址时）印刷 `next_bar`，并在文本摘要末尾附带分页游标。也可用印刷小节号 `bar`（`0` 表示弱起，`1..N` 表示正文）与 `pitch_mode`（`"concert"`、`"written"` 或 `"both"`）。`format: "events"` 在文本中返回印刷优先的一行范围摘要（有弱起偏移时在括号内列出物理小节），事件保存在 `structuredContent` 中。源元素（`score_read(mode: "elements")`）与排版边框（`score_layout(mode: "boxes")`，坐标单位为 `1/1200 in`，除以 4 对应 300 DPI PNG，包含 `visible` 与跨度元素边框）共享同一紧凑 `query` 筛选条件，并自动归一化常见元素类型别名（如 `"lyric"` → `"Lyrics"`）。在 `Lyrics` 上，1 基 `verse` 映射到引擎 0 基 `no`，`syllabic` 支持并回读 `"single"`/`"begin"`/`"middle"`/`"end"`。

`write_phrase` 的 `measure`（或 `bar`）和 `set_mix` 的 `part` 支持执行时的序号、EID 或 `{from_op, item}`。下面的操作在同一批次中插入小节、写入音符和歌词、用十六进制颜色设置力度记号样式并更新标题。调用 `score_edit` 时请加入文档句柄。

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
      "set": { "placement": "below", "color": "#1E40AF" }
    },
    { "op": "set_score_info", "title": "月亮与星星" }
  ]
}
```

音符、和弦、休止、连音、延音线、倚音与 GM 鼓谱均通过 `write_phrase` 写入（`|` 跨小节）；自动流动歌词使用 `add_lyrics`；其余记号使用 `add_mark`（点记号用 `at`，跨度记号用 `start`+`end`；调用 `runtime` 并传入 `scope: "ops"`、`op: "add_mark"` 可查看紧凑 `mark_kinds` 词表与别名）。`set_tempo` 与单实例 `add_mark` 默认覆盖同位置已有记号，传 `stack: true` 可叠加；两者均可通过 `set` 指定位置、偏移、颜色（`"#RRGGBB[AA]"`）与可见性。`set_key` 与 `score_create` 同时接受五度圈整数与调名字符串（如 `"Eb"`、`"F#m"`）。`generate_excerpts` 会在结果中返回 `excerpts_created`（`{id, name, part}`）。音频混音默认参数与按轨 `soundfont` 覆盖请通过 `score_edit` 的 `set_mix` 配置，再用 `score_export` 单份或批量导出 `outputs[]`（MIDI 导出包含全部声部，忽略 `set_mix` 的 solo/mute 并在存在静音/独奏时附加 `MIDI_MIX_IGNORED` 警告；音频渲染会将音色/SoundFont 回退警告写入 `export_warnings`）。在 `write_phrase` 上传入 `replace_tuplets: true` 可直接覆盖已有重叠连音。

以下示例展示调用参数与返回的 `structuredContent`。

```json
{"method":"tools/call","params":{"name":"score_create",
  "arguments":{"parts":["voice","piano"],"key":"Eb","meter":"4/4","pickup":"1/4","title":"Prelude"}}}
{"ok":true,"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1","revision":"1","outline":{"...":"..."},"diagnostics":[]}
```

```json
{"method":"tools/call","params":{"name":"score_export",
  "arguments":{"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1",
    "outputs":[
      {"format":"pdf","path":"C:/Scores/prelude.pdf"},
      {"format":"svg","path":"C:/Scores/prelude-p1.svg","options":{"first_page":1,"last_page":1}}
    ]}}}
{"ok":true,"source_revision":"1","outputs":["..."],
 "artifacts":[{"path":"C:/Scores/prelude.pdf","mime":"application/pdf","size":48213},{"path":"C:/Scores/prelude-p1.svg","mime":"image/svg+xml","size":19402}]}
```

## 配额限制与信任边界

### 生效配额与上限

| 资源项                       | 上限                                                                        |
| ---------------------------- | --------------------------------------------------------------------------- |
| 同时打开文档                 | 16 个文档                                                                   |
| 单文档检查点                 | 每个文档 64 MiB 快照内存                                                    |
| 文档结构规模                 | 64 个声部（parts）、128 条谱表（staves）、4,096 个小节                      |
| 编辑批次（`score_edit`）     | 每批最多 1,024 条操作与 1,024 次小节/框体插入                               |
| 请求行与内联载荷             | 4 MiB JSON-RPC 请求行（stdio 下内联 base64 `data` 实际约 3 MiB 解码上限）   |
| 本地文件输入（`score_open`） | 8 MiB 解码上限（未压缩 `.mscx`/`.musicxml`/`.xml` 本地文件路径上限 64 MiB） |
| 响应行与并发                 | 16 MiB JSON-RPC 响应行；64 个在途调用                                       |
| 导出暂存与超时               | 单文件导出 1 GiB、批量导出暂存 2 GiB（`outputs[]`），默认导出超时 120 秒    |

### 文件系统信任边界

`engrave-mcp` 使用运行该服务的操作系统用户权限直接读写 MCP 客户端传入的本地路径，
**不提供**服务内置文件系统沙箱，也不强制已废弃的 MCP `roots` 边界。处理不可信乐谱文件
或不可信提示词时，请在客户端审批层或操作系统层（容器、受限账户、沙箱）进行隔离。
完整威胁模型与漏洞披露流程见 [SECURITY.md](SECURITY.md)。

## 架构概览

- **单引擎、单 DOM owner 线程 + 后台音频通道。** 乐谱 DOM 操作在单个专用 owner 线程上串行执行（最多同时打开 16 个共享同一引擎的文档，不支持并发编辑同一文档）。音频导出在 owner 线程完成准备后移交到专用的串行后台音频通道合成并编码，期间查询、编辑与 `score_close` 可并发推进；引擎内部的无 DOM 工作线程池并行处理按轨合成、异步音频编码与多页 PNG 编码。
- **内存实时导出。** 导出直接作用于内存中的实时文档，避免保存再打开引起的排版重排，
  并尽可能降低导出延迟。
- **持久化发布。** 输出先写入私有暂存目录并刷盘，再原子重命名到目标位置。多文件
  导出按文件原子发布，并在出错时精确报告哪些文件已发布。
- **协作式取消与看门狗。** 长操作轮询取消标志。在发布开始前取消不会发布任何文件；发布一旦开始，
  迟到的取消仍可能成功完成或报告已发布的文件。若被取消的实时导出持续阻塞，5 秒看门狗定时器到期后
  会等待同步报告交付全程持有的发布锁（未读 stdout 会无限期推迟退出），之后以退出码 70 退出进程，而不是异步强杀线程。

## 范围与非目标

支持范围：Windows 与 Linux 上普通的单用户本地文件系统、普通继承权限、文档规定的路径
语法，以及 MuseScore 4.6 及以后版本的乐谱。

明确的非目标：MuseScore 1.x–4.5 读取器、桌面完整功能同等性、服务内置文件系统沙箱或已废弃的
MCP `roots` 边界强制（工作区隔离由宿主侧 OS 沙箱与客户端工具审批负责）、复杂/受保护的
DACL 与 ACL 合并、SMB 网络共享认证、设备命名空间与超长路径、跨卷或多文件事务发布、
交互式/流式播放。

## 开发者 / 从源码构建

环境要求：Git 与 [Pixi](https://pixi.sh/)（Bazelisk 与隔离的 `xclang` C++23 工具链会自动配置）。支持原生 Windows 与 Linux（不支持 WSL）。

克隆时使用 `--recursive`，或者在安装前初始化引擎子模块：

### Windows（PowerShell）

```powershell
git submodule update --init
pixi install --locked
pixi run --locked python scripts/bootstrap.py --soundfont
pixi run --locked python scripts/prepare.py
pwsh -NoProfile -File scripts/build-native.ps1 -Jobs 12
```

对构建产物运行协议冒烟测试：

```powershell
$env:ENGRAVE_MCP_BINARY    = "$PWD/build/release/engrave-mcp.exe"
$env:ENGRAVE_MCP_RESOURCES = "$PWD/.runtime/assets"
$env:ENGRAVE_MCP_SOUNDFONT = "$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3"
pixi run --locked python tests/integration/test_mcp_smoke.py
```

### Linux（Bash）

```bash
git submodule update --init
pixi install --locked
pixi run --locked python scripts/bootstrap.py --soundfont
pixi run --locked python scripts/prepare.py
bash scripts/build-native.sh -j 12
```

对构建产物运行协议冒烟测试：

```bash
ENGRAVE_MCP_BINARY="$PWD/build/release/engrave-mcp" \
ENGRAVE_MCP_RESOURCES="$PWD/.runtime/assets" \
ENGRAVE_MCP_SOUNDFONT="$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3" \
pixi run --locked python tests/integration/test_mcp_smoke.py
```

### 日常开发工作流

- **日常开发构建**：使用 `scripts/bbuild.py --profile <release|dist|debug|releasedbg|asan|tsan> -j 12 build engrave_mcp`（输出到 `build/<profile>`，共享缓存在 `build/.bazel_repo_cache` 与 `build/.bazel_disk_cache`；`tsan` 仅支持 Linux/macOS）。`scripts/build-native.ps1` 与 `scripts/build-native.sh` 会重置 `vendor/engrave`，仅在固定引擎提交上做干净构建时使用。
- **手动启动开发构建**：需显式传入 `--resources .runtime/assets`（`--soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3` 可选）。
- **验收测试道**：使用 `tests/run_lanes.py`（自动构建所需目标；`--no-build` 跳过构建，`--profile` 选择 `build/<profile>`，`--list-lanes` 打印调度列表），并将 `--output` 指向 `notes/runs/<name>`。
- 格式化、静态检查、schema 重新生成与 PR 规范请参见 [CONTRIBUTING.md](CONTRIBUTING.md)。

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

## 文档与法律信息

- [English README](README.md)
- [更新日志](CHANGELOG.md)
- [贡献指南](CONTRIBUTING.md)
- [安全政策](SECURITY.md)
- [许可证（GPL-3.0-only）](LICENSE) · [声明（NOTICE）](NOTICE) · [第三方许可证](licenses/README.md)
