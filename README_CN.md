# hoi4-plugin

[English](README.md) | **简体中文**

面向 **《钢铁雄心 IV》（Hearts of Iron IV）** 的 Windows x64 原生扩展插件（**GNU GPL v3.0** 协议）：提供 64 位脚本变量与持久化数组、自定义 Effect / Trigger 注册接口、摄像机高度与游戏日期控制、成就兼容支持，以及独立进程的外部调试控制台。

## 主要功能

- **跨机型引擎性能优化与实时剖析**：零玩法改动的通用底层优化，自动适配 Intel 大小核、AMD 单/双 CCD 及 X3D、笔记本与台式机——包含物理核线程对齐、自适应工作线程微自旋、无锁每线程 Slab 内存分配器、5 速帧率休眠与 DXGI 垂直同步自适应解除（暂停/菜单/1–4 速自动保持原版上限与 VSync）、日志后台异步批量写盘、非对称 CPU 主线程核心营救、后期稀疏集合 O(1) 加速路径、可选 5 速无操作渲染节拍（`perf_render_pace`），以及实时帧耗时与采样剖析命令（`perf_status` / `perf_report` / `perf_sample`）；自动检测第三方加速插件 `HOI4-Perf-Accelerator`（`plugins\hoi4_perf_accel.dll`）并和平退让重叠性能钩子、完整保留 Mod 扩展平台与异步日志功能；启动参数 `-no_perf` 可全部关闭，`-no_perf_coexist` 可手动关闭自动退让。
- **子插件宿主平台与单头文件 C SDK（`include/hoi4_plugin_sdk.h`）**：基于稳定版本化 C ABI（`Hoi4HostApiV1`）支持最多 256 个外部子插件与各 4096 槽位自定义指令 / Effect / Trigger，同时支持单值与 `{ var = ... value = ... }` 大括号块语法、异常熔断隔离、`plugins.ini` 开关、实时帧耗时与热点剖析（`prof`），并开放 6 组版本化服务接口（`hoi4.camera.v1`、`hoi4.date.v1`、`hoi4.var64.v1`、`hoi4.world_read.v1`、`hoi4.profiler.v1`、`hoi4.defines.v1`）。
- **全量 Define 实时热修改与存档持久化**：启动自动索引全部 `common/defines/*.lua` 参数（4,490 项），提供控制台指令（`defines_status` / `search_defines` / `get_define` / `set_define` / `add_define` / `reset_define` / `reset_all_defines` / `export_cold_defines`）、Mod 脚本 Effect/Trigger（`set_define` / `add_to_define` / `reset_define` / `check_define`）及 `hoi4.defines.v1` 接口；自动标注并导出无法热生效/未使用项至 `reports/cold_defines.txt`（`.json`），全部修改自动随 `.hoi4` 存档保存并在读档时自动恢复、开新局自动还原默认值。
- **64 位脚本数值系统（`variable64` 与 `Array64`）**：提供 64 位标量变量 Effect（7 个）与带日志持久化保护的显式数组（10 个 Effect + 1 个 Trigger），避免脚本大数运算溢出。
- **自定义 Effect / Trigger 注册接口**：提供简洁的 C 宏与注册 API，便于 Mod 或原生扩展新增自定义脚本效果、布尔/数值/变量触发器与提示文本。
- **摄像机高度与游戏日期控制**：同时提供脚本 Effect 与控制台指令，支持平滑调整镜头高度及上下限、直接设置或增减游戏日期并刷新界面。
- **外部调试控制台（`hoi4_debug_console.exe`）**：独立进程原生暗色窗口，与 `hoi4.exe` 共用图标与 Windows 任务栏归组（不再归类到微软控制台 / Windows Terminal），支持 `-out_console` 随游戏自动拉起、实时彩色日志、命令执行、只读 Tab 自动补全与 `<指令> -help_this` 只读帮助查询（多人模式自动禁用执行）。
- **成就兼容**：保留原版游戏成就判定条件（不自动解锁或赠送成就），并提供状态查询指令。
- **按版本 SHA-256 校验与安全关断（`bindings/`）**：按 `hoi4.exe` 的 SHA-256 加载版本配置；遇到未识别或未启用的游戏版本时安全关闭对应模块，不以失配配置强行运行。

## 目录结构

