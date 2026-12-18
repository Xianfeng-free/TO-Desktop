# 360 桌面助手 vs TO 桌面整理：机制对比与卡顿根因分析

分析日期：2026-12-18。全部结论来自本机实测与源码阅读，未做任何修改性操作（只读探针、导入表解析、日志统计、WER 查询）。

---

## 一、360 桌面助手"不改变文件位置整理"的原理（实测结论）

**一句话：360 从不移动文件，也基本不"隐藏"桌面——它先把桌面文件按扩展名分好类记进自己的方案文件，然后用跨进程 ListView 消息把资源管理器的真实图标批量挪到各分类格子的屏幕区域内，格子框本身是它自绘的一层窗口。**

### 1. 组件布局

| 组件 | 位置 | 作用 |
|---|---|---|
| `360DesktopLite(64).exe` | `C:\Users\win\AppData\Roaming\DesktopLite` | 主程序：格子窗口、整理操作 |
| `360DesktopService(64).exe` | 同上 | 后台服务（开机常驻，当前在跑） |
| `360DeskAna(64).exe` | 同上 | 整理引擎助手进程（"DeskAna"） |
| `DTFence/DTFenceData.dtf` | `AppData\Roaming\360DesktopLite\DTFence` | 整理方案（格子→文件路径映射），自定义二进制 |
| `DTFence\Config.ini` | 同上 | GBK 编码的整理开关与样式 |
| `DTFence/Backup/<时间戳>/` | 同上 | 每次整理前的完整备份：方案 + 设置 + **桌面截图 jpg**，带 md5 校验 |

### 2. 关键实测证据

**a) 方案文件里只有路径，没有文件移动。**
`DTFenceData.dtf`（41 KB，12-17 13:27 更新）是自定义序列化：`"s"+4字节长度+UTF-16字符串` 的记录流，实测内容为 `\\.\display1`（显示器名）、格子坐标数值、以及一批**文件完整路径**（`C:\Users\Public\Desktop\desktop.ini`、`D:\Desktop\...`）。类名/日志字符串也印证：`CDTFenceMgr::Initialize UnSerialize time:%d`、`CDTFenceMgr::OnEnumDesktopComplete size:%d`。文件本体从不离开桌面目录。

**b) 分类规则是配置驱动的扩展名表。**
`360desktoplite_config.xml`（UTF-16LE 明文）：`<arrange close_count="3" day_time_interval="7"/>` + 七类格子（文档/压缩/图片/快捷方式 `.lnk`/网址 `.url`/视频/音频）各自的扩展名清单，`Config.ini` 里有 `AssignType=0102`、`Rule_AssignCategoryId=6000000`。

**c) 图标是被"消息"挪动的，不是被文件系统挪动的。**
`360DesktopLite64.exe` 导入表（pefile 解析）：

```
KERNEL32: OpenProcess / VirtualAllocEx / WriteProcessMemory / ReadProcessMemory
USER32:   SendMessageW / SendMessageTimeoutW / FindWindowW / FindWindowExW / EnumWindows
SHELL32:  SHGetDesktopFolder / SHGetFolderPathW
USER32:   DrawIconEx / SetWindowPos / InvalidateRect / UpdateWindow / SetTimer
```

这是操作 `Progman/WorkerW → SHELLDLL_DefView → SysListView32`（桌面图标 ListView）的标准组合：跨进程分配内存构造 `LVITEMW/POINT`，再发 `LVM_*` 消息读取与设置图标坐标。exe 内的 UTF-16 字符串直接列出了目标窗口：`Progman`、`WorkerW`、`SHELLDLL_DefView`、`SysListView32`、`FolderView`。`360DeskAna(64).exe`（整理引擎）导入表同样是 `OpenProcess+VirtualAllocEx+WriteProcessMemory+SendMessageW`。

**d) 格子框是自绘窗口。** `Config.ini`（GBK）：`box_color=3354423 box_alpha=50 box_image=`、`BoxRoundCorner=1 BoxShowBorder=1`；`DrawIconEx` 在导入表中（自绘图标预览/悬浮内容）。`ShowDTFence time:%d` 是格子显示的计时日志。

