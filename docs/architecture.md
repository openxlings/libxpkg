# 架构文档

> mcpplibs/libxpkg 项目架构与设计说明

## 概述

`mcpplibs/libxpkg` 是 **xpkg 包描述规范的 C++23 标准库（参考实现）**。它提供若干独立的 C++23 模块，让任何 C++ 工具都能读取、操作和执行 xpkg 格式的包及索引，而无需依赖 xlings 本身。

## 模块概览

libxpkg 由按依赖分层的子模块组成，并提供聚合 target `xpkg` 一次引入全部模块：

```
xpkg (聚合 target)         ← add_deps("xpkg") 引入以下全部模块
├── mcpplibs.xpkg          ← 纯 C++ 数据模型，零外部依赖
├── mcpplibs.xpkg.format   ← 依赖 model；文件的格式与启动它的词，纯函数
├── mcpplibs.xpkg.platform ← 依赖 model、format；平台的顺序与选择，纯函数
├── mcpplibs.xpkg.loader   ← 依赖 model + lua 库；解析 .lua 文件
├── mcpplibs.xpkg.index    ← 依赖 model；纯 C++ 索引操作
├── mcpplibs.xpkg.executor ← 依赖 model + shell + lua 库；执行钩子
└── mcpplibs.xpkg.shell    ← 依赖 lua 库；经 shell 运行一行命令的唯一函数
```

### 依赖关系

```mermaid
graph TD
    subgraph aggregateLayer [聚合层]
        X["xpkg<br/>(phony target)"]
    end

    subgraph modelLayer [数据模型层]
        M["mcpplibs.xpkg<br/>src/xpkg.cppm"]
    end

    subgraph operationLayer [操作层]
        L["mcpplibs.xpkg.loader<br/>src/xpkg-loader.cppm"]
        I["mcpplibs.xpkg.index<br/>src/xpkg-index.cppm"]
        E["mcpplibs.xpkg.executor<br/>src/xpkg-executor.cppm"]
    end

    subgraph externalLayer [外部依赖]
        LUA["mcpplibs.mwrap.lua<br/>(Lua 的 mwrap 模块)"]
    end

    X --> M
    X --> L
    X --> I
    X --> E
    M --> L
    M --> I
    M --> E
    LUA --> L
    LUA --> E
```

## 模块说明

### mcpplibs.xpkg — 数据模型层

零外部依赖的纯 C++ 数据结构，定义 xpkg 规范中的所有核心类型：

| 类型 | 说明 |
|------|------|
| `Package` | 完整的 xpkg 包定义（元数据 + 平台矩阵） |
| `PlatformMatrix` | 多平台资源矩阵（平台 → 版本 → 资源） |
| `PackageIndex` | 包索引（条目映射 + 互斥组） |
| `IndexRepos` | 索引仓库配置（主仓库 + 子仓库列表） |
| `PackageType` | 包类型枚举（Package/Script/Template/Config） |
| `PackageStatus` | 包状态枚举（Dev/Stable/Deprecated） |

### mcpplibs.xpkg.loader — 加载层

通过 Lua C API 解析 `.lua` 格式的包定义文件：