| 路径 | 说明 |
|---|---|
| `src/carrier/` | 载体 DLL（`D3DCOMPILER_47.dll`），动态代理系统目录原版 `D3DCOMPILER_47.dll`（29 项导出、免重命名原游戏文件）并加载主插件 |
| `src/plugin/` | 主插件 DLL（`hoi4_mod_plugin.dll`）与各 C/C++ 功能模块 |
| `src/debug_console/` | 独立进程外部调试控制台（`hoi4_debug_console.exe`） |
| `include/` | 面向外部子插件的单头文件公开 C SDK（`hoi4_plugin_sdk.h`，ABI v1） |
| `examples/sample_plugin/` | 供第三方参考的最小外部子插件模板（`sample_plugin.dll`；64 位数学与世界状态查询已默认内置于主插件） |
| `bindings/` | 按游戏版本 SHA-256 命名的配置资料（`.profile`、`.registry`、`.symbols`） |
| `dist/` | 预编译即用版 `Release\|x64` 静态运行库（`/MT`）产物（`D3DCOMPILER_47.dll`、`hoi4_mod_plugin.dll`、`hoi4_debug_console.exe`）与 `bindings/`（不纳入 Git，可直接用于发布或部署） |
| `docs/` | 面向玩家、Mod 作者与 C/C++ 扩展开发者的接口文档 |
| `Directory.Build.props` | 统一 MSBuild 属性（Windows SDK `10.0`、静态 `/MT`、安全链接选项） |
| `hoi4-plugin.sln` | Visual Studio 2022（`v143`，x64）解决方案文件 |
| `LICENSE` | GNU General Public License v3.0 协议全文 |

## 支持的游戏版本

| HOI4 版本 | `hoi4.exe` SHA-256 | 配置状态 |
|---|---|---|
| **1.19.3** | `7dc947be34970da1e1c787bcddbe7f62b610ff258aebf8f06aa8b348f3a031d5` | 已启用并验证（`approve.*=1`） |
| **1.20.1.0** | `b6eac19f0ebf966a2bf2025c0fd1baa187468e4078ad15bcfbb712a26f65e432` | 已启用并验证（`approve.*=1`） |
| **1.20.2.0** | `7c0be4eabf7dff4b9f0196850587325668f383180ae27a6d50623ce307683ecf` | 已启用并验证（`approve.*=1`） |

> 游戏版本更新后需同步更新 `<HOI4_ROOT>\hoi4-plugin\bindings\`（或 `<HOI4_ROOT>\hoi4plugins\bindings\`）下的对应 SHA-256 配置。

## 快速安装（预编译 Release）

1. 完全退出《钢铁雄心 IV》（切勿在游戏运行时覆盖 DLL）。
2. 前往 [GitHub Releases](https://github.com/a212075116/hoi4-plugin/releases/latest) 下载 `hoi4-plugin-v<version>-win64.zip`，直接解压到游戏根目录 `<HOI4_ROOT>\`（`hoi4.exe` 所在目录，无需修改或重命名任何原版游戏文件）。
   - 如使用本地编译的 `dist\` 目录部署，可将 `dist\D3DCOMPILER_47.dll`、`dist\hoi4_mod_plugin.dll`、`dist\hoi4_debug_console.exe` 复制到 `<HOI4_ROOT>\`，并将 `dist\bindings\` 复制到 `<HOI4_ROOT>\hoi4-plugin\bindings\`（插件优先读取 `hoi4-plugin\bindings\`，若不存在则回退读取 `hoi4plugins\bindings\`）。
3. 正常启动游戏即可（在 Steam 或快捷方式启动参数中添加 `-out_console` 可随游戏自动弹出外部控制台窗口）；运行期模块状态输出至 `<HOI4_ROOT>\hoi4plugin_function_log.log`，载体与插件日志自动输出至 `<HOI4_ROOT>\reports\mod_loader.log`。

## 从源码构建

构建环境：Visual Studio 2022（`v143` 工具集含 MASM）、Windows 10/11 SDK（`10.0`）、x64。全部产物静态链接运行库（`/MT`），不依赖外部 VC++ Redistributable。

```bat
msbuild hoi4-plugin.sln /p:Configuration=Release /p:Platform=x64
```

构建产物输出至 `build\Release\`（`D3DCOMPILER_47.dll`、`hoi4_mod_plugin.dll`、`hoi4_debug_console.exe`）。

## 接口文档

- [子插件平台与 SDK 开发指南](docs/subplugin-sdk.md) — 使用 `include/hoi4_plugin_sdk.h` 开发、构建与部署外部子插件
- [脚本 Effect 与 Trigger 参考](docs/script-effects-and-triggers.md) — `variable64`、`Array64`、摄像机与日期 Effect，以及自定义 Trigger 用法
- [外部控制台与游戏内指令](docs/console-and-commands.md) — `hoi4_debug_console.exe` 命令行参数、交互斜杠指令与全部游戏内控制台指令
- [原生 C/C++ 扩展接口](docs/native-extension-api.md) — 注册自定义控制台指令、脚本 Effect、脚本 Trigger 及版本配置加载规范

## 使用边界与安全说明

- **单人定位**：多人对局中自动禁用外部控制台指令执行。
- **成就边界**：成就兼容仅保留原版机制判断，不提供批量解锁或绕过条件功能。
- **进程生命周期**：插件服务启动成功后随游戏进程存活，不支持运行期热卸载。

## 开源协议与第三方组件

- 本项目遵循 **GNU General Public License v3.0（GPL-3.0）** 开源，完整条款见 [LICENSE](LICENSE)。
- 源码包含第三方库 **MinHook**（`src/plugin/SDK_RVA/minihook/`），遵循 BSD 2-Clause 协议（详见 `src/plugin/SDK_RVA/minihook/LICENSE.txt`）。
