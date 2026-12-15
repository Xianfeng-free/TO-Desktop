# Classifies git diff changes for GitHub Actions path filtering and PR fast-tiering.
param(
    [string]$EventName = '',
    [string]$BaseRef = '',
    [switch]$ForceFull,
    [string]$RepoRoot = (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)),
    [string[]]$ChangedFiles = $null,
    [string]$GitHubOutput = ''
)
$ErrorActionPreference = 'Stop'

function Get-ChangeClassification {
    param(
        [string]$EventName = '',
        [bool]$ForceFull = $false,
        [string[]]$ChangedFiles = @(),
        [bool]$BaseUnavailable = $false
    )

    if ($ForceFull -or $EventName -ne 'pull_request' -or $BaseUnavailable) {
        return [ordered]@{
            full      = $true
            lint      = $true
            native    = $true
            settings  = $true
            locales   = $true
            tools     = $true
            packaging = $true
        }
    }

    $norm = @($ChangedFiles | ForEach-Object { ([string]$_).Trim().Replace('\', '/') -replace '^\./', '' } | Where-Object { $_ })
    $matchAny = {
        param([string]$pattern)
        [bool]($norm | Where-Object { $_ -match $pattern } | Select-Object -First 1)
    }

    $pureDocsRx = '^(?:docs/(?!SETTINGS-PROTOCOL\.md$)|[^/]+\.md$|\.github/ISSUE_TEMPLATE/|\.github/pull_request_template\.md$)'
    $full = & $matchAny '^(\.github/workflows/(build|release)\.yml|global\.json|Directory\.[^/]+|native/CMakeLists\.txt|native/CMakePresets\.json|tools/ci/.*)$'
    $lint = $full -or [bool]($norm | Where-Object { $_ -notmatch $pureDocsRx } | Select-Object -First 1)

    $pkgPatterns = @(
        'tools/build\.ps1$',
        'tools/Uninstall\.ps1$',
        'tools/verify-package\.ps1$',
        'tools/[Uu]pdate',
        'tools/tests/(update|uninstall|verify-package)\.tests\.ps1$',
        'tools/tests/package-ownership\.fixtures\.ps1$',
        'settings/Atrium\.Settings/(Atrium\.Settings\.csproj|app\.manifest|Properties/.*)$',
        'native/core/(core\.manifest|core\.rc)$',
        'native/indexer/service/indexer\.rc\.in$',
        'native/indexer/index_protocol\.h$',
        'assets/',
        'LICENSE$'
    )
    $pkgRx = '^(' + ($pkgPatterns -join '|') + ')'

    return [ordered]@{
        full      = $full
        lint      = $lint
        native    = (& $matchAny '^native/')
        settings  = (& $matchAny '^(settings/|tests/|docs/SETTINGS-PROTOCOL\.md$)')
        locales   = (& $matchAny '^(locales/|tests/fixtures/locales/)')
        tools     = (& $matchAny '^(tools/|\.clang-tidy$|\.clang-format$|\.editorconfig$|\.gitattributes$)')
        packaging = (& $matchAny $pkgRx)
    }
}

function Resolve-CiChanges {
    param(
        [string]$EventName = '',
        [string]$BaseRef = '',
        [switch]$ForceFull,
        [string]$RepoRoot = (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)),
        [string[]]$ChangedFiles = $null
    )

    if ($ForceFull -or $EventName -ne 'pull_request') {
        return Get-ChangeClassification -EventName $EventName -ForceFull:([bool]$ForceFull)
    }

    if ($null -ne $ChangedFiles) {
        return Get-ChangeClassification -EventName $EventName -ChangedFiles $ChangedFiles
    }

    if (-not $BaseRef) {
        Write-Host 'Missing pull_request base ref; falling back to full CI.'
        return Get-ChangeClassification -EventName $EventName -BaseUnavailable $true
    }

    $base = "origin/$BaseRef"
    & git -C $RepoRoot rev-parse --verify --quiet "$base^{commit}" *> $null
    if ($LASTEXITCODE -ne 0) {
        $global:LASTEXITCODE = 0
        Write-Host "Base ref $base unavailable; falling back to full CI."
        return Get-ChangeClassification -EventName $EventName -BaseUnavailable $true
    }
    & git -C $RepoRoot merge-base $base HEAD *> $null
    if ($LASTEXITCODE -ne 0) {
        $global:LASTEXITCODE = 0
        Write-Host "No common ancestor with $base; falling back to full CI."
        return Get-ChangeClassification -EventName $EventName -BaseUnavailable $true
    }

    # --no-renames emits both old and new paths so moving a file out of native/ or settings/ still triggers its checks.
    $rawChanged = @(& git -C $RepoRoot -c core.quotepath=false diff --no-renames --name-only "$base...HEAD")
    if ($LASTEXITCODE -ne 0) {
        $global:LASTEXITCODE = 0
        Write-Host "git diff failed for $base...HEAD; falling back to full CI."
        return Get-ChangeClassification -EventName $EventName -BaseUnavailable $true
    }
    return Get-ChangeClassification -EventName $EventName -ChangedFiles $rawChanged
}

if ($MyInvocation.InvocationName -ne '.') {
    $result = Resolve-CiChanges -EventName $EventName -BaseRef $BaseRef -ForceFull:$ForceFull -RepoRoot $RepoRoot -ChangedFiles $ChangedFiles
    if ($GitHubOutput) {
        $lines = foreach ($k in $result.Keys) { "$k=$($result[$k].ToString().ToLowerInvariant())" }
        $lines | Out-File -FilePath $GitHubOutput -Append -Encoding utf8
    } else {
        $result | ConvertTo-Json -Compress
    }
    exit 0
}