- `load_package(path)` — 解析单个 xpkg `.lua` 文件 → `Package`
- `load_index_repos(path)` — 解析 `xim-indexrepos.lua` → `IndexRepos`
- `build_index(repo_dir)` — 扫描 `pkgs/` 目录构建 `PackageIndex`
- `build_index(repo_dir, ns, BuildOutput)` — 同上；索引自带的 `pkgindex-build.lua` 用 `io.write` / `print` 写出的内容原样、按顺序交给 `BuildOutput`，不再写到进程的 stdout。构建脚本用 `\r[i/n] …\033[K` 画进度，只有调用方知道自己的输出去向（终端、文件还是管道），所以由它决定怎么显示（0.0.59）
- `load_index_db(path)` / `save_index_db(index, path)` — JSON 格式索引持久化
- 平台继承：平台段的 `inherits = "<平台>"` 与 V1 写法 `{ ref = "<平台>" }` 都表示继承。加载时沿继承链补齐：本平台缺少的版本取自被继承的平台，`deps`、`exports`、`source` 在本平台未声明时同样继承；遇到环或不存在的平台即停止。平台级的 `ref` 不再生成名为 `ref` 的版本（0.0.64）
- 版本条目的 `ref` 指向自己（`["1.3.11"] = { ref = "1.3.11" }`）不是别名：条目就是它自己，读作 `ref` 为空、其余字段照旧（没有下载源时是由钩子生成载荷的版本）。此前它是一个 ref 环，spec 3 之前的客户端带一条 warn 跳过下载；两个以上版本之间的环仍是环（0.0.68）
- 版本条目的 `min_client`：能使用该版本的最旧客户端版本，解析为 `PlatformResource::min_client`。未指定版本时，客户端据此跳过自己不能使用的版本（0.0.64）
- 版本条目的 `floor`：该版本仍可用的最旧打包修订号（`0 ≤ floor ≤ revision`，缺省 0），解析为 `PlatformResource::floor`，`resolve_resource` 随 `ref` 报告解析到的条目的值；高于 `revision` 时按 `revision` 读。客户端保留记录修订号不低于它的已装载荷，替换低于它的（0.0.65）
- 包级的 `extensions`：按命名空间区分的扩展数据（`extensions = { luban = { ... } }`），第一层键是读它的程序。加载为 `Package::extensions`：对象的 JSON 文本（键排序；键恰为 1..n 的表与空表是数组），原样交给调用方，libxpkg 不解释。JSON 表达不了的值（函数、userdata、非有限数、数组之外的非字符串键）、嵌套超过 16 层的表丢弃，序列化后超过 4 KiB 时整个丢弃（不截断）；每次丢弃在 `Package::warnings` 里记一行。只改 `extensions` 不改变安装的内容，不 bump `revision`；旧加载器按名字取已知字段，读到它时忽略（0.0.66）
- 包级的 `host_facts`：包的 `config()` 所依据的宿主文件，按平台列出绝对路径（`host_facts = { linux = { "/sys/module/nvidia/version" } }`），解析为 `Package::host_facts`（平台 → 路径，保持书写顺序，去重）。它是数据而不是钩子：客户端在配置时记录这些文件内容的摘要，在使用配置的地方比较，不同则重新运行 `config()`，比较不运行包的任何代码。不是绝对路径的条目（`/...`、`C:\...`、`C:/...`、`\\server\...` 之外）、类型不对的值、写成列表而不是按平台的表，丢弃并在 `Package::warnings` 里记一行。缺省时为空，行为与此前相同；旧加载器按名字取已知字段，读到它时忽略（0.0.67）
- 包级的 `hook_access`：包的钩子在自己的位置之外还要写什么（`hook_access = { "user" }`），解析为 `Package::hook_access`。词有两个：`user`（人的家目录与执行命令的目录）、`system`（以管理员身份写机器的文件）。客户端据此决定钩子的边界；其他词与类型不对的值丢弃并在 `Package::warnings` 里记一行。缺省时为空；旧加载器按名字取已知字段，读到它时忽略（0.0.80）

### mcpplibs.xpkg.index — 索引层

纯 C++ 索引查询与管理操作（无 Lua 依赖）：

- `search(index, query)` — 模糊搜索包名/描述
- `resolve(index, name)` — 解引用别名（"vscode" → "vscode@1.85.0"）
- `match_version(index, name)` — 最优版本匹配
- `mutex_packages(index, pkg)` — 查询互斥包
- `merge(base, overlay)` — 合并主仓库与子仓库索引
- `set_installed(index, name, flag)` — 更新安装状态

### mcpplibs.xpkg.executor — 执行层

加载包 Lua 文件并执行标准钩子函数：

- `create_executor(pkg_path)` — 创建包执行器
- `PackageExecutor::run_hook(hook, ctx)` — 执行指定钩子
- `PackageExecutor::check_installed(ctx)` — 检查安装状态
- 支持钩子：`installed` / `build` / `install` / `config` / `uninstall`

#### 自动 patch 的上下文

`apply_elfpatch_auto(ctx)` 带上节点的 `ExecutionContext`：配方没有 install 钩子（spec 3 的声明式安装，由宿主放置 payload）时，
用它注入 `_RUNTIME`（安装目录、运行时依赖及其 loader）；本节点的钩子已运行过时，保留钩子设下的状态（`elfpatch.set`、`elfpatch.skip`）。
边界模式把同一个上下文交给 worker。

