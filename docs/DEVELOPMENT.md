# 源码维护

`src/` 包含构建共享库需要的源码及已生成头文件。普通 Linux 构建不读取 `analysis/`、`reference/`、内部文档或游戏安装目录。

此核心仓库可独立构建，也可挂入私有工作区的 `public-core/`。源码只在本仓库维护；下面路径均相对于核心仓库根目录。私有工作区保存分析/部署资料及子模块提交指针，先提交并推送核心库，再更新主库指针，无需长期复制同步。初次拆分只建立当前公开范围的源码快照，不导入私有主库历史。

| 入口 | 职责 |
| --- | --- |
| `src/shard_rpc_filter.cpp` | 初始化及各补丁安装接线 |
| `src/patch_config.*`、根目录两个 `.conf` | 配置解析、默认值与示例 |
| `src/patch_locator*`、`src/scan_catalog.*` | 原生位置解析与定位缓存 |
| `src/find_entities*`、`src/find_entity_by*` | 实体查询 |
| `src/sync_*`、`src/netvar_dirty*`、`src/sleepers*` | 同步及休眠相关补丁 |
| `src/cache_coordinator.*`、`src/animation_*`、`src/po_cache*`、`src/lua_bytecode*` | 跨分片协调及资源缓存 |
| `src/startup_lua*`、`src/lua_source_transform.*` | 启动 Lua 及局部源码变换 |
| `tools/lua/` | Lua 内嵌规则维护工具 |
| `deploy/`、`tools/cpu_affinity_ctl.py` | 启动、配置和 CPU 维护工具 |

## 配置元数据接口 v1

`fl_server_patch.schema.json` 是补丁维护的字段描述数组，`fl_server_patch.conf` 是完整通用默认模板。`src/build_metadata.cmake` 在构建时读取两者，经 `src/build_metadata.cpp.in` 生成字节数组并链接进只读 ELF 节 `.fl_patch_metadata`。普通构建仍只需 CMake 3.16+，无需 Python；修改输入、生成脚本或模板会触发重新生成。链接使用 `used` 和 `--undefined=fl_patch_metadata` 保留该节，现有 `.fl_patch_version` 不变。

面板仅按 ELF 节读取 UTF-8 JSON，不加载库、不调用函数。节末有一个 NUL，读取时移除；根对象如下，其中 `schema` 为根目录 JSON 数组，`default_config` 为配置文件全文的 JSON 字符串：

```json
{
  "format_version": 1,
  "default_config": "完整通用默认配置文本",
  "schema": [],
  "aliases": {"queryserver_unrestricted": "url_whitelist_unrestricted"},
  "retired_keys": ["startup_crash_fallback", "memory_probe", "animation_shared_arena", "animation_ksm_dedup"]
}
```

整节上限 1 MiB（含末尾 NUL），默认模板上限 128 KiB，字段最多 256 个。`aliases` 和 `retired_keys` 可省略，省略为空；兼容键含义与 `patch_config.cpp` 保持同步。格式升级时消费者需识别版本，不从元数据执行任何脚本。元数据只描述已有配置解析能力，不新增游戏运行时的配置来源。

按当前面板约定，没有元数据节的旧库只提供安装/更新入口，不显示配置、状态或加载开关，不回退内置 schema。旧库仍可安装并保留现有配置；有元数据后才开放面板配置管理。

每字段必需 `key`、`group`、`type`、`label`、`default`。`default` 始终为字符串，即使类型是布尔或数字；`group` 为 `global/native/lua/advanced`，`type` 为 `bool/number/text`。可选属性：

| 属性 | 含义 |
| --- | --- |
| `description` | 悬浮说明文本 |
| `category` | `unchanged/behavior/advanced`，分别对应不影响行为、影响行为、高级设置 |
| `recommended` | 布尔类型的推荐开关状态，与补丁默认值独立 |
| `placement` | `top` 表示独立置顶 |
| `min` / `max` | 非负整数，约束 `number` |
| `options` | `text` 的枚举数组，每项包含字符串 `value`、`label` |
| `readonly` / `secret` | 布尔类型，分别表示禁止可视编辑、密码型输入 |
| `omit_if_empty` | 布尔类型，文本清空时删除该配置行 |

CPU 固定文件、迁移地址、代理等输入仍受面板与原生解析器现有范围限制，不能通过修改描述扩大权限。`migration_host` 为空时省略配置行，因原生解析器拒绝显式空地址。新增复杂控件或语法需协调格式升级和面板实现。

修改配置时同步维护 `Config`、解析器、默认模板、schema 与现有 Shell 菜单。schema 中的默认值应与模板和 C++ 默认值一致；当前 Steam CM 默认与推荐状态均开启。CMake 3.16 没有 JSON 解析器，生成脚本检查输入外形和大小限制；维护 schema 时需另做 JSON 类型、唯一键、默认值及选项的静态检查，不把能生成源码当作 schema 已完整校验。

## 更新 Lua

