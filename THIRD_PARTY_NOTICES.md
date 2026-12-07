# 来源与许可边界

本项目由社区独立开发，与 Klei Entertainment、Valve 无隶属或官方支持关系。`LICENSE` 中的 MIT 授权只覆盖贡献者有权授权的原创部分，不为第三方内容重新授权。

## Don't Starve Together

游戏名称、游戏代码及资源的权利归各自权利人。公开源码候选目录不包含游戏可执行程序、完整原版 Lua 模块、存档、Workshop Mod 或下载工具。

以下文件仍包含用于定位、匹配或修改游戏代码的材料，发布前需要确认适用授权和来源说明：

- `src/*profile*.hpp`、`src/sleepers_references.hpp`、`src/scan_catalog.cpp`：从本地游戏样本分析得到的指令特征、偏移及引用关系。
- `tools/lua/*optimizations.py`、`src/startup_lua_source.hpp`：包含原版 Lua 的匹配片段和局部替换内容；移除完整样本不等于片段自动获得 MIT 授权。
- `src/runtime_lua_bootstrap.lua`、`src/po_cache_bootstrap.lua` 及相应生成头文件：包含针对游戏函数的局部匹配和变换。
- `src/startup_minimal_main.lua`、`src/startup_minimal_data.lua` 及其内嵌副本：专服启动适配内容，需要一并确认来源和使用边界。

维护者在 2026-11-27 查阅了 Klei 的 General Mod & UGC Guidelines 和 Player Creation Guidelines。它们支持符合要求的社区创作，但不能据此声称游戏片段已按 MIT 授权，也不能替代对本项目具体材料的确认。**上述许可边界尚未完成确认；此目录是发布候选稿。**

官方依据：

- General Mod & UGC Guidelines: https://support.klei.com/hc/en-us/articles/360029556052-General-Mod-and-UGC-Guidelines
- Player Creation Guidelines: https://support.klei.com/hc/en-us/articles/360029880791-Player-Creation-Guidelines

## 依赖与参考

| 项目 | 使用方式 | 本次公开目录是否附带其实现 |
| --- | --- | --- |
| Linux / glibc / libstdc++ | 编译及系统运行环境 | 否 |
| libdeflate | 按需动态加载 `libdeflate.so.0`，不可用时沿用游戏解压 | 否 |
| Python 标准库 | 维护和导出工具 | 否 |
| DontStarveLuaJIT2 / fesily LuaJIT 分支 | 历史技术参考，当前默认使用官方游戏 VM | 否 |
| DST-HyperSmooth-240FPS / HyperCore | 本地比较资料，不纳入公开候选目录 | 否 |

这张表描述本次可见源码和导出边界，不代表完成了所有历史代码的逐行来源鉴定。后续引入或分发第三方实现时，应记录其版本、实际许可和所需声明；构建机自行安装的依赖由其原许可约束。