#### elfpatch 的自动 patch 不碰哪些文件（0.0.59）

不管是自动路径还是 `elfpatch.set{...}`，下面三类文件都计入结果的 `skipped`，不交给宿主的 ELF 写入端口（`elf`）：

| 文件 | 判定依据 | 原因 |
|------|----------|------|
| 没有 `PT_INTERP` 也没有 `DT_NEEDED` | 读文件自己的 program header 和 dynamic 段 | static / static-pie 程序、loader 本身：写 RPATH 只会改坏它，实测 exit 139（libxpkg#43） |
| 为另一种机器构建 | `EI_CLASS` + `e_machine` 与即将写入的 loader 的头部比较；没有 loader 时与宿主比较（宿主架构认不出就不过滤） | npm prebuilds 常带多架构二进制 |
| 配方在 `skip` 里点名 | 相对安装目录的路径前缀，目录覆盖其下全部 | 配方只需声明例外，不必接管整个 patch |

头部读不完整（太短、表越界、未知 class）一律视为"未知"，按原来的方式 patch——跳过必须有正面证据。

`elfpatch.set{ scan = {...} }` 把扫描范围收窄到列出的路径（同样是相对安装目录的路径，不支持通配符）。

#### hook 子进程的输出：`ExecutionContext::hook_log`（0.0.60）

hook 里的 `print` / `io.write` / `io.stderr:write` 一直被 `run_hook` 捕获进 `HookResult::output`（末尾 16 KB）。但 hook 用 `os.execute`（`system.exec`、`os.exec`、`system.run_in_script` 最终都走它）启动的**子进程**继承本进程的 fd 1/2，输出会直接写到调用方的终端，或者调用方放在 stdout 上的协议流里。`hook_log` 让调用方决定这些输出去哪。

| `hook_log` | 行为 |
|------------|------|
| 空（默认） | 与 0.0.59 完全一致：子进程继承 fd 1/2，`print` 等只进环形缓冲区。其他使用 libxpkg 的程序不受影响 |
| 非空 | `run_hook` 开始时清空并创建这个文件（目录不存在则创建），写第一行 `# <hook> hook of <pkg_name>@<version>`；hook 运行期间，`print` / `io.write` / `io.stderr:write` 与 `os.execute` 的子进程输出**按发生顺序**写进同一个文件；结束时 `HookResult::output` = 文件末尾 16 KB（沿用 UTF-8 清洗与截断标记） |

实现约束：

- **只在 `run_hook` 里接管 `os.execute`**，返回时恢复。`run_script`、`apply_elfpatch_auto` 不受影响；`io.popen` / `os.iorun` 本来就捕获输出，也不改。
- **命令字符串原样交给 shell，不拼接重定向。** 在末尾拼 `>> log 2>&1` 对 `a && b` 只重定向最后一条。重定向做在进程层面，由经 shell 运行一行命令的唯一函数完成（见下文 `mcpplibs.xpkg.shell`）。stdin 保持继承。
- **返回值与 Lua 5.4 的 `os.execute` 一致**：退出码 0 → `true, "exit", 0`；退出码 n → `nil, "exit", n`；被信号杀死 → `nil, "signal", s`；`os.execute()` 无参仍问“有没有 shell”。`ret == 0 or ret == true` 之类的现有判断不受影响。
- **日志打不开不让 hook 失败**：子进程的输出去 `/dev/null`（Windows 是 `NUL`），经 `log` 模块警告一次（因此出现在 `HookResult::output` 里），`HookResult::output` 退回环形缓冲区。
- 与 `system()` 的一个已知差异：等待子进程期间不像 `system()` 那样忽略 SIGINT/SIGQUIT。这一点对经 shell 运行的每一行命令都成立（0.0.67 起 `os.execute` 不再经 `system()`）。

需要终端的命令（提示、密码、要给用户看的输出）显式退出重定向：

```lua
system.exec("make menuconfig", { tty = true })   -- 输出直通终端，不进日志
system.run_in_script(script, true)               -- admin（sudo）同理
```