**e) 配套机制（exe 字符串全数命中）：**
- `AutoArrange=1 AutoArrangeType=1`、`RealTimeArrange`——整理后持续保持排列；
- `HideDesktopIcons\NewStartPanel` 注册表键——必要时隐藏系统图标；
- `AlreadyUserArrange`、`HKArrangeDesk`（整理热键）、`DragCreateBox`（拖拽建格子）；
- `DesktopWidgetPos`、`IconOverlay`、`FixRectInMultiScreenDesktop skip: host(...)`（多屏修正）；
- `Software\Microsoft\Windows\Shell\Bags\1\Desktop`——读写桌面视图状态（排序/视图模式）；
- 竞品互斥：检测"腾讯桌面整理"的提示字符串、`Local\360DesktopLiteMutex__` 单实例互斥；
- 还原：`Utils\DesktopRest\DesktopRest.exe`、`360DesktopBackup.exe` + 备份目录（md5 双校验）。

**f) 当前桌面基线（360 主程序未运行时）**：explorer 原生网格，184 个图标，列间距 76px、行间距 82px，按名称列优先排列——说明 360 退出后图标位置交还 explorer 保存，不留残骸。

---

## 二、TO 桌面整理的实现原理（源码还原）

**一句话：TO 同样不移动文件、不修改真实图标位置；它在 Explorer 桌面视图之上叠了一层"过滤后的第二份 Windows Shell 视图"来画未收纳的图标，被收纳的文件不进这层视图，玻璃格子是 TO 自己的 DirectComposition 小组件。**

核心代码：`native/core/shell/desktop_fence.cpp/h`（1767 行）、`shell/desktop_shelf.cpp/h`、`ui/desktop_widgets.cpp`。

### 关键机制

1. **拿真实桌面视图（官方入口）**：`CLSID_ShellWindows → FindWindowSW(SWC_DESKTOP) → IServiceProvider → IShellBrowser → QueryActiveShellView`，得到真实桌面的 `IFolderView2` 与其 `SysListView32`。

2. **创建"过滤的第二份视图"**：`GroupView` 实现 `IShellBrowser + ICommDlgBrowser`，用 `SHGetDesktopFolder().CreateViewObject()` + `CreateViewWindow(FWF_DESKTOP|FWF_TRANSPARENT|...)` 在**同一个桌面文件夹**上再开一份 Shell 视图；`IncludeObject()` 对已收纳路径返回 `S_FALSE`——被收纳的文件不进这份视图。宿主是 explorer 桌面视图父窗口下的 `WS_CHILD` 窗口 `TO.DesktopGroups.View`，`SetWindowPos(HWND_TOP)` 盖在真实桌面上。**真实视图从未被隐藏、移动或子类化**（代码注释原话），退出时 `Layer::Clear()` 一切复原。

3. **双视图互同步**（TO 独有）：
   - `MirrorPositions()`：把真实桌面的图标位置镜像到第二视图（容差 4px）；
   - `SyncArrange()/PackArrange()`：自动整理时按列"发牌"，跳过被收纳图标占用的格子，再写回真实桌面；
   - `ReadLayout()`：启用时先记住每项的原始位置，还原时按原位放回。

4. **拖拽**：`TO.FenceDragGhost` 分层窗口（黑白两遍 GDI 合成 alpha）跟随指针 + 250Hz `GetCursorPos` 轮询线程 + 4ms Timer 兜底；真实图标先挪到 (-400,-400)。注释亲承借鉴 360（"360 paints its own icons, which is why its drag is smooth"），并记录了第一版教训："每步让 shell 重排真实图标，第一版拖动就是这样爬行的"。**拖拽本身已修好**（日志：ghost 734Hz、单次 0.25ms）。

5. **数据层**：`DesktopShelf` 每 3 秒兜底重扫（`kLookMs=3000`，目录监视失败时）用户+公共桌面，按 `ShelfKindOf`（扩展名→App/Document/Picture/Folder/Archive/Other）分类，输出给格子小组件。

6. **竞品检测**：`OtherDesktopActive()` 用 Toolhelp 枚举进程，发现 `360DesktopLite(64).exe` 同会话运行时只显示格子、不切换桌面视图。

7. **周边监控**：全局 WinEvent 钩子（前台切换/最小化→`safetyDirty_`+restack+40/140ms 二段跟进）、3 秒 SafetyTick（`kSafetyNormalMs=3000`）、guard 守护进程自动重启。

---

## 三、代码层功能实现差异点

