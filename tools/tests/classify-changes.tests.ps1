# Regression tests for tools/ci/classify-changes.ps1.
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$classifierScript = Join-Path $project 'tools\ci\classify-changes.ps1'
. $classifierScript

function Assert-Flags($actual, [hashtable]$expected, [string]$caseName) {
    foreach ($k in $expected.Keys) {
        if ([bool]$actual[$k] -ne [bool]$expected[$k]) {
            throw "${caseName}: expected '$k'=$($expected[$k]), got $($actual[$k])"
        }
    }
}

# 1. Docs-only PR skips heavy jobs and lint while allowing ci-gate to pass
$docsOnly = Get-ChangeClassification -EventName 'pull_request' -ChangedFiles @(
    'README.md',
    'docs/DESIGN.md',
    '.github/ISSUE_TEMPLATE/bug_report.md',
    '.github/pull_request_template.md'
)
$allFalse = @{ full = $false; lint = $false; native = $false; settings = $false; locales = $false; tools = $false; packaging = $false }
$allTrue = @{ full = $true; lint = $true; native = $true; settings = $true; locales = $true; tools = $true; packaging = $true }
Assert-Flags $docsOnly $allFalse 'docs-only-pr'

# 2. Protocol doc PR runs settings checks and lint
$proto = Get-ChangeClassification -EventName 'pull_request' -ChangedFiles @('docs/SETTINGS-PROTOCOL.md')
$expectProto = @{ full = $false; lint = $true; native = $false; settings = $true; locales = $false; tools = $false; packaging = $false }
Assert-Flags $proto $expectProto 'protocol-doc-pr'

# 3. Shared packaging fixture change marks both tools and packaging true
$pkgFixture = Get-ChangeClassification -EventName 'pull_request' -ChangedFiles @('tools/tests/package-ownership.fixtures.ps1')
$expectPkgFixture = @{ full = $false; lint = $true; native = $false; settings = $false; locales = $false; tools = $true; packaging = $true }
Assert-Flags $pkgFixture $expectPkgFixture 'packaging-fixture-pr'

# 4. Settings publish config change marks settings, packaging, and lint true
$settingsPkg = Get-ChangeClassification -EventName 'pull_request' -ChangedFiles @('settings/Atrium.Settings/Atrium.Settings.csproj')
$expectSettingsPkg = @{ full = $false; lint = $true; native = $false; settings = $true; locales = $false; tools = $false; packaging = $true }
Assert-Flags $settingsPkg $expectSettingsPkg 'settings-csproj-pr'
$settingsManifest = Get-ChangeClassification -EventName 'pull_request' -ChangedFiles @('settings/Atrium.Settings/app.manifest')
Assert-Flags $settingsManifest $expectSettingsPkg 'settings-manifest-pr'

# 4b. Indexer version/protocol changes mark native, packaging, and lint true
$expectIndexerPkg = @{ full = $false; lint = $true; native = $true; settings = $false; locales = $false; tools = $false; packaging = $true }
Assert-Flags (Get-ChangeClassification -EventName 'pull_request' -ChangedFiles @('native/indexer/service/indexer.rc.in')) `
    $expectIndexerPkg 'indexer-rc-pr'
Assert-Flags (Get-ChangeClassification -EventName 'pull_request' -ChangedFiles @('native/indexer/index_protocol.h')) `
    $expectIndexerPkg 'indexer-proto-pr'

# 5. Direct push to main, schedule, workflow_dispatch, and ForceFull always run full CI (even for docs)
$mainPush = Get-ChangeClassification -EventName 'push' -ChangedFiles @('README.md')
Assert-Flags $mainPush $allTrue 'main-push-always-full'
$releaseCall = Get-ChangeClassification -EventName 'pull_request' -ForceFull $true -ChangedFiles @('README.md')
Assert-Flags $releaseCall $allTrue 'force-full'

# 6 & 7. Real temporary git repo: moving a file out of native/ into docs/ still marks native=true (--no-renames),
#        and missing base ref falls back to full=true.
$tempRoot = Join-Path ([IO.Path]::GetFullPath([IO.Path]::GetTempPath())) ('Atrium-classify-tests-' + [Guid]::NewGuid().ToString('N'))
try {
    $bare = Join-Path $tempRoot 'origin.git'
    $work = Join-Path $tempRoot 'work'
    New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null
    & git init --bare -q $bare
    & git clone -q $bare $work
    & git -C $work config user.email 'test@example.com'
    & git -C $work config user.name 'Test'
    & git -C $work checkout -q -b main
    New-Item -ItemType Directory -Path (Join-Path $work 'native\core'), (Join-Path $work 'docs') -Force | Out-Null
    Set-Content -LiteralPath (Join-Path $work 'native\core\sample.cpp') -Value 'int f() { return 0; }'
    & git -C $work add -A
    & git -C $work commit -q -m 'base'
    & git -C $work push -q -u origin main 2>$null
    & git -C $work checkout -q -b feature
    & git -C $work mv 'native/core/sample.cpp' 'docs/sample.md'
    if ($LASTEXITCODE -ne 0) { throw 'git mv failed in fixture repo' }
    & git -C $work commit -q -m 'move native file to docs'

    $renameRaw = & $classifierScript -EventName 'pull_request' -BaseRef 'main' -RepoRoot $work
    if ($LASTEXITCODE -ne 0) { throw "git-mv-out-of-native: expected classifier exit 0, got $LASTEXITCODE" }
    $renameOut = $renameRaw | ConvertFrom-Json -AsHashtable
    $expectRename = @{ full = $false; lint = $true; native = $true; settings = $false; locales = $false; tools = $false; packaging = $false }
    Assert-Flags $renameOut $expectRename 'git-mv-out-of-native'

    $missingRaw = & $classifierScript -EventName 'pull_request' -BaseRef 'nonexistent-branch' -RepoRoot $work
    if ($LASTEXITCODE -ne 0) { throw "missing-base-fallback: expected classifier exit 0, got $LASTEXITCODE" }
    $missingBase = $missingRaw | ConvertFrom-Json -AsHashtable
    Assert-Flags $missingBase $allTrue 'missing-base-fallback'
} finally {
    if (Test-Path -LiteralPath $tempRoot) {
        Get-ChildItem -LiteralPath $tempRoot -Recurse -Force -File |
            Where-Object { $_.Attributes -band [IO.FileAttributes]::ReadOnly } |
            ForEach-Object { $_.Attributes = [IO.FileAttributes]::Normal }
        Remove-Item -LiteralPath $tempRoot -Recurse -Force
    }
}

Write-Host 'Change classifier regressions passed (8 cases).'
exit 0