旧版本的 `system.exec` 忽略 `tty`，而它本来就是直通终端，所以 recipe 可以无条件采用。直通用的原始 `os.execute` 只以内部名 `_LIBXPKG_EXEC_INHERIT` 暴露，不是公开的 `os.*` 函数。

**需要管理员权限的步骤：声明，不执行（0.0.63）。** recipe 不自己 `sudo`：无人值守的安装里没有终端可问，
等待会一直挂住；有人在场时，问谁、何时问、记录在哪里，应由宿主统一决定。用 `system.admin_step(argv, why)`
声明一步（`argv` 是命令的词列表，`why` 是一行给人看的理由），它作为延后请求交给宿主
（`install_requests()` 里 `op == "admin"`，`target` 是 why 加上各个词，以 ASCII 单元分隔符 0x1F 连接）。
宿主在安装结束后一次性询问并执行，没人可问时记为待办。旧版本没有这个函数，recipe 先判断再用：

```lua
if system.admin_step then
    system.admin_step({"chown", "root:root", sandbox}, "Chromium's sandbox helper must be root's")
else
    log.warn("run as root: chown root:root %s && chmod 4755 %s", sandbox, sandbox)
end
```

`system.run_in_script(script, true)` 仍直接经 `sudo` 执行，只为已有 recipe 保留；新 recipe 用 `admin_step`。

#### 经 shell 运行一行命令：`mcpplibs.xpkg.shell`（0.0.67）

经 shell 运行一行命令只有一个函数 `shell::run(line, streams)`（`src/xpkg-shell.cppm`）。`os.execute`（因而 `os.exec`、`system.exec`、`system.run_in_script`）、`os.iorun`、hook log 对子进程输出的重定向、`pkgindex-build.lua` 的 `os.execute` 与它之前的 `git checkout` 都调用它；libxpkg 自带的 Lua 模块读取命令输出时用 `os.iorun`，不再用 `io.popen`。

| 系统 | 命令行 |
|------|--------|
| Windows | `"<COMSPEC>" /d /s /c "<整行>"`（`COMSPEC` 未设置时为 `cmd.exe`），`CreateProcessA` |
| 其他 | `posix_spawn("/bin/sh", ["sh", "-c", <整行>])` |

- **`/s` 使去引号规则确定。** 没有 `/s` 时，`cmd /c` 遇到以引号开头且不止一对引号的命令行，会去掉第一个与最后一个引号：`"C:\a b\tool.exe" --version` 实际执行的是 `C:\a b\tool.exe" --version`。加上 `/s` 并给整行再包一层引号后，`cmd` 只去掉这层外引号，整行按调用者所写的执行。`/d` 不运行注册表中的 AutoRun 命令。
- **输出以管道读取。** `Streams` 为 stdout 与 stderr 各选一种去向：继承（`Inherit`）、空设备（`Null`）、文件（`File`，hook log 用）、管道（`Capture`，读入 `Run::output`）。之前 `os.iorun` 在调用者的命令行末尾拼 ` 2>nul > "<临时文件>"`，再交给 `std::system`；在 Windows 上，上面的去引号规则把这段重定向移进了引号内，输出没有写进临时文件，`os.iorun` 返回空串（libxpkg#52）。现在命令行不被改写，调用者自带的重定向（`> file`、`2>&1`）照常生效。
- **`os.iorun(cmd)`** 返回 stdout，丢弃 stderr；**`os.execute(cmd)`** 的返回值与 Lua 5.4 一致（见上文），无参时回答“有 shell”。
- **兼容。** 索引中已有的绕过写法在修复后仍然成立：`call "<程序>" ...`、经 `os.exec` 运行的 `cmd.exe /d /s /c "<bat>"`、以未加引号的程序开头的命令行，都按所写的执行。它们可以在索引所支持的最低客户端包含 0.0.67 之后删除。
- 单元测试（`tests/test_shell.cpp`）在 Linux、macOS 与 Windows 上运行：带引号且含空格的程序路径读回输出；调用者自带的重定向仍然生效；退出码；`os.iorun` 与 `os.execute` 经同一函数。

#### `pkginfo.build_dep` 的名字规范化（0.0.60）

