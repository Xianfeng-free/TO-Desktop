# File line-count (SLOC) policies and comment-aware counters dot-sourced by tools/lint.ps1.
# Two-tier limits replace the flat 800-physical-line cap so comments, blank lines, and tests are
# never penalized while keeping a generous safety net against unmaintainable monoliths.

$script:FileSlocPolicies = @(
    # Production source (C++, HLSL, C#, PowerShell tooling): warn at 1000 SLOC, fail at 1500 SLOC.
    @{
        Kind   = 'prod'
        Regex  = '^(?:native/(?:core|indexer)/.*\.(?:cpp|h|hlsl)|settings/.*\.cs|tools/(?!tests/).*\.ps1)$'
        Warn   = 1000
        Fail   = 1500
        IsTest = $false
    },
    # Declarative XAML views: attribute indentation/wrapping adds volume, so allow more headroom.
    @{
        Kind   = 'xaml'
        Regex  = '^settings/.*\.xaml$'
        Warn   = 1200
        Fail   = 1800
        IsTest = $false
    },
    # Test suites (native/tests, tests, tools/tests; tests/fixtures is excluded by caller):
    # tests grow naturally with regression cases, so warn at 2000 SLOC with no hard fail.
    @{
        Kind   = 'test'
        Regex  = '^(?:native/tests/.*\.(?:cpp|h|hlsl)|tests/(?!fixtures/).*\.(?:cpp|h|hlsl|cs|xaml|ps1)|tools/tests/.*\.ps1)$'
        Warn   = 2000
        Fail   = $null
        IsTest = $true
    }
)

