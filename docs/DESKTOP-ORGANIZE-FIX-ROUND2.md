# 桌面整理第二轮修复（2026-12-18 09:50 部署）

上一轮只修了崩溃频率/镜像容差，没碰到你实际看到的毛病。这一轮按你截图和 core.log 逐项对根因：

## 1. 「移动的图标一刷新就又自动排列」——根因与修复 ✅

**根因（日志实锤）**：`BeginDrag` 里把副本视图的 `FWF_AUTOARRANGE` 清 0，`PollFlags` 把这个变化镜像给真实桌面视图；
`FinishDrag` 又把副本视图的 `FWF_AUTOARRANGE` 设回 1 → 再镜像 → **Explorer 立刻把整个桌面（186 个图标）重新按名字排序排一遍**。
所以每拖一次 = 桌面自动排列被打开又关上各一次；22 分钟会话里 `fence arrange: autoarrange on/off` 出现了 10 次，
而且把注册表 `Bags\1\Desktop\FFlags` 写成了 `0x40200225`（自动排列=开）并留在那里。

**修复**：
- 副本视图的 `FWF_AUTOARRANGE` / `FWF_SNAPTOGRID` 强制保持关闭（`PollFlags` 里清掉并打日志）；
- 不再把任何标志镜像到真实桌面视图；
- `Create` 时如果发现桌面带着 `FWF_AUTOARRANGE`，直接关掉并记日志（已把 FFlags 修回 `0x40200224`）；
- `BeginDrag`/`FinishDrag` 里那两段 `SetCurrentFolderFlags(FWF_AUTOARRANGE, ...)` 整个删掉；
- `WM_APP+4` 里落点判定从「自动排列开着就跟随 mine」改为永远用落点 `desk`。

**验证**：09:50 重启后 `fence view flags: 0x50200720 autoarrange=0 snap=0`，桌面 `0x40200224 autoarrange=0`，
之后日志里再没有一条 `fence arrange:` 开关记录。

## 2. 又崩了的原因（0xC000041D）——根因与修复 ✅

09:48:45 又崩了一次。日志给出完整因果：
- `09:48:44.471 fence mouse: seh 0xc0000005` → 我们的 SEH 捕获了一次访问违例；
- 然后 handler 里 `return DefSubclassProc(h, msg, wp, lp)` 把**同一个消息又交回给列表窗口**，
  第二次照样 AV，这次不在保护范围 → 进程 0xC000041D 死掉；
- 09:50 加上消息号后抓到真凶：`msg 0x100E`（`LVM_GETITEMRECT`），`lp 0xffffffff80c00000`
  —— **别的进程**（指针值像 32 位进程的地址）拿它自己的地址空间指针往桌面图表列表发 `LVM_GETITEMRECT`，
  COMCTL32 往那个地址写 → AV。不是 COM/Drag 回调里的 C++ 异常，所以第一轮加的 try/catch 挡不住。

**修复**（`desktop_fence.cpp`）：
- `IconsProc` 的 `__except` 不再二次调 `DefSubclassProc`：记日志（带 msg/wParam/lParam）→ `RecoverAfterFault()`（收尾拖拽状态/计时器/ghost）→ 直接 `return 0` 丢弃这条消息，并投递 `WM_APP+5` 让镜像把列表摆回原位。

**验证**：09:50:51 又收到一次 `seh 0xc0000005 msg 0x100e`，TO 进程活着（旧代码 0.7 秒后必死）。

## 3. 卡顿：每次落点后 UI 线程卡 40ms

**证据**：把 `fence drop:` → `fence taken:` 之间的时间差做了统计：35 次拖放 **p50 = 42 ms，max = 81 ms**。
这段时间几乎全花在 `ReadTaken()`：它通过 RPC 枚举复制视图/原始视图全部 186 项（`Item`+`GetItemPosition` 每项两次跨进程调用）；
而 `taken` 这个集合全文件**没有任何读取方**（死代码）。

**修复**：从 `WM_APP+4`（每次掉落）与 `LogIcons` 里删掉 `ReadTaken()` 调用。

## 4. 另一处顺带修正：把「半格」的嫌疑排除

`fence shift: view = desktop + -21,3` 看上去像渲染偏移，实测**不是**：
对真实桌面自己的列表发 `LVM_GETITEMRECT`，item0 也是 `(0,5,76,41)`，而它 `GetItemPosition` 是 `(22,2)`——
21px 是「列表绘制矩形 vs GetItemPosition」的固有语义差，两边一致，不是错位。
所以“半格”不来自这里；`fence grid: phase 22,2` 与桌面一致。

## 复核状态

| 项 | 修复前（09:24–09:47 你的会话） | 修复后（09:50 起） |
|---|---|---|
| 每次掉落翻转自动排列 | 10 次 `autoarrange on/off` | 0 次 |
| 桌面 FFlags 自动排列 | 0x40200225（开） | 0x40200224（关） |
| 外部 `LVM_GETITEMRECT` 致崩 | 09:48:45 崩 | 09:50:51 捕获后存活 |
| 掉落 40ms 卡顿 | 有（ReadTaken） | 该调用已删 |
| 退出后桌面图标 | 被自动排列洗过一遍 | 保持当前位置（尚未再被洗） |

已提交：`git` commit `aa16628`（只动 `native/core/shell/desktop_fence.cpp`）。
未验证的部分：鼠标拖拽的手感（免抢鼠标，没做模拟拖拽），请拖一下就知道了；若“卡顿/诡异/半格”还在，截图或说一下具体动作。