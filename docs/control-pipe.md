# 管理器控制管道

QAQR 等同机工具可以经命名管道操作 EFF，不必向游戏窗口发送按键。游戏在后台时管道照常工作，每个请求都有应答，说明是否生效。管道能重载 Mod、隐藏和显示全部 Mod、列出 Mod 声明的按键、动作和参数并使用它们；不能读写文件、执行代码或读取内存。

协议的分帧、共有字段、错误名和安全属性与 EFMR 的控制管道（`native/efmr/docs/control.md`）一致，管理器可以复用同一个客户端；命令集按 EFF 自身的能力定义，差异见[与 EFMR 的差别](#与-efmr-的差别)。

## 连接

管道名为 `\\.\pipe\EFF.Control.<pid>`，`<pid>` 是游戏进程号。经 EFFLoader 启动时，它写在 `plugin/loader-status.json` 的 `pid` 字段（`state` 为 `loaded` 时有效）。EFF 一启动就创建管道，早于游戏的 IL2CPP 就绪；日志 `plugin/eff_log.txt` 记一行 `[CONTROL-PIPE] Control pipe EFF.Control.<pid> version=<版本>`，失败时记 `[CONTROL-PIPE] Control pipe unavailable error=<Win32 错误码>`。

1. 用 `CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)` 打开。
2. 用 `SetNamedPipeHandleState` 设为 `PIPE_READMODE_MESSAGE`。
3. 核对 `GetNamedPipeServerProcessId` 等于游戏进程号。

管道一次只服务一个客户端，另一客户端连接时得到 `ERROR_PIPE_BUSY`（231），用 `WaitNamedPipeW` 等待后重试。连接后 30 秒不发请求、或 5 秒内不读应答的连接会被断开。一批请求连一次，不要长期占着。

### 谁能连接

* 只接受本机客户端（`PIPE_REJECT_REMOTE_CLIENTS`）。
* 访问列表只有 SYSTEM 和运行游戏的用户；游戏以管理员身份运行时，另加提权的 Administrators。
* 完整性标签与游戏相同，禁止更低完整性级别读写：未提权的进程连不上提权运行的游戏。
* EFF 以 `FILE_FLAG_FIRST_PIPE_INSTANCE` 建立唯一实例。名字已被别的进程占用时 EFF 不提供服务，日志记错误 5 或 231；客户端核对服务端进程号即可识破冒名者。

## 消息

每个请求是一条不超过 1024 字节的管道消息，每个应答是一条 UTF-8 JSON（不超过 1 MiB）。读到应答后再发下一个请求。

```
eff/1 <id> <命令> [<参数> ...]
```

* 请求由单个空格分隔的可打印 ASCII 词组成，末尾可带一个 LF 或 CRLF。含控制字符或非 ASCII 的消息整条判为 `malformed`，应答的 `id` 为空。
* `eff/1` 是协议版本，别的数字返回 `version`。
* `<id>` 由客户端选定并原样返回：1 到 64 个 `A-Z`、`a-z`、`0-9`、`.`、`_`、`-`。
* 数字是 0 到 4294967295 的十进制整数，不带符号或前导零。
* 参数值是不超过 32 字符的有限十进制数，如 `0.5`、`-2`、`1.5e-1`。

每个应答都有：

| 字段 | 含义 |
|---|---|
| `protocol` | 恒为 `1`。 |
| `id` | 请求的标识；读不出时为空串。 |
| `ok` | 请求生效为 `true`。 |
| `error` | 仅 `ok` 为 `false` 时出现，见[错误](#错误)。 |

客户端应忽略不认识的字段。

## 命令

| 请求 | 作用 |
|---|---|
| `status` | 报告运行库版本和状态。 |
| `reload` | 与 F10 相同：重读 `eff.ini` 和全部 Mod，重载结束后应答。 |
| `mods hide`、`mods show` | 隐藏或显示全部 Mod（F11 的显式版本），重载结束后应答。 |
| `list` | 列出当前代的 Mod 及其按键、动作和参数。 |
| `key <generation> <mod> <key>` | 按一次 Mod 的按键。 |
| `action <generation> <mod> <action>` | 执行 Mod 公开的动作。 |
| `value <generation> <mod> <value> <数值>` | 设置 Mod 的参数。 |

### status

由管道线程直接回答，游戏首帧之前或不出帧时也能答。

```json
{"protocol":1,"id":"s1","ok":true,"version":"2.0.35.4","ready":true,"generation":4,"hidden":false,"menuOnly":false,"reloading":false,"mods":12,"failures":0}
```

| 字段 | 含义 |
|---|---|
| `version` | `eff.dll` 的文件版本，与 QAQR 读到的相同。 |
| `ready` | 游戏帧在运行、控制集已装入。为 `false` 时其余命令都返回 `not_ready`。 |
| `generation` | 当前控制集的代号，见[代](#代)。 |
| `hidden` | 全部 Mod 已隐藏。 |
| `menuOnly` | `eff.ini` 的 `menu_only` 已打开。 |
| `reloading` | 有重载在进行。 |
| `mods` | 当前控制集里的 Mod 数（含独立动作/特效包）。 |
| `failures` | 带加载错误的 Mod 数。 |

状态每帧发布一次，字段可能比实际晚一帧。

### reload

与 F10 走同一条路径：后台线程重读 `eff.ini`、校验全部 Mod，游戏主线程提交新代，再经游戏模型生命周期刷新受影响的角色、武器和 UI 模型。应答在这次重载**结束**后才发，可能要几秒；剧情、过场 CG 或场景加载期间重载会等它们结束。

```json
{"protocol":1,"id":"r1","ok":true,"generation":5,"hidden":false,"mods":12,"paths":3,"owners":4,"refreshed":4,"failed":0,"ms":812.4}
```

| 字段 | 含义 |
|---|---|
| `generation` | 新的控制集代号。 |
| `hidden` | 重载后 Mod 是否隐藏。`reload` 保持隐藏状态不变。 |
| `mods` | 新控制集里的 Mod 数。 |
| `paths`、`owners` | 需要刷新的游戏资源路径数和实例数。 |
| `refreshed` | 已换成新模型的实例数。 |
| `failed` | 刷新失败的实例和路径数。新代已经生效，失败的实例在游戏下次加载它时用上新资源；详情见日志 `[DEMAND-F10-PATH-FAIL]` 等行。 |
| `ms` | 从主线程提交新代到全部刷新结束的毫秒数。 |

保留旧代时应答为 `"error":"reload_failed"`，并带 `reason` 和 `message`（运行库自己的说明，即日志 `[DEMAND-F10-REJECT]` 的 reason）：

```json
{"protocol":1,"id":"r1","ok":false,"error":"reload_failed","reason":"prepare","message":"eff.ini: 3: Unknown setting: x","generation":4}
```

| `reason` | 原因 |
|---|---|
| `prepare` | 读取或校验 `eff.ini`、Mod 文件失败，或准备期间文件又被改动。 |
| `commit` | 主线程切换到新代时失败。 |
| `unavailable` | Format 3 按需运行库没有启用。 |

一次重载尚未提交时又来了新的请求（F10、F11、管道或 Ins 外观切换），新请求取代它，几个请求都得到最后那次的结果。

### mods

`mods hide` 让受影响的角色和武器刷新为原版，`mods show` 恢复启用的 Mod。与 F11 共用同一条重载路径，所以也在刷新结束后应答，失败时的应答与 `reload` 相同。

```json
{"protocol":1,"id":"m1","ok":true,"hidden":true,"changed":true,"generation":6}
```

`hidden` 是重载结束后的实际状态；在此期间若有更晚的 F11 或 `mods` 请求，它可能与请求不同。`changed` 表示与请求到达时相比状态是否改变：Mod 已处在所请求状态时立即应答 `changed:false`，不触发重载。

### list

```json
{"protocol":1,"id":"l1","ok":true,"generation":5,"mods":[
 {"index":0,"id":"lizhiyan_outfit","root":"D:\\Game\\mods\\lizhiyan_outfit","enabled":true,"keysEnabled":true,
  "keys":[{"index":0,"id":"衣装切换","type":"cycle","key":"NUMPAD1","variable":"$switch","value":1},
          {"index":1,"id":"increase","type":"hold","key":"UP","variable":"$shape","value":0}],
  "actions":[{"index":0,"id":"ActionToggle"}],
  "values":[{"index":0,"variable":"$shape","value":0.5,"min":0,"max":1,"integer":false}]}]}
```

应答只有一行，这里为便于阅读换了行。

| 字段 | 含义 |
|---|---|
| `index` | `<mod>` 参数。 |
| `id`、`root` | Mod 的 ID 和安装目录。同一 Mod 安装多份时 `root` 不同。 |
| `enabled` | Mod 参与当前外观选择。为 `false` 时它的按键、动作、参数返回 `inactive`。 |
| `keysEnabled` | Mod 的按键开关（`key_switch_enabled` 或 Ins 勾选）。关闭时 `key` 和 `action` 返回 `unavailable`，`value` 仍可用，与 Ins 面板一致。 |
| `keys` | `mod.ini` 的按键，顺序即 `<key>` 参数。`type` 为 `cycle`、`toggle`、`press` 或 `hold`；`key` 是声明的键位；`value` 是所写变量的当前值。 |
| `actions` | 标为公开的控制程序动作，顺序即 `<action>` 参数。 |
| `values` | 可写的参数：公开且非计算的程序参数，以及旧式 `controls`。`min`、`max` 为取值范围，无界时为 `null`；`integer` 为 `true` 时只接受整数。 |

### key、action、value

与 Ins 面板的外部控件相同，但不要求游戏窗口有焦点：

* `key` 相当于按一次该键：`cycle` 前进一档，`toggle`、`press` 写入声明值。`hold` 键不能用，返回 `unsupported`。
* `action` 执行一次公开动作。
* `value` 把参数设为给定值，超出范围或类型不符返回 `range`。

结果和按键或面板操作一样保存到 Mod 的 `state.ini`。

```json
{"protocol":1,"id":"k1","ok":true}
```

## 代

`generation` 在每次重载提交新控制集时改变。`list` 给出的序号只在同一代内有效；`key`、`action`、`value` 带着别的代号时返回 `stale`，应重新 `list`。

## 错误

| `error` | 含义 |
|---|---|
| `malformed` | 请求不合格式。 |
| `version` | 协议版本不是 `1`。 |
| `too_long` | 请求超过 1024 字节。 |
| `unknown_command` | 不认识的命令。 |
| `not_ready` | 游戏帧未运行或控制集未装入。 |
| `stale` | 代号不符。 |
| `not_found` | 没有这个序号的 Mod、按键、动作或参数。 |
| `unsupported` | `hold` 键。 |
| `inactive` | Mod 未参与当前外观选择。 |
| `unavailable` | Mod 的按键开关已关闭。 |
| `range` | 参数值超出范围或类型不符。 |
| `mods_hidden` | 全部 Mod 已隐藏，按键、动作、参数不改变。 |
| `failed` | 控制程序出错，改动整体撤回；日志记 `[CONTROL-ACTION-GAP]`。 |
| `reload_failed` | 重载保留了旧代，见 `reason`。 |
| `too_large` | `list` 应答会超过 1 MiB。 |
| `timeout` | 游戏没有及时处理。 |
| `closing` | 运行库正在关闭。 |

## 时序

* 管道有自己的线程，`status` 从不等游戏。
* 其余请求在游戏主线程的下一帧处理（EFF 每帧的重载提交点，早于按键和面板命令）。`key`、`action`、`value`、`list` 当帧完成并应答；`reload`、`mods` 当帧交给重载流程，结束后应答。
* 游戏不出帧时（如最小化），普通请求最多等 10 秒，`reload`、`mods` 最多等 120 秒，然后返回 `timeout`。超时前尚未开始的请求不会再执行；已经开始的重载照常完成，结果见日志和 `status`。
* 没有请求时，每帧只比较一次已发布的状态。

## 日志

每次重载结束（F10、F11、Ins 外观切换或管道）写一行：

```
[CONTROL-RELOAD] Reload settled request=<ids> ok=1 generation=<n> hidden=<0|1> mods=<n> paths=<n> owners=<n> refreshed=<n> failed=<n> ms=<ms>
[CONTROL-RELOAD] Reload settled request=<ids> ok=0 reason=<reason> generation=<n>
```

`<ids>` 是这次重载回答的 `reload`、`mods` 请求标识，用逗号连接；只按 F10 时为空。只读日志的工具可以等含有自己标识的那一行。该行立即写盘。

另外，请求到达时记 `[CONTROL-PIPE] reload request=<id>` 或 `[CONTROL-PIPE] mods request=<id> hide|show`，`list`、`key`、`action`、`value` 记 `[CONTROL-PIPE] <命令> request=<id> result=<ok 或错误名>`。

## menu_only

`plugin/eff.ini` 的 `[Hotkeys]` 下设 `menu_only=true` 后，Mod 在 `mod.ini` 里声明的按键、动画键、事件键和作者面板键都不再响应，只能通过 Ins 面板和本管道操作；F10、F11、Ins 不受影响。默认 `false`，按 F10 生效。

## 与 EFMR 的差别

* 管道名 `EFF.Control.<pid>`，请求前缀 `eff/1`。
* EFF 没有 EFMR 的原生菜单和 `[Key…]` 脚本键，所以没有 `button`、`slider`，`list` 的结构不同；对应能力是 `key`（Mod 按键）、`action`（公开动作）、`value`（参数），都按 `<mod>` 序号再按项序号寻址。
* `status` 的 `scripts`、`nativeEntries`、`fallbackPacks` 换成 `mods`；`version` 是 DLL 文件版本，不带提交号。
* `mods hide/show` 在 EFF 里是一次生成重载，要等刷新结束才应答，失败时同 `reload`；`reload` 保持隐藏状态，不会像 EFMR 那样重新显示 Mod。
* `reload` 应答的统计字段是 EFF 的（`mods`、`paths`、`owners`、`refreshed`、`failed`），失败时多一个 `message`；`ms` 指从提交到刷新结束的时间。
* 没有 `menu_disabled` 错误；`key` 不支持 `back`，`hold` 键返回 `unsupported`。
* 日志行带 EFF 的标签 `[CONTROL-RELOAD]`，其后的文字与 EFMR 的 `Reload settled request=…` 同形。

## 示例

```
> eff/1 s1 status
< {"protocol":1,"id":"s1","ok":true,"version":"2.0.35.4","ready":true,"generation":4,"hidden":false,"menuOnly":true,"reloading":false,"mods":2,"failures":0}
> eff/1 r1 reload
< {"protocol":1,"id":"r1","ok":true,"generation":5,"hidden":false,"mods":2,"paths":1,"owners":1,"refreshed":1,"failed":0,"ms":640.0}
> eff/1 k1 key 5 0 0
< {"protocol":1,"id":"k1","ok":true}
> eff/1 v1 value 5 0 0 1.5
< {"protocol":1,"id":"v1","ok":false,"error":"range"}
> eff/1 k2 key 4 0 0
< {"protocol":1,"id":"k2","ok":false,"error":"stale"}
```

## 实现与测试

* 协议：`src/eiem_control_protocol.h`；管道：`src/eiem_control_pipe.h`（均移植自 EFMR，MIT，见 `THIRD_PARTY_NOTICES`）。
* 接入：`src/eiem_entry_control_pipe.h`（主线程处理、重载票号与结束行）、`src/eiem_entry_controls.h` 的 `ListControlPipe` / `ApplyControlPipe`、`src/eiem_entry_demand_generation_reload.h` 的结束点。
* 离线测试：`tools/diagnostics/build_control_pipe_smoke.cmd`（协议、应答、`menu_only` 解析、管道抢名/超长/非法字符/并发第二客户端/空闲断开/超时/停止）；`tools/diagnostics/build_control_panel_smoke.cmd` 的 `ControlPipeChecks`（列表、按键/参数、代号、隐藏、按键开关、`menu_only`）。