function Get-FileSlocPolicy([string]$rel) {
    $norm = $rel.Replace('\', '/') -replace '^\./', ''
    foreach ($p in $script:FileSlocPolicies) {
        if ($norm -match $p.Regex) {
            return [pscustomobject]@{
                Kind   = $p.Kind
                Warn   = $p.Warn
                Fail   = $p.Fail
                IsTest = $p.IsTest
            }
        }
    }
    $null
}

function Step-CppSplice([string]$text, [int]$len, [int]$idx, [ref]$lineRef) {
    while ($idx + 1 -lt $len -and $text[$idx] -eq '\' -and $text[$idx + 1] -eq "`n") {
        $idx += 2
        $lineRef.Value++
    }
    $idx
}

function Measure-CppSloc([string[]]$lines) {
    $norm = @($lines | ForEach-Object { $_.TrimEnd("`r") })
    $text = $norm -join "`n"
    $len = $text.Length
    if (-not $len) { return 0 }
    $codeLines = [System.Collections.Generic.HashSet[int]]::new()
    $codeSpecial = [char[]]@('/', '"', "'", '\', "`n")
    $blkSpecial = [char[]]@('*', "`n")
    $strSpecial = [char[]]@('\', '"', "`n")
    $chrSpecial = [char[]]@('\', "'", "`n")
    $i = 0
    $lineNo = 1
    while ($i -lt $len) {
        $hit = $text.IndexOfAny($codeSpecial, $i)
        if ($hit -lt 0) {
            if ($text.Substring($i).Trim().Length -gt 0 -and $norm[$lineNo - 1].Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
            break
        }
        if ($hit -gt $i -and $text.Substring($i, $hit - $i).Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
        $ch = $text[$hit]
        if ($ch -eq "`n") {
            $i = $hit + 1
            $lineNo++
            continue
        }
        if ($ch -eq '\') {
            if ($hit + 1 -lt $len -and $text[$hit + 1] -eq "`n") {
                $i = $hit + 2
                $lineNo++
                continue
            }
            [void]$codeLines.Add($lineNo)
            $i = $hit + 1
            continue
        }
        if ($ch -eq '/') {
            $nextLine = $lineNo
            $next = Step-CppSplice $text $len ($hit + 1) ([ref]$nextLine)
            if ($next -lt $len -and $text[$next] -eq '/') {
                $i = $next + 1
                $lineNo = $nextLine
                while ($i -lt $len) {
                    $nl = $text.IndexOf("`n", $i)
                    if ($nl -lt 0) { $i = $len; break }
                    # ISO C++ Phase-2 splices any '\' right before '\n', regardless of preceding backslashes.
                    $spliced = ($nl -gt $i -and $text[$nl - 1] -eq '\')
                    $i = $nl + 1
                    $lineNo++
                    if (-not $spliced) { break }
                }
                continue
            }
            if ($next -lt $len -and $text[$next] -eq '*') {
                $i = $next + 1
                $lineNo = $nextLine
                while ($i -lt $len) {
                    $bHit = $text.IndexOfAny($blkSpecial, $i)
                    if ($bHit -lt 0) { $i = $len; break }
                    if ($text[$bHit] -eq "`n") {
                        $i = $bHit + 1
                        $lineNo++
                        continue
                    }
                    $afterStarLine = $lineNo
                    $afterStar = Step-CppSplice $text $len ($bHit + 1) ([ref]$afterStarLine)
                    if ($afterStar -lt $len -and $text[$afterStar] -eq '/') {
                        $i = $afterStar + 1
                        $lineNo = $afterStarLine
                        break
                    }
                    $i = $bHit + 1
                }
                continue
            }
            [void]$codeLines.Add($lineNo)
            $i = $hit + 1
            continue
        }
        [void]$codeLines.Add($lineNo)
        if ($ch -eq "'") {
            # Guard C++14 digit separators (e.g. 1'000'000) without swallowing char literals like L'x'.
            $winStart = [Math]::Max(0, $hit - 3)
            $prefix = $text.Substring($winStart, $hit - $winStart)
            $hasCharPrefix = $prefix -cmatch '(?:^|[^0-9A-Za-z_])(?:u8|[LuU])$'
            if ($hit -gt 0 -and $text[$hit - 1] -cmatch '[0-9A-Za-z_]' -and -not $hasCharPrefix) {
                $i = $hit + 1
                continue
            }
        }
        if ($ch -eq '"') {
            # Raw strings [u8|L|u|U]?R"delim(...)delim" suspend phase-2 backslash-newline splicing.
            $winStart = [Math]::Max(0, $hit - 4)
            $beforeQuote = $text.Substring($winStart, $hit - $winStart)
            if ($beforeQuote -cmatch '(?:^|[^0-9A-Za-z_])(?:u8|[LuU])?R$' -and
                $text.Substring($hit, [Math]::Min(24, $len - $hit)) -cmatch '^"([^()\\\s]{0,16})\(') {
                $delim = $Matches[1]
                $rawEnd = ")$delim`""
                $bodyStart = $hit + 2 + $delim.Length
                $end = $text.IndexOf($rawEnd, $bodyStart, [StringComparison]::Ordinal)
                $stopAt = if ($end -lt 0) { $len } else { $end + $rawEnd.Length }
                $scan = $hit
                while ($scan -lt $stopAt) {
                    $nl = $text.IndexOf("`n", $scan, $stopAt - $scan)
                    if ($nl -lt 0) {
                        if ($norm[$lineNo - 1].Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
                        break
                    }
                    if ($norm[$lineNo - 1].Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
                    $lineNo++
                    $scan = $nl + 1
                }
                if ($norm[$lineNo - 1].Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
                $i = $stopAt
                continue
            }
        }
        $qSp = if ($ch -eq '"') { $strSpecial } else { $chrSpecial }
        $i = $hit + 1
        while ($i -lt $len) {
            $qHit = $text.IndexOfAny($qSp, $i)
            if ($qHit -lt 0) {
                if ($norm[$lineNo - 1].Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
                $i = $len
                break
            }
            if ($qHit -gt $i -or $norm[$lineNo - 1].Trim().Length -gt 0) {
                if ($norm[$lineNo - 1].Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
            }
            $c = $text[$qHit]
            if ($c -eq "`n") {
                $i = $qHit + 1
                $lineNo++
                break
            }
            if ($c -eq '\') {
                if ($qHit + 1 -lt $len -and $text[$qHit + 1] -eq "`n") {
                    $i = $qHit + 2
                    $lineNo++
                    continue
                }
                $escLine = $lineNo
                $escIdx = Step-CppSplice $text $len ($qHit + 1) ([ref]$escLine)
                if ($escIdx -lt $len -and $text[$escIdx] -eq "`n") {
                    $i = $escIdx + 1
                    $lineNo = $escLine + 1
                    break
                }
                $i = if ($escIdx -lt $len) { $escIdx + 1 } else { $len }
                $lineNo = $escLine
                if ($norm[$lineNo - 1].Trim().Length -gt 0) { [void]$codeLines.Add($lineNo) }
                continue
            }
            $i = $qHit + 1
            break
        }
    }
    $codeLines.Count
}

function Measure-CSharpSloc([string[]]$lines) {
    $count = 0
    $inBlock = $false
    $stack = [System.Collections.Generic.List[hashtable]]::new()
    $codeSpecial = [char[]]@('/', '"', "'", '{', '}', '(', ')', '[', ']', ':')
    foreach ($raw in $lines) {
        $line = $raw.TrimEnd("`r")
        $len = $line.Length
        $pos = 0
        $hasCode = $false
        while ($pos -lt $len) {
            if ($inBlock) {
                $end = $line.IndexOf('*/', $pos, [StringComparison]::Ordinal)
                if ($end -lt 0) { break }
                $inBlock = $false
                $pos = $end + 2
                continue
            }
            $top = if ($stack.Count -gt 0) { $stack[$stack.Count - 1] } else { $null }
            if ($top -and $top.Kind -eq 'raw') {
                if ($line.Substring($pos).Trim().Length -gt 0) { $hasCode = $true }
                $hit = $line.IndexOfAny([char[]]@('"', '{'), $pos)
                if ($hit -lt 0) { break }
                if ($line[$hit] -eq '{' -and $top.Dollars -gt 0) {
                    $bRun = 0
                    while ($hit + $bRun -lt $len -and $line[$hit + $bRun] -eq '{') { $bRun++ }
                    if ($bRun -ge $top.Dollars) {
                        $stack.Add(@{
                            Kind         = 'expr'
                            BraceDepth   = 1
                            ParenDepth   = 0
                            BracketDepth = 0
                            InFormat     = $false
                            ExtraClose   = $top.Dollars - 1
                        })
                    }
                    $pos = $hit + $bRun
                    continue
                }
                if ($line[$hit] -eq '"') {
                    $qRun = 0
                    while ($hit + $qRun -lt $len -and $line[$hit + $qRun] -eq '"') { $qRun++ }
                    if ($qRun -ge $top.Quotes) { $stack.RemoveAt($stack.Count - 1) }
                    $pos = $hit + $qRun
                    continue
                }
                $pos = $hit + 1
                continue
            }
            if ($top -and $top.Kind -eq 'verbatim') {
                if ($line.Substring($pos).Trim().Length -gt 0) { $hasCode = $true }
                $hit = $line.IndexOfAny([char[]]@('"', '{'), $pos)
                if ($hit -lt 0) { break }
                if ($line[$hit] -eq '{' -and $top.Interp) {
                    if ($hit + 1 -lt $len -and $line[$hit + 1] -eq '{') { $pos = $hit + 2; continue }
                    $stack.Add(@{ Kind = 'expr'; BraceDepth = 1; ParenDepth = 0; BracketDepth = 0; InFormat = $false; ExtraClose = 0 })
                    $pos = $hit + 1
                    continue
                }
                if ($line[$hit] -eq '"') {
                    if ($hit + 1 -lt $len -and $line[$hit + 1] -eq '"') { $pos = $hit + 2; continue }
                    $stack.RemoveAt($stack.Count - 1)
                    $pos = $hit + 1
                    continue
                }
                $pos = $hit + 1
                continue
            }
            if ($top -and $top.Kind -eq 'normal') {
                $hasCode = $true
                $hit = $line.IndexOfAny([char[]]@('\', '"', '{'), $pos)
                if ($hit -lt 0) {
                    $stack.RemoveAt($stack.Count - 1)
                    break
                }
                $ch = $line[$hit]
                if ($ch -eq '\') {
                    if ($hit + 1 -ge $len) {
                        $stack.RemoveAt($stack.Count - 1)
                        break
                    }
                    $pos = $hit + 2
                    continue
                }
                if ($ch -eq '{' -and $top.Interp) {
                    if ($hit + 1 -lt $len -and $line[$hit + 1] -eq '{') { $pos = $hit + 2; continue }
                    $stack.Add(@{ Kind = 'expr'; BraceDepth = 1; ParenDepth = 0; BracketDepth = 0; InFormat = $false; ExtraClose = 0 })
                    $pos = $hit + 1
                    continue
                }
                if ($ch -eq '"') {
                    $stack.RemoveAt($stack.Count - 1)
                    $pos = $hit + 1
                    continue
                }
                $pos = $hit + 1
                continue
            }
            if ($top -and $top.Kind -eq 'expr' -and $top.InFormat) {
                # Interpolation format clause (:MM/*dd): literal text until '}' (except \" in normal strings).
                if ($line.Substring($pos).Trim().Length -gt 0) { $hasCode = $true }
                $endFmt = $line.IndexOf('}', $pos)
                if ($endFmt -lt 0) { break }
                $extra = [int]$top.ExtraClose
                $stack.RemoveAt($stack.Count - 1)
                $pos = $endFmt + 1
                while ($extra -gt 0 -and $pos -lt $len -and $line[$pos] -eq '}') {
                    $extra--
                    $pos++
                }
                continue
            }
            # Code state: top-level or inside an interpolation {expr} hole.
            $hit = $line.IndexOfAny($codeSpecial, $pos)
            if ($hit -lt 0) {
                if ($line.Substring($pos).Trim().Length -gt 0) { $hasCode = $true }
                break
            }
            if ($hit -gt $pos -and $line.Substring($pos, $hit - $pos).Trim().Length -gt 0) { $hasCode = $true }
            $ch = $line[$hit]
            if ($ch -eq '/') {
                if ($hit + 1 -lt $len -and $line[$hit + 1] -eq '/') { break }
                if ($hit + 1 -lt $len -and $line[$hit + 1] -eq '*') {
                    $inBlock = $true
                    $pos = $hit + 2
                    continue
                }
                $hasCode = $true
                $pos = $hit + 1
                continue
            }
            $hasCode = $true
            if ($ch -eq '{') {
                if ($top -and $top.Kind -eq 'expr') { $top.BraceDepth++ }
                $pos = $hit + 1
                continue
            }
            if ($ch -eq '}') {
                if ($top -and $top.Kind -eq 'expr') {
                    $top.BraceDepth--
                    if ($top.BraceDepth -le 0) {
                        $extra = [int]$top.ExtraClose
                        $stack.RemoveAt($stack.Count - 1)
                        $pos = $hit + 1
                        while ($extra -gt 0 -and $pos -lt $len -and $line[$pos] -eq '}') {
                            $extra--
                            $pos++
                        }
                        continue
                    }
                }
                $pos = $hit + 1
                continue
            }
            if ($ch -eq '(') {
                if ($top -and $top.Kind -eq 'expr') { $top.ParenDepth++ }
                $pos = $hit + 1
                continue
            }
            if ($ch -eq ')') {
                if ($top -and $top.Kind -eq 'expr' -and $top.ParenDepth -gt 0) { $top.ParenDepth-- }
                $pos = $hit + 1
                continue
            }
            if ($ch -eq '[') {
                if ($top -and $top.Kind -eq 'expr') { $top.BracketDepth++ }
                $pos = $hit + 1
                continue
            }
            if ($ch -eq ']') {
                if ($top -and $top.Kind -eq 'expr' -and $top.BracketDepth -gt 0) { $top.BracketDepth-- }
                $pos = $hit + 1
                continue
            }
            if ($ch -eq ':') {
                if ($hit + 1 -lt $len -and $line[$hit + 1] -eq ':') {
                    $pos = $hit + 2
                    continue
                }
                if ($top -and $top.Kind -eq 'expr' -and $top.BraceDepth -eq 1 -and
                    $top.ParenDepth -eq 0 -and $top.BracketDepth -eq 0) {
                    $top.InFormat = $true
                }
                $pos = $hit + 1
                continue
            }
            if ($ch -eq "'") {
                $j = $hit + 1
                while ($j -lt $len) {
                    if ($line[$j] -eq '\') { $j += 2 }
                    elseif ($line[$j] -eq "'") { $j++; break }
                    else { $j++ }
                }
                $pos = [Math]::Min($j, $len)
                continue
            }
            # Double quote: collect sigils ($ / @) before '"' and check verbatim before raw quotes.
            $sigil = ''
            $before = $line.Substring(0, $hit)
            if ($before -match '(?:^|[^A-Za-z0-9_\\])([$@]+)$') { $sigil = $Matches[1] }
            if ($sigil.Contains('@')) {
                $stack.Add(@{ Kind = 'verbatim'; Interp = $sigil.Contains('$') })
                $pos = $hit + 1
                continue
            }
            $qRun = 0
            while ($hit + $qRun -lt $len -and $line[$hit + $qRun] -eq '"') { $qRun++ }
            if ($qRun -ge 3) {
                $dollars = 0
                foreach ($sc in $sigil.ToCharArray()) { if ($sc -eq '$') { $dollars++ } }
                $stack.Add(@{ Kind = 'raw'; Quotes = $qRun; Dollars = $dollars })
                $pos = $hit + $qRun
                continue
            }
            $stack.Add(@{ Kind = 'normal'; Interp = $sigil.Contains('$') })
            $pos = $hit + 1
        }
        if ($stack.Count -gt 0 -and $stack[$stack.Count - 1].Kind -eq 'normal') { $stack.RemoveAt($stack.Count - 1) }
        if ($hasCode) { $count++ }
    }
    $count
}

function Measure-XamlSloc([string[]]$lines) {
    $count = 0
    $state = $null
    foreach ($raw in $lines) {
        $line = $raw.TrimEnd("`r")
        $len = $line.Length
        $pos = 0
        $hasCode = $false
        while ($pos -lt $len) {
            if ($state -eq 'comment') {
                $end = $line.IndexOf('-->', $pos, [StringComparison]::Ordinal)
                if ($end -lt 0) { break }
                $state = $null
                $pos = $end + 3
                continue
            }
            if ($state -eq 'cdata' -or $state -eq 'pi') {
                $close = if ($state -eq 'cdata') { ']]>' } else { '?>' }
                $end = $line.IndexOf($close, $pos, [StringComparison]::Ordinal)
                if ($end -lt 0) {
                    if ($line.Substring($pos).Trim().Length -gt 0) { $hasCode = $true }
                    break
                }
                $hasCode = $true
                $state = $null
                $pos = $end + $close.Length
                continue
            }
            $cmtIdx = $line.IndexOf('<!--', $pos, [StringComparison]::Ordinal)
            $cdataIdx = $line.IndexOf('<![CDATA[', $pos, [StringComparison]::Ordinal)
            $piIdx = $line.IndexOf('<?', $pos, [StringComparison]::Ordinal)
            $bestIdx = -1
            $bestKind = $null
            foreach ($cand in @(
                @($cmtIdx, 'comment', 4),
                @($cdataIdx, 'cdata', 9),
                @($piIdx, 'pi', 2)
            )) {
                if ($cand[0] -ge 0 -and ($bestIdx -lt 0 -or $cand[0] -lt $bestIdx)) {
                    $bestIdx = $cand[0]
                    $bestKind = $cand
                }
            }
            if ($bestIdx -lt 0) {
                if ($line.Substring($pos).Trim().Length -gt 0) { $hasCode = $true }
                break
            }
            if ($bestKind[1] -ne 'comment' -or ($bestIdx -gt $pos -and $line.Substring($pos, $bestIdx - $pos).Trim().Length -gt 0)) {
                $hasCode = $true
            }
            $state = $bestKind[1]
            $pos = $bestIdx + $bestKind[2]
        }
        if ($hasCode) { $count++ }
    }
    $count
}

function Clear-PowerShellComments($tokens, [char[]]$buf) {
    foreach ($t in $tokens) {
        if ($t.Kind -eq 'Comment') {
            $start = [Math]::Max(0, $t.Extent.StartOffset)
            $stop = [Math]::Min($buf.Length, $t.Extent.EndOffset)
            for ($k = $start; $k -lt $stop; $k++) {
                if ($buf[$k] -ne "`n" -and $buf[$k] -ne "`r") { $buf[$k] = ' ' }
            }
        } elseif ($t.NestedTokens) {
            Clear-PowerShellComments $t.NestedTokens $buf
        }
    }
}

function Measure-PowerShellSloc([string[]]$lines, [hashtable]$Diagnostics = $null) {
    $norm = @($lines | ForEach-Object { $_.TrimEnd("`r") })
    $text = $norm -join "`n"
    if ($text.Length -gt 0 -and $text[0] -eq [char]0xFEFF) { $text = $text.Substring(1) }
    if (-not $text.Length) { return 0 }
    $tokens = $null
    $parseErrors = $null
    [void][System.Management.Automation.Language.Parser]::ParseInput($text, [ref]$tokens, [ref]$parseErrors)
    if ($parseErrors -and $parseErrors.Count -gt 0) {
        if ($null -ne $Diagnostics) {
            $Diagnostics['ParseErrors'] = $parseErrors
        } else {
            throw "PowerShell syntax error at line $($parseErrors[0].Extent.StartLineNumber): $($parseErrors[0].Message)"
        }
    }
    if (-not $tokens) { return 0 }
    $buf = $text.ToCharArray()
    Clear-PowerShellComments $tokens $buf
    @(([string]::new($buf)).Split("`n") | Where-Object { $_.Trim().Length -gt 0 }).Count
}

function Measure-FileSloc([string]$rel, [string[]]$lines, [hashtable]$Diagnostics = $null) {
    if (-not $lines -or -not $lines.Count) { return 0 }
    if ($rel -match '\.(?:cpp|h|hlsl)$') { return Measure-CppSloc $lines }
    if ($rel -match '\.cs$') { return Measure-CSharpSloc $lines }
    if ($rel -match '\.xaml$') { return Measure-XamlSloc $lines }
    if ($rel -match '\.ps1$') { return Measure-PowerShellSloc $lines $Diagnostics }
    @($lines | Where-Object { $_.TrimEnd("`r").Trim().Length -gt 0 }).Count
}