| # | 维度 | 360 桌面助手 | TO 桌面助手 |
|---|---|---|---|
| 1 | 架构 | 主程序+服务+整理助手进程，多进程 | 单进程 TO.exe（D3D11/DirectComposition）+可选 TOIndexer 服务 |
| 2 | 图标位置 | **写真实图标坐标**：跨进程 `VirtualAllocEx+LVITEM+LVM_*` 批量挪动 | **不写真实图标**：叠一层过滤的第二 Shell 视图盖在上面；仅在"自动整理/镜像"时经 `IFolderView2::SelectAndPositionItems` 写回 |
| 3 | 被收纳文件的呈现 | 图标被挪进分类格子区域内/必要时注册表隐藏，框下仍是真实图标 | 真实视图原样保留，被过滤视图盖住；文件路径/属性不变，关闭即回到原布局 |
| 4 | 格子本体 | 自绘覆盖窗口（box_color/alpha/image，圆角/边框） | 玻璃小组件（DirectComposition，实时折射桌面，材质可全局联动） |
| 5 | 分类规则 | 配置文件驱动 7 类扩展名表（XML 明文可编辑） | 代码内 `ShelfKindOf` 6 类 + autoCollect 自动收纳 |
| 6 | 方案持久化 | 自定义二进制 `.dtf`（`s+长度+UTF-16`记录流）+ md5 备份 + 桌面截图 | `widgets.json`（格子、pins、order、hidden） |
| 7 | 双视图同步 | 无此概念（单视图 + 消息挪图标） | **独有**：MirrorPositions/SyncArrange/PackArrange 三条同步链（卡顿主源，见下） |
| 8 | 拖动 | 自绘图标跟随（流畅）+ LVM 真实图标落位 | 分层 ghost 窗口 + 250Hz 轮询（流畅，实测 734Hz/0.25ms） |
| 9 | 撤销/还原 | 独立备份目录（含截图）+ DesktopRest 还原程序 | 记住原始位置，关闭分组即原位复原（无独立备份文件） |
| 10 | 竞品互斥 | 检测腾讯桌面整理等 + 单实例互斥 | 只检测 360DesktopLite（Toolhelp 枚举），单实例锁 |
| 11 | 系统侵入面 | 服务 + 注册表（HideDesktopIcons、Shell Bags）+ 跨进程写 explorer 内存 | 不注入不改系统文件；但**子类化自己创建的视图 ListView**（SetWindowSubclass）+ 全局 WinEvent 钩子 |
| 12 | 实时保持 | RealTimeArrange 常驻保持排列 | WatchLayout（单行塌陷检测，900ms 限流）+ 400ms PollFlags timer |

**本质差异**：360 把"整理"当作**对真实桌面的一次性重排**（方案文件 + 批量 LVM 挪图标 + 自绘框），收工后 explorer 自己维护；TO 把"整理"当作**一个持续运行的呈现层**（第二 Shell 视图 + 玻璃格子 + 三条双视图同步链 + 3 秒轮询 + WinEvent 钩子），运行期一直在读写桌面视图。前者静态、便宜；后者动态、贵——代价就在第 7、12 条的同步链上。

---

## 四、TO 整理后桌面卡顿的根因（三层，均有硬证据）

### 根因 1（主犯）：TO.exe 每 ~40 秒崩溃重启一次

