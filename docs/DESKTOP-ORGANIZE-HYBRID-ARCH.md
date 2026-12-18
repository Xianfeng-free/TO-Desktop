# 桌面整理模块改造：外壳自绘 + 输入区依赖 OLE 的混合架构

日期：2026-12-18。对应 commit 之前的本地改动；参照物是 360 桌面助手"反馈窗口"的实测结论
（MiniUI 自绘外壳 + RICHEDIT20W/IRichEditOleCallback 的 OLE 输入区）与 360 桌面整理的交互原理
（[DESKTOP-ORGANIZE-360-VS-TO.md](DESKTOP-ORGANIZE-360-VS-TO.md)），以原理为参考而非照搬界面。

---

## 一、职责边界（四条，外加数据模型）

```
native/core/shell/organize/
├── organize_model.h        数据模型：OrganizePlan/Box/Pin（v2），与 WidgetContent 双向投影
├── organize_paint.h/.cpp   外壳绘制：Skin（窗口皮肤/图标容器/分组样式/选中态/交互反馈）
├── organize_dispatch.h/.cpp 消息分发：WM_APP 协议、定时器、SEH 收口
├── organize_input.h/.cpp   输入区域：EditHost（RichEdit20W 弹出式宿主，OLE 输入）
└── organize_ole.h/.cpp     OLE 依赖：全部 COM 接口实现（拖放 + 输入区 OLE 回调）
```

| 模块 | 拥有 | 禁止 |
|---|---|---|
| **外壳绘制**（organize_paint） | 五类视觉的全部取值：窗口皮肤（玻璃卡片、圆角 24、内边距 16、描边 1）、图标容器（名称行 18、Caption、行距推导）、分组样式（标题 Headline、计数 Caption、筛选胶囊 24/胶囊圆角）、选中态（强调色底板 12/0.28）、交互反馈（Hover 20%/Press 28%、拖动放大 1.08）；全部来自 `design_tokens.h`（DESIGN.md §5–§10）或可写成推导式 | 不读消息、不碰 COM、不自造数值 |
| **消息分发**（organize_dispatch） | `msg::kBeginDrag/kHitTest/kPollCursor/kSettleItem/kMirror`（原散落的 `WM_APP+1..5`）、`timer::kDragBeat/kRelook/kFlagPoll`（8/7/9）、SEH 收口 `LogSehDrop` | 不处理任何消息本身（路由表在 GroupView::OnIcons，逐条注明语义） |
| **输入区域**（organize_input） | `EditHost`：独立无边框弹出的 `RichEdit20W`（父窗是穿透代理，不能做其子窗），IME/选区/剪贴板由系统控件承担；接受 OLE 拖入文件（CF_HDROP → 路径文本）、Enter 提交、Esc 放弃 | 不自己画字（外壳只画底板），不做拖放策略 |
| **OLE 依赖**（organize_ole） | 整理层全部 IUnknown 实现：`FenceDragData`(IDataObject)、`FenceDropSource`(IDropSource)、`FenceDropTarget`+`FenceDropSink`、`EditOleCallback`(IRichEditOleCallback)、DROPDESCRIPTION/IsShowingText 等拖图管理器私有格式；`ORGANIZE_COM_TRY/CATCH` 异常契约 | 不含业务策略（sink 接口交回视图层），任何方法不得让异常逃出 COM 边界 |
| **数据模型**（organize_model） | `Plan/Box/Pin`（`kPlanVersion = 2`）、`BoxFromContent/ApplyToContent` 投影、`CommitTitle` 唯一裁剪规则、`DefaultTitle` | 不解析 JSON（存储层仍是 widget_storage 的 widgets.json） |

**集成点**（现文件如何落在边界上）：
- `desktop_fence.cpp`：删除了内嵌的 OLE 块（257 行），`using organize::*` + `namespace msg/timer` 别名；`IconsProc` 的 SEH 块改调 `organize::LogSehDrop`（行为不变：记录后丢弃消息 + RecoverAfterFault + 镜像回正）。
- `widget_extra_faces.cpp`：`kPad/kHeaderH/kNameH` 与五类视觉改从 `organize::Skin` 取值；选中态走 `organize::SelectionFill`，悬停/按下走 `organize::FeedbackFill`（转发 `kit::Plate`，即 DESIGN §9 的同一实现）。
- `widget_input.cpp`：`StartTitleEdit`（新）把"重命名分组"接到 `EditHost`；`EndEdit` 提交时从宿主取文本并用 `organize::CommitTitle` 裁剪；宿主创建失败时回退旧的自绘输入路径（`content.oleEdit` 标志区分）。
- `desktop_widgets.cpp`：`Paint` 记录 `editTheme_`（当帧墨色）供输入区取字色。

## 二、关键接口

