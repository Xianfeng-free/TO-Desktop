# 多显示器回归验证

在 Windows 上运行：

```powershell
cmake --preset win-x64 -S native -B native/build/development -DATRIUM_DEVELOPMENT=ON -DATRIUM_BUILD_TESTS=ON
cmake --build native/build/development --config Release
ctest --test-dir native/build/development -C Release --output-on-failure
dotnet run --project tests/SettingsChecks -c Release
dotnet build settings/Atrium.Settings/Atrium.Settings.csproj -c Release -p:AtriumDevelopment=true
pwsh ./tools/check-localization.ps1
```

`check-localization.ps1` 检查 English 源码 key（`Tr` / `TrFormat` / `Loc.T` / `Loc.F` 以及 XAML 的 `Text` / `Title` / `Note` / `Content` / `SwitchName` 等静态文案）在 `locales/*.json` 中是否有条目、key 是否重复，以及各语言格式占位符是否一致；CI 在构建前运行同一脚本。

自动检查覆盖两端配置往返、旧配置默认值、非法输入、保存状态、时钟显秒开关（默认关闭、可单独预览），材质预设保留显示器设置、显示器枚举、断开重连回退，以及三种应用分屏规则（多窗口应用、跨屏移动、固定应用和活动标记）。原生规则使用模拟显示器和窗口，不修改系统显示布局。

全屏避让还覆盖：焦点切换到其他屏幕后保持隐藏、同屏普通应用置前后恢复、全屏窗口最小化或关闭后恢复，以及上下排列时下方屏幕的鼠标不会误唤出上方任务栏。

通知检查覆盖：旧配置默认跟随任务栏、新位置配置往返和非法值回退、弹窗与铃铛通知中心共用主屏右上角布局、通知中心顶部操作区与空列表、负坐标与不同缩放、新通知推动旧卡片下移、批量通知保持窗口尺寸稳定，以及小工作区和溢出滚动。

实际多屏还需检查：

- 两块屏幕使用不同缩放、负坐标和上下排列时，Dock 在目标屏幕底边停留后出现；中途离开和拖动时不切屏。
- “所有显示器”模式下各屏任务栏保持各自尺寸、玻璃背景和全屏避让；点击的屏幕承接开始菜单、控制中心、通知、日历与窗口预览。
- 开启“仅在主屏显示任务栏右侧元素”后，副屏的托盘、状态圆环、时钟日期、铃铛和分隔线消失，无空白占位；关闭后按各元素原有开关恢复。跨屏唤出、固定副屏和更换系统主屏时也遵循此规则。
- 分别选择三种应用显示位置，跨屏移动多窗口应用，确认图标、运行标记、预览和点击切换的窗口一致；固定项在各屏保留。
- 修改主屏、分辨率、缩放、任务栏工作区，拔插固定目标屏幕，确认没有残留任务栏，且重连后恢复。
- 保存、撤销、关闭未保存的设置窗口、重启核心，确认配置与预览租约行为一致。
- 切换桌面显示器前，台前调度收起的窗口恢复；小组件和台前调度不随 Dock 跨屏移动。
- “通知位置”切换、保存、撤销和恢复默认值后，预览与实际行为一致；右上角通知始终位于系统主屏，新通知弹入、旧通知向下让位，关闭后其余通知平滑补位，卡片下方空白不拦截桌面点击。
- 选择“主屏右上角”后，在任意屏幕点击铃铛，通知中心均在主屏右上角展开；顶部操作区固定、列表向下排列并可滚动，空列表仍显示提示。切回默认模式后恢复任务栏上方的位置。
## 多语言回归验证

`dotnet run --project tests/LocalizationChecks -c Release` 使用简化界面对象运行实际设置中心的本地化代码，不打开窗口；覆盖非中文界面、上下文与旧中文数据、资源异常和安全格式化。`tests/fixtures/locales` 下的 `x-*` 测试语言不参与打包。

`pwsh ./tools/tests/check-localization.tests.ps1` 在隔离的临时项目中验证多组复数词条、各语言占位符、真正的重复属性和损坏资源。

原生 `localization` CTest 覆盖指针有效期、并发切换语言、格式化和同一组测试资源。上述检查也会在 CI 中运行。

## Taskbar per-app volume

`taskbarAppVolume` defaults to false. Enable **Taskbar > Show on the bar > Per-app volume on the taskbar** to scroll an app's volume by 2 percentage points per notch by default (`taskbarAppVolumeStep`, configurable from 1 to 20), or Ctrl+left-click to toggle mute. Middle-click and Shift+left-click still launch a new instance. Feedback uses the existing taskbar label and disappears after 1.5 seconds or when the pointer leaves.

`ctest --test-dir native/build/win-x64 -R taskbar_audio --output-on-failure` checks full-path/AUMID matching, partial wheel deltas, the two-point default and custom-step normalization. Run `native/build/win-x64/tests/taskbar_audio_probe.exe` separately for real Core Audio integration: it creates two silent sessions belonging to the probe and an off-screen control center, verifies two-point/custom changes, volume/mute readback, clamping, request ordering, and unchanged endpoint master volume. It deliberately blocks the panel's slow-query worker and checks that the mixer still receives taskbar volume/mute changes, polls external changes, and catches up after a slider drag. Exit 77 means no default playback device (SKIP). It does not play sound, take focus or select another application's sessions.

Desktop checks before submitting the PR:

- Enable, save, reload and disable the setting; check normal click, Shift+click, middle-click and window-picker behavior.
- Scroll and Ctrl+click a playing desktop app and a browser with multiple audio streams; compare with Windows Volume Mixer. Check both muted and zero-volume sessions.
- Check an app routed to a non-default output, a pinned app closed to the tray, an app with no session, and a packaged app.
- Move away or change apps while scrolling; verify no delayed tooltip appears over another icon. Check preview dismissal, drag reordering and rapid direction changes.
- Check top/left/right taskbar placement, DPI scaling and multiple monitors. Scrolling the system status area must still control master volume.

Only sessions with an exact executable path or packaged AUMID supplied by the task model are selected. A separate helper executable with a different AUMID is not inferred from its filename. Browser web apps that share their browser's identity, cross-process sessions without a single owner, and exclusive-mode/ASIO audio are not independently controlled. No raw touchpad interception is installed; touchpads use Windows wheel messages.