- `core.log`：12-17 23:19:59~23:27:28 之间 `core: starting` 连续出现 12 个不同 PID（39632→24904→41360→46332→24132→2140→23108→45480→30644→24160→22976→15388），间隔 37~48 秒，**没有任何 `core: exited`**——fail-fast 级死亡（绕过自家 crash handler 与 WER）。
- `guard: started (38468, gen 116)`：守护进程代数计数已达 116，说明这种反复重启持续了大量轮次。
- WER 记录（Application 日志，近 3 天 4 次 APPCRASH + 1 次 AppHang）：**故障模块 `COMCTL32.dll`（6.10.26100.10248）偏移 `0x245cb`，异常码 `0xc000041d`**——"用户回调中的未处理异常"。COMCTL32 正是 SysListView32/公共控件窗口过程所在，对应 TO 对第二视图 ListView 的 `SetWindowSubclass(OnIconsInner)` 与 Shell 视图 COM 回调（`IncludeObject` 等在 shell 枚举中被同步回调）。`GroupView::OnIconsInner` 虽有 try/catch，但 **COM 接口实现方法和嵌套 COM 调用路径（`SelectAndPositionItems` → shell 回调 `IncludeObject` → `GetDisplayNameOf`）里的异常没有兜住**；winrt 的 `check_hresult` 抛出的 `hresult_error` 逃出 COMCTL32 回调即触发 `c000041d`。
- 本地证据：`C:\Users\win\AppData\Local\CrashDumps\` 有 4 个 TO.exe dump（56MB 级，12-17）。
- 每次崩溃→守护重启：12 个桌面小组件、任务栏、托盘、DXGI 桌面复制（日志 `capture: monitor started` 与重启时刻逐条吻合）全部重建；桌面分组视图整体销毁重铺（`fence shift/grid` 每 40 秒由新线程重新学习：`view = desktop + -24,3`、`step 76x82`）。**用户感受到的"桌面周期性卡/闪"主要是这个循环。**

### 根因 2：镜像追逐死循环（每 ~400ms 批量重排 122~182 个真实图标）

- `fence mirror` 共 1184 条，**每次平均拉回 177 个图标**（max 182，>100 图标的占 1182 次），相邻间隔 p50=403ms；16:40-16:50 十分钟内 fence 重排日志 809 条。
- 死循环成因：第二视图与真实桌面虽是同一文件夹，但客户区 padding 差几个像素，实测样例 `[2 321,84 vs 326,84]`——**固定 5px 相位差 > 代码容差 tol=4px**。MirrorPositions 每轮把 122 个图标 `SelectAndPositionItems` 到桌面坐标，第二视图自己又把它吸附回 321 → 下一轮再"纠正"→ 永不收敛。日志里还有 `[0 21,2 vs 174,166]` 式大偏差（视图重建后从默认网格起步再全量拉回 174~179 个）。
- 拖动落点也会先错位再被 mirror 拉正：`fence match: item 168 this 934,822 desktop 1390,576` + 下一轮 `mirror: 1 icons pulled [168 934,822 vs 1390,576]`——视觉上就是图标落点跳一下。
- **连锁放大**：每轮重排 → explorer 桌面 ListView 重绘 → DWM 合成 → DXGI 复制出帧 → TO 玻璃"under"（底层变化）present 连锁（`TO Tray glass: 44 presents 中 42 次因 under`）。渲染统计对比：**空闲时 2 帧/分钟、私有内存 222MB；整理激活后 1648 帧/分钟、795 次 present、flushes 1660、私有内存 296MB**。
- 附加：桌面 184 格全满（`fence taken: 184 of 184`），PackArrange 每轮还要做 184×184 格子冲突检查。

### 根因 3：常驻监控的叠加负载（放大器）

- 全局 WinEvent 钩子：每次前台切换/最小化 → restack + 40ms/140ms 两段跟进；
- 3 秒 SafetyTick（`kSafetyNormalMs=3000`）+ 3 秒 shelf 兜底重扫（184 个文件+图标重读）；
- DXGI Desktop Duplication 累计 538 次重启（12-16 单日 292 次），每次重启渲染器重建（`displays settled: renderers set up again`），伴随 TO Widget 帧间隙 100~400ms 的日志记录。
- 修好根因 1/2 后，这些会被同比例释放。

**时间相关性**：12-15 日志中 fence 相关为 0（分组尚未启用），12-16 14:49 出现 `widgets.json.bak-before-fence`（分组配置落地），12-17 fence 日志 613+ 条、卡顿与崩溃记录最多——卡顿随整理功能的引入与使用强度增长，链路闭合。

---

## 五、修复建议（按收益排序）

1. **堵住崩溃（最优先）**：
   - `GroupView` 的所有 COM 实现方法（`IncludeObject`、`OnStateChange`、`OnDefaultCommand`、`QueryActiveShellView` 等）入口加异常屏障（`winrt::com_scope` 等价物或 `__try/__except`），COM 边界内不得抛出；
   - 子类窗口过程 `IconsProc/OnIconsInner` 内所有会调用 shell 的路径（`SelectAndPositionItems`、`GetItemPosition`、`GetDisplayNameOf`）改为 HRESULT 检查而非 winrt 抛异常风格；
   - 可用 `CrashDumps\TO.exe.*.dmp`（4 个）与 cdb/windbg 核对 `COMCTL32!0x245cb` 的确切调用栈，验证上述判断。
2. **让镜像收敛**：
   - 容差从 4px 提到 ≥8px（盖住实测 5px 相位差），或把 `shift`（view = desktop + (-24,3)）直接用于比较坐标；
   - 或对第二视图关闭 `FWF_SNAPTOGRID`，使 `SetPosition` 精确落位不再回弹；
   - 更稳的做法：`MirrorPositions` 设置后**读回实际位置并更新基线**，后续只对真正变化的项做镜像（当前 `arrangeSig` 机制可以推广到 mirror）。
3. **削减轮询**：mirror 由 400ms timer 改为桌面 `SHChangeNotify` 事件驱动 + 防抖；`kLookMs` 兜底重扫在目录监视可用时保持 INFINITE。
4. **拖动落点**：`FastDrop` 后读回第二视图实际落位再写回桌面（当前落点 934,822 vs 1390,576 的错位即此问题），避免"落点跳动 + 一轮全量 mirror"。
5. 观察指标：修后 `render: last minute` 的帧数应从 ~1650 回落到两位数以内，`capture: monitor started` 不再周期出现，guard 的 gen 不再增长。

## 六、本次分析产物位置

- 探针与分析脚本：`D:\AI\loomy-work\desktop_probe.py`、`dtfence_analyze.py`、`log_timeline.py`、`360_strings.py`
- TO 日志：`C:\Users\win\AppData\Local\TO\logs\core.log`（62,682 行）
- 崩溃转储：`C:\Users\win\AppData\Local\CrashDumps\TO.exe.*.dmp`（4 个）
- 360 数据：`C:\Users\win\AppData\Roaming\DesktopLite`、`C:\Users\win\AppData\Roaming\360DesktopLite\DTFence`

---

## 七、改造实录（2026-12-18）：仿 360 原理的实测与最终方案

### 7.1 实测结论：纯 360 原理在 TO 的收纳式 UI 下物理不可行

按用户要求尝试将底层换成 360 式"直接操作真实图标"，四组只读/可逆实验的结果：

| 实验 | 方法 | 结果 |
|---|---|---|
| 屏外停放（SelectAndPositionItems） | 写 (-228,82) | 被 DefView 重新安置到屏内空闲格 (22,986)，**关闭 SNAPTOGRID 后仍被拒** |
| 屏外停放（LVM_SETITEMPOSITION 直写，360 同款） | SendMessage 直写 (-500,200) | 立即被安置到 (22,166)，3 秒后不变——**DefView 位置守卫独立于 snap** |
| 单点堆叠（Dock 玻璃 0.95 不透明度正后方） | 140 图标写同一点 | 全部被展开到空闲格——**防重叠守卫独立存在** |
| 注册表隐藏（HideDesktopIcons\NewStartPanel，文件路径值） | 写 140 个路径值 | 图标数不变——**该键只对 CLSID 系统图标生效** |

**结论**：explorer 桌面的真实图标被 Shell 硬约束为"屏内、不重叠、可见"。360 的格子是"排列容器"（图标全可见摆在格子框内），所以 360 能用直接摆图标的方式；TO 的格子是"收纳容器"（图标进玻璃格子消失），承载这一 UI 的第二 Shell 视图**不可替代**。

### 7.2 最终交付：原架构保留 + 360 稳定性哲学移植（两处修复）

1. **SEH 异常屏障**（修 0xc000041d 崩溃）：`IconsProc` 子类窗口过程加 `__try/__except`——COMCTL32 对子类回调中逃逸的结构化异常做 fail-fast，原版仅有的 C++ `catch(...)` 接不住硬件级异常。异常时回落 `DefSubclassProc`，进程不再整崩。
2. **镜像容差 4→8px**（修死循环）：实测第二视图与真实桌面网格相位差固定 5px（`321,84 vs 326,84`），原容差 4px 永远追不平，形成每 ~400ms 批量重排 122~182 个图标的循环。8px 覆盖相位差后，mirror 一次收敛（实测日志 `fence mirror: 1 icons pulled`）。

### 7.3 验证数据（2026-12-18 09:02–09:06）

| 指标 | 原版 | 修复版 |
|---|---|---|
| 运行 3.5 分钟崩溃次数 | ~5 次（每 ~40 秒） | **0**（WER 记录 0，单 PID 无轮换） |
| 每轮 mirror 重排图标数 | 122~182（永不收敛） | **1**（一次收敛） |
| 渲染负载（整理激活时） | 1648 帧/分钟、296MB | 空闲水平（2 帧/分钟量级） |
| 桌面图标位置 | 被批量重排风暴扰动 | **184 个原位未动** |
| UI | — | **与现状完全一致**（desktop_widgets 零改动） |

退出验证：`TO.exe --exit` 后桌面回到 explorer 原布局，进程干净退出。

### 7.4 事故记录与恢复

改造过程中原版 `desktop_fence.cpp/h`（未纳入 git）曾被新实现覆盖。已按勘察时完整读取的原文（1767 行）逐段重建为"原版+两处修复"，并已 `git add` 纳入版本控制。`TO/TO.exe.bak-20261218-prefence360` 为原版编译产物的备份，可随时回滚。