xlings 导出 `XLINGS_BUILDDEP_<NAME>_PATH` 时先去掉 `@版本`，再去掉命名空间前缀，再把字母数字转大写、其余转 `_`。`build_dep` 现在按同一规则拼变量名，`build_dep("xim:7zip")`、`build_dep("7zip")`、`build_dep("xim:7zip@26.02")` 读的是同一个 `XLINGS_BUILDDEP_7ZIP_PATH`。之前带命名空间的写法查的是 `XLINGS_BUILDDEP_XIM_7ZIP_PATH`，永远查不到，退回 `dep_install_dir`（它不记录 build 依赖），最后返回 nil。查不到变量时仍退回 `dep_install_dir`。

#### Lua 运行时兼容层

executor 通过 `prelude.lua`（编译时嵌入 `xpkg-lua-stdlib.cppm`）为包脚本提供运行环境。
这里的"兼容"只涉及**包脚本的 Lua API 约定** —— xpkg V1 规范成型时沿用了 xmake 的写法，
存量 recipe 依赖这些名字，因此 executor 必须提供同名实现。libxpkg 自身的构建不依赖 xmake
（构建入口只有 `mcpp`），这两件事没有关系：

| 类别 | 兼容项 | 说明 |
|------|--------|------|
| 模块系统 | `import()` 自动注册全局变量 | `import("xim.libxpkg.pkginfo")` 后可直接用 `pkginfo.xxx()` |
| 内置模块 | `pkginfo`, `xvm`, `log`, `system`, `utils` | 读取 `_RUNTIME` 上下文，通过 `_LIBXPKG_MODULES` 注册 |
| 全局函数 | `is_host()`, `format`, `raise`, `cprint`, `try` | xmake 内建函数的兼容实现 |
| OS 扩展 | `os.tryrm`, `os.mkdir`, `os.mv`, `os.cp`, `os.dirs`, `os.host` | 跨平台文件操作 |
| 字符串扩展 | `string.replace`, `string.split` | xmake 字符串方法兼容 |
| 路径模块 | `path.join`, `path.filename`, `path.directory` | 跨平台路径操作 |

**Loader vs Executor 的区别：**

- **Loader**（`xpkg-loader.cppm`）：仅解析包元数据，所有函数为安全的 stub（如 `is_host()` 返回 `false`）
- **Executor**（`xpkg-executor.cppm` + `prelude.lua`）：运行实际钩子，提供功能完整的实现（如 `is_host()` 读取 `_RUNTIME.platform`）

> **后期优化方向：** 当前兼容层是对 xmake 运行时的逐项适配。后续应从 xpkg 规范层面明确定义包脚本运行时 API（而非隐式依赖 xmake 约定），在 libxpkg 中实现规范定义的标准运行时，减少对 xmake 兼容层的依赖。具体包括：
> 1. 在 xpkg 规范中显式声明包脚本可用的全局函数、模块和 OS API
> 2. libxpkg executor 按规范提供标准运行时，替代当前的 xmake 兼容 shim
> 3. 提供规范合规性检查工具，帮助包作者验证脚本是否仅使用规范 API

## 目录结构

```
libxpkg/
├── src/
│   ├── xpkg.cppm              # mcpplibs.xpkg (数据模型)
│   ├── xpkg-loader.cppm       # mcpplibs.xpkg.loader
│   ├── xpkg-index.cppm        # mcpplibs.xpkg.index
│   ├── xpkg-executor.cppm     # mcpplibs.xpkg.executor
│   └── xpkg-shell.cppm        # mcpplibs.xpkg.shell（经 shell 运行一行命令）
├── tests/
│   ├── main.cpp
│   ├── test_loader.cpp
│   ├── test_index.cpp
│   └── test_executor.cpp
├── examples/
│   ├── basic.cpp              # 加载包元数据示例
│   └── index_demo.cpp         # 构建并搜索索引示例
├── build.mcpp                 # 构建期由 lua-stdlib/ 生成嵌入式 Lua stdlib
├── docs/
│   └── architecture.md        # 本文档
├── .agents/
│   ├── skills/
│   └── plans/
│       └── 2026-03-01-libxpkg-design.md   # 完整设计方案
├── mcpp.toml                  # 唯一构建入口(mcpp build / mcpp test)
└── README.md
```

## 编码规范

