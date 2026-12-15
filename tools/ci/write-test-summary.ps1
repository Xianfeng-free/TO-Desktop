# Appends a compact Markdown test summary to $env:GITHUB_STEP_SUMMARY (or stdout locally).
param(
    [Parameter(Mandatory)]
    [string]$Title,
    [string]$JUnitPath = '',
    [string[]]$ExtraChecks = @()
)
$ErrorActionPreference = 'Stop'

function Format-Duration([double]$Seconds) {
    if ($Seconds -ge 60.0) {
        $mins = [int][Math]::Floor($Seconds / 60.0)
        $rem = $Seconds - ($mins * 60.0)
        return ("{0}m {1:0.00}s" -f $mins, $rem)
    }
    return ("{0:0.00}s" -f $Seconds)
}

function Parse-Double([string]$Raw) {
    $val = 0.0
    if ($Raw -and [double]::TryParse($Raw, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$val)) {
        return $val
    }
    0.0
}

$sb = [System.Text.StringBuilder]::new()
[void]$sb.Append("### $Title`n`n")

if ($JUnitPath -and (Test-Path -LiteralPath $JUnitPath -PathType Leaf)) {
    [xml]$xml = [IO.File]::ReadAllText($JUnitPath)
    $cases = @($xml.SelectNodes('//testcase'))
    $passed = 0; $failed = 0; $skipped = 0; $caseTimeSum = 0.0
    $failures = [System.Collections.Generic.List[object]]::new()
    $timings = [System.Collections.Generic.List[object]]::new()

    foreach ($tc in $cases) {
        $name = [string]$tc.GetAttribute('name')
        $cls = [string]$tc.GetAttribute('classname')
        $label = if ($cls -and $cls -ne $name) { "$cls::$name" } else { $name }
        $sec = Parse-Double ($tc.GetAttribute('time'))
        $caseTimeSum += $sec
        $timings.Add([pscustomobject]@{ Label = $label; Seconds = $sec })

        $failNode = $tc.SelectSingleNode('failure | error')
        $skipNode = $tc.SelectSingleNode('skipped')
        $status = [string]$tc.GetAttribute('status')
        if ($failNode) {
            $failed++
            $msg = ([string]$failNode.GetAttribute('message')).Trim()
            if (-not $msg) { $msg = ([string]$failNode.InnerText).Trim() }
            $msg = ($msg -replace '[\r\n]+', ' ')
            if ($msg.Length -gt 200) { $msg = $msg.Substring(0, 197) + '...' }
            $failures.Add([pscustomobject]@{ Label = $label; Seconds = $sec; Message = $msg })
        } elseif ($skipNode -or $status -in @('notrun', 'skipped', 'disabled')) {
            $skipped++
        } else {
            $passed++
        }
    }

    $suiteTime = 0.0
    foreach ($suite in @($xml.SelectNodes('/testsuites | /testsuite'))) {
        $suiteTime += Parse-Double ($suite.GetAttribute('time'))
    }
    $duration = if ($suiteTime -gt 0.0) { $suiteTime } else { $caseTimeSum }

    [void]$sb.Append("| Total | Passed | Failed | Skipped | Duration |`n")
    [void]$sb.Append("| ---: | ---: | ---: | ---: | ---: |`n")
    [void]$sb.Append("| $($cases.Count) | $passed | $failed | $skipped | $(Format-Duration $duration) |`n`n")

    if ($failures.Count -gt 0) {
        [void]$sb.Append("**Failed tests**`n`n")
        foreach ($f in $failures) {
            $safeLabel = $f.Label.Replace('`', "'")
            $detail = if ($f.Message) { ": $($f.Message)" } else { '' }
            [void]$sb.Append("- ``$safeLabel`` ($(Format-Duration $f.Seconds))$detail`n")
        }
        [void]$sb.Append("`n")
    }

    if ($timings.Count -gt 0) {
        $slowest = @($timings | Sort-Object -Property Seconds -Descending | Select-Object -First 5)
        [void]$sb.Append("**Slowest tests**`n`n")
        [void]$sb.Append("| Test | Duration |`n| --- | ---: |`n")
        foreach ($s in $slowest) {
            $safeLabel = $s.Label.Replace('|', '\|').Replace('`', "'")
            [void]$sb.Append("| ``$safeLabel`` | $(Format-Duration $s.Seconds) |`n")
        }
        [void]$sb.Append("`n")
    }
} elseif ($JUnitPath) {
    [void]$sb.Append("_JUnit report not found: ``$JUnitPath``_`n`n")
}

if ($ExtraChecks -and $ExtraChecks.Count -gt 0) {
    [void]$sb.Append("**Checks**`n`n")
    foreach ($chk in $ExtraChecks) {
        if ($chk) { [void]$sb.Append("- $chk`n") }
    }
    [void]$sb.Append("`n")
}

$markdown = $sb.ToString().Replace("`r`n", "`n")
if ($env:GITHUB_STEP_SUMMARY) {
    $utf8NoBom = [Text.UTF8Encoding]::new($false)
    [IO.File]::AppendAllText($env:GITHUB_STEP_SUMMARY, $markdown, $utf8NoBom)
} else {
    Write-Output $markdown.TrimEnd("`n")
}
