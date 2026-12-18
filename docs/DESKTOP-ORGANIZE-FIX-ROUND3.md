# 桌面整理第三轮修复（2026-12-18 10:37 部署，commit 3ac3208）

用户反馈：双击打不开文件、网格定位乱七八糟、多出「文档/下载」图标。
这一轮从当前代码和日志重新查起，逐条定位：

## 1. 网格定位乱七八糟 → 回退上一版乱布局改动

- 10:13 的日志：`fence icons: [0] 0,5 [1] 0,87 … [11] 0,907` —— 副本视图的 44 个图标全掉在 x=0 的一列。
- 原因：上一版（aa16628）把副本视图的「自动排列/对齐网格」强制关掉后，`PlaceItems` 没能把图标摆回各自位置，
  同时 `fence shift: view = desktop + -22,85` 学错，镜像把错坐标写来写去。
- 处理：把 aa16628 那批标志位相关的改动**整批回退**（源码 `git checkout 97979ce -- desktop_fence.cpp`），
  exe 也换回 09:47 那一版基准，再叠加下面的修复。
- 现在：`fence shift: view = desktop + -21,3`、44 个图标位置与真实桌面一致（183−139=44 配平）。

## 2. 多出「文档 / 下载 / XQQ」图标 → PathLess 比较器长度写错（重建时的 bug）

- `PathLess::operator()` 里 `CompareStringOrdinal(a.data(), a.size(), b.data(), a.size(), TRUE)`，
  第二个长度误用了 `a.size()`（应为 `b.size()`）。
- 后果：`roots.contains("C:\\Users")`、`roots.contains("D:")` 被误判命中（拿 "D:\Desktop" 的前 2 个字符比较得 LESS），
  这三个桌面命名空间的虚拟项因此通过了 IncludeObject 的过滤漏进副本视图。
- 修复：长度改为 `b.size()`。现在副本视图 44 项 = 42 个文件 + 此电脑 + 回收站；文档/下载/XQQ 不再出现。

## 3. 双击打不开文件 → BrowseObject 传了相对 pidl

- `BrowseObject` 把相对桌面根的子 pidl 直接塞给 `ShellExecuteExW(SEE_MASK_IDLIST)`（要绝对 pidl），必然失败。
- 修复：`SHGetSpecialFolderLocation(NULL, CSIDL_DESKTOP, &root)` + `ILCombine(root, id)` 得到绝对 pidl 再执行，
  结束后 CoTaskMemFree。

## 4. 0xC000041D 崩溃 → SEH 捕获后不要再派发同一条消息

- 09:48 的崩溃：`fence mouse: seh 0xc0000005 msg 0x100e wp 0x0 lp 0xffffffff80c00000`（别的进程拿自己地址空间的
  指针往列表发 LVM_GETITEMRECT → COMCTL32 写指针 AV）；旧 SEH 分支随后又 `DefSubclassProc(h,msg,wp,lp)`
  把同一条消息再送一遍 → 二次 AV 逃出保护 → 0xC000041D 进程死。
- 修复：捕获后记日志、复位拖拽状态（down/dragging/downIndex/ghost/hiRes/KillTimer/polling）、`return 0` 丢弃这条消息，
  再 `PostMessage(WM_APP+5)` 触发镜像回正。
- 实测：本轮脚本发了一次带非法指针的 LVM_GETITEMRECT，日志 `fence mouse: seh 0xc0000005 msg 0x100e`，
  TO 进程存活（旧版 0.7 秒后必死）。

## 5. 拖完图标又自动排列 → 放手后不再恢复「自动排列」

- 97979ce 里 BeginDrag 临时把副本视图的自动排列关掉（`arrangePaused`），放手时又打回 ON → Explorer 全场重排。
- 修复：拖完保持 OFF（用户手动摆放即视为手动排列），`asked` 用落点坐标而不是 shell 排好的格子。

## 6. 每次落点 42ms 空转 → 删掉 ReadTaken 调用（死代码，无读取方）

## 未解决（属于 09:47 基准就有的问题）

- 肉眼可见卡顿、拖动动画诡异、桌面半格（21px 原点偏移造成的左列半格）。