遵循 [mcpp-style-ref](https://github.com/mcpp-community/mcpp-style-ref) 编码规范：

| 类别 | 风格 | 示例 |
|------|------|------|
| 类型名 | PascalCase | `Package`, `IndexEntry` |
| 函数 | snake_case | `load_package()`, `build_index()` |
| 私有成员 | `_` 后缀 | `state_`, `path_` |
| 命名空间 | 全小写 | `mcpplibs::xpkg` |

## 参考资料

- [完整设计方案](.agents/plans/2026-03-01-libxpkg-design.md)
- [mcpp-style-ref | 现代C++编码/项目风格参考](https://github.com/mcpp-community/mcpp-style-ref)
- [xim-pkgindex | 包索引仓库](https://github.com/d2learn/xim-pkgindex)

## 外置 Hook 执行边界

需要限制 recipe 权限的消费者可以使用 `create_executor(path, ExecutionBoundary)`。
这个重载先发出 `load` 请求，不在调用进程创建 Lua state、加载标准库或执行
recipe 顶层代码。边界为空、初始化失败、传输失败时返回错误，不会回退到本地执行。
不传边界的原有 factory 和 `ExecutionContext` 保持原来的行为。

`HookInvocation` 和 `HookResponse` 是不依赖 JSON 库的协议数据。消费者负责
序列化、传输、进程隔离和返回效果的校验；`kHookBoundaryProtocol` 是协议版本。
请求的动作是 `load`、`run_hook`、`run_script`、`elfpatch` 和 `set_log_level`。
`load` 返回五个 hook 的存在标记，后续请求返回 `HookResult` 以及累计的
`XvmOp`、`InstallRequest` 快照。快照与原有 accessor 的语义相同，不能把每次
响应当作仅包含新增效果的列表再次全部应用。

消费者在受限进程内创建一个 `HookWorker`，经 `dispatch()` 处理请求。一个
worker 只加载一个 package，并在 install、config 等调用之间保持同一个
`PackageExecutor`。这样 recipe 的 Lua 全局状态不会丢失，每次 hook 的上下文
仍会更新；hook log、`system.exec(..., { tty = true })` 和旧 recipe 保持原来的
运行语义。`apply_install_stamp_if_empty()` 是消费者的派生数据记账，不执行
recipe Lua，仍由消费者在所有安装路径完成后调用。

这套接口本身不提供沙箱。worker 必须由消费者在权限已经限制的进程里启动，
且限制必须覆盖加载 recipe、整个 Lua hook、`io.open`、`io.popen`、原生
`os.execute` 和它们的后代，不能仅拦截 `system.exec`。控制协议应使用单独的
socket 或文件描述符：顶层 recipe 和 script 可以输出到 stdout，把 stdout
同时当作 NDJSON 协议会让 recipe 输出混入控制响应。

metadata loader 和 `build_index()` 是另一条执行路径。当前 loader 会执行
recipe 顶层 Lua，index builder 会执行 `pkgindex-build.lua`；其中的
`register_loader_sandbox` 是兼容 stub，不是 OS 权限边界。只接入外置 hook
factory 并不代表 metadata、index builder 或所有 recipe Lua 都已隔离。

消费者还可以通过 `load_package(path, LoaderContext, MetadataBoundary)` 接入
受限 metadata worker。这个重载只转交 `MetadataInvocation` 并接收 `Package`，
不会先在宿主执行一次 Lua；边界为空、失败或抛异常均返回错误。worker 内使用
原有 loader，因此仍只有一套 recipe 解析器。

重建 index 时使用带 `LoaderBoundaries` 的 `build_index()` 重载。metadata 和
`pkgindex-build.lua` 分别跨越 `metadata`、`index_build` 边界；存在 build script
却没有它的边界时直接拒绝，不在宿主运行 build script 或其 git checkout。
与旧 builder 跳过损坏 recipe 的行为不同，外置边界失败会使整次重建失败，
不能把权限拒绝视为成功生成一个空 index。消费者需要让 metadata worker
只读 recipe/index，把 builder 的写权限限于 index 的派生输出，同时校验返回
metadata 与效果。旧签名保持旧行为；只有实际接入这些 overload，才覆盖了
metadata 与 index build 两条路径。
