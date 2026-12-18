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

  <p>为 Agent 提供原生音乐制谱与音频合成能力</p>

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

我们 fork 了 MuseScore 并进行了大量重构，构建了一个轻量高效的核心制谱引擎 [Engrave](https://github.com/engrave-music/engrave)，并在其基础上开发了 `engrave-mcp`，让 LLM Agent 能够直接调用专业的乐谱排版与音频合成能力。

## 核心特性

- **从 MuseScore 继承的专业制谱能力**：保留了 MuseScore 的核心制谱功能，包括复杂的乐谱布局、多声部处理和丰富的音乐符号支持，双向兼容使用 MuseScore 编写的乐谱。
- **面向 Agent 的闭环工作流**：用紧凑的短语语法（`write_phrase`）原子化批量编辑，用内存检查点随时回滚试错，还能运行内置的排版碰撞检查并直接渲染 PNG/SVG/PDF 供视觉自检。
- **内置音频合成与混音**：基于 FluidSynth 与 Muse Reverb DSP，支持分轨音量、声像、静音与独奏；支持在运行时动态更换自定义音色库（`.sf2`/`.sf3`）与字体（`.ttf`/`.otf`）。
- **完整的 MCP 协议支持**：同时兼容无状态模式（`2026-07-28`）与会话模式（`2025-11-25` / `2025-06-18`）。
- **完全重写的原生架构**：基于 [xclang](https://github.com/clice-io/xclang) 与自有的模块化基础库 [loia](https://github.com/engrave-music/loia)，不依赖 STL。完全基于 C++23 模块构建，剥离了 MuseScore 本体的 Qt、异常和 RTTI 等依赖，使二进制更小、性能更高、编译更快。

## 支持格式

| 方向     | 格式                                                                                                                                   |
| -------- | -------------------------------------------------------------------------------------------------------------------------------------- |
| **导入** | MuseScore（`.mscz` / `.mscx`，4.60+）、MusicXML / MXL、MIDI、Guitar Pro（GP1–GP7、GPX、PTB）、W3C MNX                                  |
| **导出** | MuseScore（`.mscz` / `.mscx`）、MusicXML / MXL、MIDI、PDF、PNG（36–1200 DPI）、SVG、音频（WAV、FLAC、Opus、MP3）、排版位置数据（JSON） |

> [!NOTE]
> 不支持 MuseScore 4.60 以下的格式；包含内嵌图片的 MSCZ 与 MusicXML 输入会被拒绝。

## 安装

**Windows x64** 与 **Linux x64** 预编译压缩包发布在 [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases)（目前因缺少 Mac 设备暂未提供 macOS 支持，欢迎有 Mac 环境的开发者一起贡献）。

压缩包自带基础音源，开箱即用，**无需任何启动参数**。

### Windows x64

1. 从 [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases) 下载 Windows 压缩包（`engrave-mcp-<version>-windows-x86_64.zip`）。
2. 解压到固定目录，例如 `C:\Tools\`：
   ```powershell
   Expand-Archive -LiteralPath engrave-mcp-<version>-windows-x86_64.zip -DestinationPath C:\Tools\
   ```
3. 验证可执行文件：
   ```powershell
   C:\Tools\engrave-mcp-<version>-windows-x86_64\engrave-mcp.exe --version
   ```

所有第三方 C/C++ 库和工具链运行时均已静态链接，Windows 10/11 仅依赖系统自带 DLL 与 Universal CRT，无需安装 Visual C++ Redistributable。

### Linux x64

1. 从 [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases) 下载 Linux 压缩包（`engrave-mcp-<version>-linux-x86_64.tar.gz`）。
2. 解压到固定目录，例如 `~/.local/share/engrave-mcp/`：
   ```bash
   mkdir -p ~/.local/share/engrave-mcp
   tar -xzf engrave-mcp-<version>-linux-x86_64.tar.gz -C ~/.local/share/engrave-mcp
   ~/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp --version
   ```

- **glibc 兼容性**：使用隔离的 `xclang` 工具链基于 glibc 2.17 sysroot 编译，并在 Ubuntu 24.04（glibc 2.39+）上验证打包。压缩包内的 `manifest.json` 记录了具体的 `GLIBC_*` 符号基线。
- **系统字体与中文字体**：乐谱符号字体已内置在 `assets/` 中；歌词与中文标题使用系统字体，精简 Linux 环境下可安装系统字体包（如 `fonts-dejavu-core`、`fonts-noto-cjk`），也可由 Agent 在运行时按需加载 `.ttf`/`.otf` 字体。

## MCP 客户端配置

在客户端中填写可执行文件的绝对路径即可，**无需额外参数**。

<details>
<summary><strong>Claude Desktop</strong></summary>

在 `%APPDATA%\Claude\claude_desktop_config.json`（Windows）中添加 `engrave`：

```json
{
  "mcpServers": {
    "engrave": {
      "command": "C:/Tools/engrave-mcp-<version>-windows-x86_64/engrave-mcp.exe"
    }
  }
}
```

</details>

<details>
<summary><strong>Claude Code</strong></summary>

- **Windows（PowerShell）**：
  ```powershell
  claude mcp add engrave -- C:\Tools\engrave-mcp-<version>-windows-x86_64\engrave-mcp.exe
  ```
- **Linux**：
  ```bash
  claude mcp add engrave -- "$HOME/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp"
  ```

</details>

<details>
<summary><strong>Cursor</strong></summary>

在 `<project>/.cursor/mcp.json`（或全局 `~/.cursor/mcp.json`）中添加：

- **Windows**：
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "C:/Tools/engrave-mcp-<version>-windows-x86_64/engrave-mcp.exe"
      }
    }
  }
  ```
- **Linux**：
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "/home/<user>/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp"
      }
    }
  }
  ```

</details>

<details>
<summary><strong>Codex</strong></summary>

在 `~/.codex/config.toml` 中添加 `[mcp_servers.engrave]`：

- **Windows**：
  ```toml
  [mcp_servers.engrave]
  command = "C:/Tools/engrave-mcp-<version>-windows-x86_64/engrave-mcp.exe"
  ```
- **Linux**：
  ```toml
  [mcp_servers.engrave]
  command = "/home/<user>/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp"
  ```

</details>

## MCP 工具集

`engrave-mcp` 提供以下工具：

| 工具               | 作用                                                                                                                    |
| ------------------ | ----------------------------------------------------------------------------------------------------------------------- |
| `score_open`       | 从本地路径或内联 base64 数据打开乐谱。                                                                                  |
| `score_create`     | 基于模板或乐器列表新建乐谱，可指定调号、拍号、速度、小节数和弱起小节。                                                  |
| `score_read`       | 读取乐谱内容（`music`，支持实音/记谱音）、结构大纲（`outline`）、元素、属性、混音与样式。                               |
| `score_layout`     | 查询分页与谱表系统（`pages`）、元素边框（`boxes`）、源数据与排版碰撞检查（`lint`），或与检查点对比版面变化（`drift`）。 |
| `score_edit`       | 在一次原子事务中批量执行音乐、版面、属性、样式与混音编辑。                                                              |
| `score_checkpoint` | 保存、恢复、删除或列出内存检查点，方便安全试错与回滚。                                                                  |
| `score_export`     | 直接从内存文档单份或批量（`outputs[]`）导出乐谱文件、PDF/PNG/SVG 页面、合成音频或位置数据。                             |
| `score_close`      | 关闭文档，释放其检查点与内存。                                                                                          |
| `runtime`          | 查询模板、乐器、类型、样式与操作 schema，或在运行时热加载字体和音色库。                                                 |

完整的工具 schema 定义在 [engrave_mcp/tools.json](engrave_mcp/tools.json)。

## 从源码构建

环境依赖：Git 与 [Pixi](https://pixi.sh/)（Bazelisk 与隔离的 Clang 23 `xclang` 工具链等会自动安装）。支持 Windows 与 Linux。

### Windows（PowerShell）

```powershell
git submodule update --init
pixi install --locked
pixi run --locked python scripts/bootstrap.py --soundfont
pixi run --locked python scripts/prepare.py
pwsh -NoProfile -File scripts/build-native.ps1 -Jobs 12
```

运行烟测以验证构建：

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

运行烟测以验证构建：

```bash
ENGRAVE_MCP_BINARY="$PWD/build/release/engrave-mcp" \
ENGRAVE_MCP_RESOURCES="$PWD/.runtime/assets" \
ENGRAVE_MCP_SOUNDFONT="$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3" \
pixi run --locked python tests/integration/test_mcp_smoke.py
```

日常开发构建（`scripts/bbuild.py`）、测试集（`tests/run_lanes.py`）、格式化、静态检查与重新生成 `engrave_mcp/tools.json` 请参阅 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 文档与许可证

- [English README](README.md)
- [更新日志](CHANGELOG.md)
- [贡献指南](CONTRIBUTING.md)
- [安全政策](SECURITY.md)
- [许可证（GPL-3.0-only）](LICENSE) · [声明（NOTICE）](NOTICE) · [第三方许可证](licenses/README.md)
