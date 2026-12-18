# 桌面整理：拖动反馈改为 360 同款 OLE 拖放（2026-12-18 11:32 部署，commit b001737）

用户确认「按 360 的来」：360 桌面助手的拖动反馈走的是真正的 OLE 拖放
（360DesktopLite64.exe 里导入 DoDragDrop/RegisterDragDrop/RevokeDragDrop/DragQueryFileW/SHFileOperationW，
有 CLSID_DragDropHelper / IID_IDropTargetHelper GUID，和 "DropDescription"/"移动到 %1"/"复制到 %1"/"用 %1 打开" 字符串）。
本次把 TO 整理层的自绘 ghost 拖动改成同一套。

## 改了什么（全在 native/core/shell/desktop_fence.cpp）

1. 拖起时不再画自己的 ghost 窗，改为：
   - 建 CF_HDROP 的 IDataObject（FenceDragData，支持任意 HGLOBAL 私有格式 **和 IStream**——
     拖图管理器会往里塞 DragContext 流，之前只收 HGLOBAL 导致 InitializeFromBitmap = E_OUTOFMEMORY）；
   - IDragSourceHelper2::SetFlags(DSH_ALLOWDROPDESCRIPTIONTEXT) + InitializeFromBitmap 挂拖图
     （ComposeGhost 的 DIB section 要用 CreateBitmap 转一手，直接传 DIB 也是 E_OUTOFMEMORY）；
     之后置 IsShowingText=1 / DisableDragText=0（照 .NET DragDropHelper 的做法）；
   - 调 DoDragDrop（FenceDropSource：Esc→CANCEL，松键→DROP，GiveFeedback 用系统光标）。
2. 拖动中把副本视图 list 本身 RegisterDragDrop 注册成临时 drop target（拖完 Revoke）：
   - DragOver 里按指针位置分类并写 DROPDESCRIPTION：
     - 文件夹 → DROPIMAGE_MOVE，「移动到 %1」+ 文件夹名，高亮该图标；
     - 程序/.lnk→exe → DROPIMAGE_LINK，「用 %1 打开」+ 名字；
     - 图标之间空白 → 插入模式，LVM_SETINSERTMARK 画插入线（前/后按指针在图标中心上/下）；
     - 其它空白 → 「移动到 %1」+「桌面」，就近格子落下；
     - 不支持的目标（普通文件图标）→ DROPEFFECT_NONE。
   - Ctrl 按下：文件夹目标变「复制到 %1」+ DROPEFFECT_COPY。
   - 回调全部 try/catch（不走窗口过程那层 SEH 保护）。
   - WM_CAPTURECHANGED / TickDrag / mouse move 在 OLE 拖放期间忽略（OLE 接管 capture 与鼠标）。
3. Drop 的落点动作：
   - 文件夹目标：SHFileOperationW FO_MOVE（Ctrl 时 FO_COPY，FOF_ALLOWUNDO|NOCONFIRMATION|NOERRORUI）
   - 程序目标：ShellExecuteW 目标 exe + 文件的引号参数
   - 插入：InsertAt(k) —— 拖入项占第 k 个可见项的格子，其后各项按列优先列序顺次挪到下一个空闲格；
     避开隐藏（收纳中）图标占用的格子；副本视图 + 真实桌面同时 SelectAndPositionItems。
   - 空白处：SnapToGrid 落最近格（沿用原有“超 18px 算推一格”的语义，用 grab 偏移还原原逻辑）。
4. Esc 取消 / 拖到别处：图标回原位（PlaceAt originShell）。

## 实测（程序化鼠标 SendInput，拖后 Esc 取消）

- DoDragDrop 全程正常返回；Esc 取消 → `OLE drop effect 0x00000000 ... hr=0x00040101`，图标回原位。
- hover 分类/描述都按预期：`fence hover: kind=1 ... label=执手锁`，
  `fence drag: drop description type=2 msg=[移动到 %1] insert=[执手锁] hr=0x0`。
- `InitializeFromBitmap 0x00000000`、`DragEnter 0x00000000`（修掉流支持后）。
- 拖动图（半透明图标+名字）在带分层窗口的截屏里能看到（drag_hover4.png）。
- 一次测试里真的落了「插入」：`fence insert: item 2 -> slot 12 of 43 ... 43 icons dealt` → 之后可见图标从 44 变 43/41；
  以及几次 shift-push 落点（光标右移超过 18px → 挪到右邻格）。
- 用户自己拖的那几次（11:18:01~07）也正常走了新链路：`fence drop: move item 28 into D:\Desktop\新建文件夹 (5) -> 1`、
  `place item 29 at 250,248`、`place item 27 at 250,84` —— 文件夹移动/落格都成功。

## 仍未确认 / 待办

- 「移动到 xx」的文字气泡：DROPDESCRIPTION 写进去了（helper 每帧 GetData 读取、IsShowingText 也置了），
  但截屏里**还没看到那行文字**（拖图与高亮可见）。可能是 helper 的拖图窗口文字绘制条件还没满足，下一步从这里查。
- 测试副作用：图标布局被改过（插入让位 1 次 + 几次推一格）。要恢复可再拖回或“自动排列”一次。

## 其他发现（过程）

- 日志 11:23 起会滚动（core.log → core.1.log）。
- IsShowingText / DisableDragText / UsingDefaultDragImage / IsComputingImage / DragContext / DragImageBits /
  DragSourceHelperFlags 等是 shell 拖图管理器的私有格式名。