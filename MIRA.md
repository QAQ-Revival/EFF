# Mira 修复版

版本号为“上游版本.N”，N 是本仓库在上游之上的非合并提交数，写在 `eff.dll` 版本资源的第四段（如 `2.0.21.10`）。与上游的差别：

- **外置安装**：`eff.dll` 读写的设置、日志、缓存和 Mod 都相对它自身所在的目录，即 `eff.ini`、`eff_ui.ini`、`eff_appearance.ini`、`eff_log.txt`、`.eff-cache/` 和 `Mods/`。Mira 管理器把 EFF 装在自己的 `data\EFF` 下，由 `EFFLoader.exe` 在游戏启动后载入，不需要把文件放进游戏目录；上游文档中的 `plugin/eff.ini`、`plugin/mods/` 在这种安装下对应 `data\EFF\eff.ini`、`data\EFF\Mods\`。没有其他加载器启动游戏时，`EFFLoader.exe --launch <Games.exe>` 以官方启动器的 `Games.exe` 为父进程启动游戏（官方启动器版要求如此，做法同 XXMI Launcher），再载入 EFF。
- **按需加载**（社区修复中上游尚未采用的部分，原作者 BakaMai）：
  - 文件名与 Mesh 同名的独立 `.asset` 目标按路径命中后直接视为已定位，不再触发逐包查找。
  - 提交替换包前，以及回退到原始包加载前，先卸载 EFF 已载入的同名包，避免 `CAB-*` 重名被 Unity 拒绝。
  - 拼接替换包时合并相邻的未压缩块；按名称查找目标时只读取 Mesh 条目；同一个包对同一 Mesh 的回读校验不重复执行。
- **构建**：`qaqr/build.cjs` 调用 `build.bat` 并打出管理器使用的组件包，`EFF_VERSION_REVISION` 设定版本第四段。三个作者工具子模块标为 `update = none`，构建时不检出。

`menu_only=true` 时，Mod 在 `mod.ini` 里声明的按键（按键、动画键、事件键和作者面板键）不再响应，只能通过 Ins 面板或管理器的[控制管道](docs/control-pipe.md)操作；F10、F11、Ins 不受影响。默认 `false`，按 F10 生效。
