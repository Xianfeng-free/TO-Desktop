# Windows x64 发布说明

## 目录分工

| 目录 | 用途 |
| --- | --- |
| native、settings | Windows 原生核心与 WinUI 设置中心 |
| assets、locales | 图标、字体、背景、默认收纳规则和语言资源 |
| tests、native/tests | 设置中心与原生回归测试 |
| tools、installer、.github | 构建、验证、安装脚本及 GitHub Actions |
| TO | 本机解压的便携版，直接运行 TO.exe，Git 忽略 |
| native/build、dist | 编译缓存和新构建产物，Git 忽略 |
| releases | 本地预览包及 SHA-256 校验值，Git 忽略 |

## 桌面分组预览

当前版本为 1.2.0，标签 v1.2.0。源码更新后需重新构建，本机 TO 目录不会自动同步。

## 发布前检查

1. 在仓库根目录运行 `git status --short` 和 `git remote -v`，核对提交内容和目标仓库。保留 LICENSE 中的上游署名。
2. 选择未使用的版本号，同步更新 native/CMakeLists.txt、native/core/core.manifest、native/core/core.rc、settings/TO.Settings/TO.Settings.csproj、settings/TO.Settings/app.manifest 和 installer/TO-Desktop.iss。
3. 在配有 Visual Studio C++、CMake、Ninja 和 global.json 指定的 .NET SDK 的 Windows 环境中执行下列命令。构建会重建 dist/TO，运行中的便携版请放在独立目录。

```powershell
pwsh ./tools/check-localization.ps1
pwsh ./tools/build.ps1 -Ninja -Tests -Zip
ctest --test-dir native/build/win-x64 -C Release -L unit --output-on-failure
pwsh ./tools/verify-package.ps1 -ZipPath "./dist/TO-1.2.0-win-x64.zip"
```

4. 手工检查首次收纳、跨组拖动、滚动、重命名、折叠、重启和退出恢复。需要安装版时，安装 Inno Setup 6 及简体中文语言文件，再编译安装脚本，产物在 dist/ 下：

```powershell
& "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe" ./installer/TO-Desktop.iss
# 产物: dist/TO桌面助手-Setup-1.2.0-x64.exe
```

5. 审核并提交源码后，推送对应的 v主版本.次版本.修订号 标签。现有 .github/workflows/release.yml 会校验版本并构建便携包、调试符号包和校验文件，生成草稿 Release。
6. 将本机构建的 `dist/TO桌面助手-Setup-<版本>-x64.exe` 上传到该 Release，核对附件与 SHA-256 后发布。