工具使用 Python 3.10+ 和标准库。修改运行期变换后执行：

```sh
python3 tools/lua/export_runtime.py
```

它从 `src/lua_module_injector.lua`、`src/runtime_lua_bootstrap.lua` 更新 `src/runtime_lua_source.hpp`。

启动变换的正式来源为 `tools/lua/export_startup.py` 和同目录 `*optimizations.py`，以及 `src/startup_lua_bootstrap.lua`、`src/startup_minimal_*.lua`。从自己合法取得的游戏中提取 `scripts.zip`，以包含 `main.lua` 的目录作为输入：

```sh
python3 tools/lua/export_startup.py --scripts-dir /absolute/path/to/local/scripts
```

需要的本地样本包括 `main.lua`、`mods.lua`、`gamelogic.lua`、`modindex.lua`、`mainfunctions.lua`、`entityscript.lua`、`languages/language.lua`。生成器校验片段匹配数量；游戏更新导致匹配失败时，应重新分析规则。不要把完整原版样本加入公开库。

已生成头文件随源码提供，普通构建无需执行生成器。`src/po_cache_source.hpp` 还混合了原生 API 特征；修改 PO Lua 时应保留该原生部分，不要将整个头文件当作纯 Lua 输出覆盖。原生特征的重新提取仍需单独分析，不属于这些公开工具的功能。

## 面板安装包发布流程

公开核心库推送到 `main` 时，Actions 比较整次推送前后的 CMake 项目版本。版本变化时，工作流用发布提交构建 Linux x86-64 库，将根目录的通用配置、CPU 示例及 `docs/使用说明.md` 一起制作成面板 ZIP，并发布到 `v<版本>` 的 GitHub Release。相同版本的普通更新跳过发布。

每次发布按以下顺序处理；编译、测试、打包、提交、推送和部署仍分别遵循当前任务的用户授权。

1. 更新 `CMakeLists.txt` 的发布版本及 README 的版本说明；同步通用配置、schema 与实际代码默认值。
2. 编译 Linux x86-64 共享库，并完成本次变化所需的检查。记录实际构建版本、检查结果与未验证事项，不把编译成功当作游戏功能验收。
3. 使用已检查的同一份 `.so` 制作面板安装 ZIP。主配置采用该库元数据内嵌的默认模板，CPU 配置使用通用示例，不附带主机专用配置、存档或凭据。
4. **额外附带独立的 `使用说明.md` 和 `使用说明.txt`，不能只修改 README 来代替。** 两份均使用中文，内容对应同一版本；txt 使用无需 Markdown 渲染即可阅读的纯文本。说明至少包含适用平台、版本说明、安装启用步骤、配置保留规则、修改后重启、日志查看、停用/回退方法及验证边界。
5. 同时保留 `README.md`、`LICENSE.txt` 和 `THIRD_PARTY_NOTICES.md`。说明文件名及正文使用 UTF-8，单份限制在 128 KiB 内；面板须支持放行并忽略 `.md`、`.txt` 说明文件，说明无需安装到游戏目录。
6. 核对包内文件名、数量和大小上限，检查 ZIP CRC 并回读条目，确认库和配置仍对应已检查的产物；向用户提供最终安装包路径。发布记录保存实际版本、包摘要和验收边界。

标准安装包使用根目录布局：

```text
fl_server_patch.so
fl_server_patch.conf
fl_server_patch_cpu.conf
README.md
使用说明.md
使用说明.txt
LICENSE.txt
THIRD_PARTY_NOTICES.md
```

面板 v1 支持根目录或单层 `fl_server_patch/`，最多 16 条目，ZIP 和库分别不超过 64 MiB，两份配置各不超过 128 KiB；不放入其他目录、可执行脚本或符号链接。附带说明需配合面板的 md/txt 放行规则；仅符合包格式不等于已完成面板安装或游戏验收。更新时已有主配置和 CPU 配置保留，不自动应用包内默认值。提交发布变更时先提交并推送核心库，再更新私有主库的子模块指针。

## 可选导出源码快照

```sh
python3 tools/export_public_source.py --output /absolute/path/to/new-directory
```

输出目录必须尚不存在。脚本按固定范围复制当前工作区，不附带 `.git` 或原开发仓库历史，不编译、不打包、不初始化 Git、不推送。它不代替来源许可确认或内容审查。

公开范围为根目录使用说明、许可声明、CMake、通用配置、`src/` 的源码、指定维护工具及通用部署脚本。内部 `AGENTS.md`、`docs/HANDOFF.md`、`docs/shared/`、`analysis/`、`reference/`、`tmp/`、主机专用 CPU 计划及产物不导出。

日常使用 Git/submodule 管理源码，此导出仅用于需要不带 Git 信息的独立快照。原开发库用于保存内部证据。新增公开文件应先明确其公开用途，再修改导出脚本的固定范围。新增配置键时同步维护 `Config`、解析器、示例和配置菜单。