```cpp
// organize_paint
struct Skin { static constexpr float pad, radius, nameH, headerH, titleType, /*…*/ selectionRadius, hoverAlpha, dragScale; };
D2D1_COLOR_F FeedbackFill(const Theme&, const kit::State&);   // §9 hover/press 底板
D2D1_COLOR_F SelectionFill(const Theme&);                     // 选中强调色底板

// organize_dispatch
namespace msg  { kBeginDrag, kHitTest, kPollCursor, kSettleItem, kMirror; }   // WM_APP+1..5
namespace timer{ kDragBeat, kRelook, kFlagPoll; }                             // 8/7/9
void LogSehDrop(unsigned exceptionCode, UINT msg, WPARAM wp, LPARAM lp);

// organize_input
class EditHost {
    bool Create(HWND owner, HINSTANCE, bool multiLine, unsigned limit);
    void SetBounds(const RECT&); void SetFont(const wchar_t* face, float pxHeight, bool bold);
    void SetText(const std::wstring&); std::wstring GetText() const;
    void Show(bool); void Focus(); void SelectAll();
    std::function<void()> onCommit;   // Enter（单行）或失焦
};

// organize_ole
struct FenceDragData : winrt::implements<FenceDragData, IDataObject>;      // CF_HDROP + 私有格式
struct FenceDropSource : winrt::implements<FenceDropSource, IDropSource>;
struct FenceDropSink { virtual HRESULT OnOleDragEnter/Over/Leave/Drop(...) = 0; };
struct FenceDropTarget : winrt::implements<FenceDropTarget, IDropTarget>;  // 转发给 sink
struct EditOleCallback : IRichEditOleCallback;                             // 手写 IUnknown（SDK 头无 GUID）
#define ORGANIZE_COM_TRY / ORGANIZE_COM_CATCH(hr)                          // COM 边界异常契约

// organize_model
struct Plan { int version; std::vector<Box> boxes; };
Box BoxFromContent(const std::wstring& id, WidgetKind, const WidgetContent&);
void ApplyToContent(const Box&, WidgetContent&);
std::wstring CommitTitle(const std::wstring& draft);
```

## 三、数据结构调整

- **`WidgetContent` 增加一个瞬态字段** `bool oleEdit`（不入库）：为 true 时外壳只画标题底板，文字/光标由输入区宿主负责。默认 false，旧数据零迁移。
- **`organize_model.h` 新增 v2 规范模型**（`Plan/Box/Pin`）。物理存储不变——仍是 `widgets.json` 的 group 条目（`groupTitle`/`pins`/`hidden`/`order`/`hideNames`/`autoCollect`/`filterLocked`/`text`），`BoxFromContent/ApplyToContent` 是唯一投影口。**schema 演进规则**：字段增删先改模型并升 `kPlanVersion`，widget_storage 保持向后读；旧版本字段一律可缺省。
- 标题裁剪规则收敛为 `CommitTitle` 一处（原 StartEdit/EndEdit 两处内联裁剪删除）。

## 四、兼容性风险

| 风险 | 说明 | 缓解 |
|---|---|---|
| RichEdit20W/msftedit 不可用（精简系统） | 输入区宿主创建失败 | `StartTitleEdit` 返回 false → 自动回退旧的自绘输入路径（唯一保留的 fallback，行为与改造前一致） |
| COM 边界异常 | 0xC000041D fail-fast 的历史根因（见 ROUND 文档） | OLE 层所有接口方法包在 `ORGANIZE_COM_TRY/CATCH`；子类窗口过程的 SEH 收口不变，日志经 `LogSehDrop` |
| 拖放语义回归 | OLE 拖放链路（ROUND4）刚修好 | OLE 块为**原样搬迁**（逐行等价，仅加异常包裹与命名空间），DoDragDrop/ROPDESCRIPTION/插入标记逻辑零改动 |
| 穿透代理 vs 输入焦点 | `editHost_` 是空区域穿透窗，RichEdit 不能做其子窗 | 宿主做成独立 WS_POPUP（WS_EX_TOOLWINDOW），owner 挂 host_；焦点恢复逻辑已兼容（`fieldFg` 分支） |
| 标题字号变化 | 分组标题按 DESIGN §2 统一为 Headline（13→15，紧凑盒仍 Footnote） | 这是"分组样式统一"的要求本身；行高 40 装得下 15/20 行高；Title/Edit 字号同源（`Skin::titleType`） |
| 未提交的在途改动 | 工作区原有收纳盒交互改动（折叠/双击/跨盒拖拽） | 全部保留；`widget_input.cpp` 的修改是增量插入，未触碰在途 diff 的函数体 |
| 多屏/缩放 | 输入区字体按 `titleType × surface->Scale()` 传像素高 | 与外壳文字同 token 同缩放；回归时重点测 150%/200% |

## 五、验证要点

**已验证（本次）**
1. 全量编译通过（`to_core_lib.lib` + `TO.exe` + 全部测试 exe，/W4 /WX）。
2. `to_unit_tests` **409/409 通过**（含 widget_layout 在途改动的用例）；`to_render_tests` 29/29 通过。
3. 桌面整理旧链路回归见 ROUND2–4 文档的既有断言（mirror 收敛、SEH 存活、OLE 拖放）。

**待部署后手工验证（需要桌面会话）**
1. 右键收纳盒 →「重命名分组」：输入法组合正常、Enter/失焦提交、Esc 放弃、空标题回默认名。
2. 重命名时拖一个文件到标题框：路径文本插入；粘贴多行文本只留单行。
3. 拖拽整理回归：图标拖起（拖图/「移动到 %1」气泡）、文件夹落放、插入标记、Esc 取消回原位。
4. 选中态/悬停反馈与 DESIGN §9 一致：悬停底板渐进 20/s、按下加深、选中强调色；亮/暗壁纸下字色自动切换。
5. 关闭"桌面整理"开关：收纳盒隐藏、还原桌面，重启 TO 后 widgets.json 兼容（旧字段照读）。
6. 稳定性：`core.log` 无 `seh`/崩溃新增；guard 代数不增长；整理激活时帧率保持空闲量级（见 360-VS-TO §7.3 指标）。

**观察指标**（core.log）：`fence mirror` 一次收敛（≤2 icons pulled）、无 `autoarrange on/off`、`fence drag: drop description` 正常、`organize input:` 无错误行。
