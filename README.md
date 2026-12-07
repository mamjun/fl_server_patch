# fl_server_patch

面向 **Linux x86-64 饥荒联机版专用服务器**的原生性能补丁，使用 C++17 构建，通过 `LD_PRELOAD` 在进程启动时加载。当前源码版本为 **0.5.0**，默认使用游戏自带 Lua VM。

本项目是独立社区项目，与 Klei Entertainment 无隶属关系。当前为开源发布候选稿：原创部分采用 MIT，游戏代码匹配片段等第三方材料的许可边界仍待确认，见 [来源与许可声明](THIRD_PARTY_NOTICES.md)。

## 功能

- 实体查询、休眠检查、可见性列表和 NetVar 脏变量处理优化。
- ShardRPC 过滤与目标分片投递、RakNet 收包包装复用。
- 动画解析快照、解压结果、Lua 字节码、PO 翻译及资源路径缓存。
- 专服启动 Lua 变换、Mod 加载索引、事件和 PostInit 派发优化。
- 可选的 CPU/NUMA 绑定、内存锁定、跨服地址配置、Klei HTTP 代理及 Steam CM 缓存。

功能开关和具体行为以 [fl_server_patch.conf](fl_server_patch.conf) 为准。性能取决于实体量、模组、缓存状态及硬件；当前没有可向所有服务器承诺的提速或内存降幅。

## 适用范围

目标是 Linux x86-64 专服；不支持 Windows、ARM 或游戏客户端。每台机器只运行一个 DST 集群，可包含多个分片。共享缓存按同一系统用户和受信任的本地文件来源使用。

原生补丁依赖特征匹配和游戏内部结构。特征缺失时相关补丁通常跳过并记录日志，但这不能证明任意游戏版本都兼容。历史分析涉及 762172、763928 等构建；这不是当前源码的完整兼容性或游戏验收清单。

当前源码的最新选举调整尚未完成真实并发启动、管理者退出与空机恢复验收。发布候选的静态整理也不等于游戏测试或稳定版认证。

## 构建

需要 Linux x86-64、CMake 3.16+、支持 C++17 和 `-fcf-protection=full` 的 GCC 或 Clang，以及常规 Linux 开发环境：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
```

产物为 `build/fl_server_patch.so`。仓库提供完整构建源码和已生成头文件，普通构建无需游戏样本、IDA、Python 开发库或重新运行 Lua 生成器。

快速 DEFLATE 可选使用系统 `libdeflate.so.0`，不可用时保留游戏解压。启用 Steam CM 缓存刷新需要 `/usr/bin/python3` 及其 HTTPS 支持。CPU 分区隔离需要 root 和适用的 cgroup v2 环境；普通加载不要求以 root 运行。

版本取自 CMake 的 `project(VERSION ...)`。Git 构建附带提交号和可能的 `.dirty`；源码导出可通过 `-DFL_PATCH_REVISION=<十六进制提交号>` 指定来源。可在不启动游戏的情况下查看版本：

```sh
readelf -p .fl_patch_version build/fl_server_patch.so
```

## 安装与启动

将库和通用配置放到游戏 `bin64/fl_server_patch/` 下，例如：

```text
bin64/
  dontstarve_dedicated_server_nullrenderer_x64
  fl_server_patch/
    fl_server_patch.so
    fl_server_patch.conf
    fl_server_patch_cpu.conf
    configure_patch.sh
```

保留原游戏可执行程序及原有启动参数，在原启动命令前加入补丁路径。每个分片都需要加载：

```sh
LD_PRELOAD="/absolute/path/bin64/fl_server_patch/fl_server_patch.so${LD_PRELOAD:+:$LD_PRELOAD}" \
  ./dontstarve_dedicated_server_nullrenderer_x64 <原有启动参数>
```

补丁路径不能包含空格或冒号。配置默认从 `.so` 的真实路径旁读取，也可通过绝对路径环境变量 `FL_SERVER_PATCH_CONFIG` 指定。

`deploy/dontstarve_dedicated_server_nullrenderer_x64_luajit` 是供旧面板使用的可选 Bash 包装入口，放在 `bin64/` 并赋予执行权限。虽然保留了历史 LuaJIT 文件名，实际加载的是官方可执行程序和本项目补丁，会移除继承环境中的旧 LuaJIT Injector 配置。

关闭补丁可移除预加载设置，或在启动时设置 `FL_SERVER_PATCH_ENABLED=0`。只支持启动时加载，配置修改后需要重启对应分片。

## 配置要点

通过配置菜单查看和修改库旁的配置：

```sh
bash /absolute/path/bin64/fl_server_patch/configure_patch.sh
```

菜单保存需要 Bash 4+、util-linux 的 `flock` 以及常见 coreutils。也可以用 `--config /absolute/path/fl_server_patch.conf status` 查看指定配置。

- CPU 绑定默认关闭；`fl_server_patch_cpu.conf` 是示例，启用前按实际 CPU、NUMA 拓扑和 `server.ini [SHARD] id` 填写。
- `workshop_manifest_verify=true` 默认由主分片校验已安装的 UGC Mod，需要开启下载保护和缓存协调。**手动修改 Mod 文件前，请设为 `false`，否则下次启动会清空不匹配的 Mod 目录并重新下载，覆盖本地修改。**
- `memory_lock=true` 会尝试锁定当前及未来内存映射，并调整进程 memlock 上限；需要足够内存，权限不足时记录日志并跳过。
- 缓存管理者可自动选择，也可用 `cache_manager_shard` 指定本机分片目录名；各分片配置应一致。选举等待默认 1 秒，缓存发现/阶段等待默认 600 秒。
- `migration_force_direct=false` 为通用示例默认值。启用前填写自己的可达地址；未配置覆盖地址时沿用目标原地址。不要保留其他服务器的生产域名。
- `find_entity_by` 将服务端 `FindEntity` 改为按空间遍历顺序找到首个匹配项，不能把它当作最近实体查询。

共享库还包含只读 `.fl_patch_metadata` ELF 节，供面板直接读取配置字段、默认模板和说明；无需加载或执行共享库。元数据从 `fl_server_patch.schema.json` 和通用配置在构建时自动生成，版本格式为 1，现有 `.fl_patch_version` 保持独立。支持此格式的面板可随 `.so` 更新获得新配置描述。维护方式和字段约定见[配置元数据接口](docs/DEVELOPMENT.md#配置元数据接口-v1)。
- Mod 加载优化调整了部分回调派发顺序，并过滤公共服务端 Mod 名单；依赖相关行为的 Mod 需单独验收。
- `url_whitelist_unrestricted=true` 默认放开两个原生 URL 查询入口的白名单；HTTP 代理和诊断开关的范围见配置注释。

运行日志以 `[fl_server_patch]` 为前缀输出到 stderr，安装记录还写入分片的 `fl_server_patch_startup.log`。`installed` 只表示钩子安装完成，实际功能仍需在目标游戏和 Mod 组合中验证。

## 维护与许可

本仓库包含独立构建所需源码、配置和生成来源，可直接检出构建，也可作为其他工作区的 submodule 使用。目录职责、Lua 规则更新和可选源码导出方式见 [源码维护](docs/DEVELOPMENT.md)。

原创部分采用 [MIT License](LICENSE)。第三方游戏片段、符号、资源及外部依赖不因根目录 MIT 文件而改变授权，具体范围和待确认事项见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
