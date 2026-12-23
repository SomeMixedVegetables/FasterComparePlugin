# Compares FasterCompare with ComparePlus line by line under many option combinations. FasterCompare
# needs its test build (FasterCompareBench.dll), ComparePlus one changed to write the same FASTCMP_LIST file. Each is in portable Notepad++ copies: <Theirs>1..n and <Ours>1..n, one per parallel lane.
param([Parameter(Mandatory)][string]$Theirs, [Parameter(Mandatory)][string]$Ours, [Parameter(Mandatory)][string]$Data,
	[Parameter(Mandatory)][string]$Pairs, [string]$Only = '', [int]$Lanes = 3, [int]$Show = 3)
$sets = [ordered]@{
	default = ''; noMoves = 'moves=0'; noSubBlock = 'sub=0'; noSubLine = 'line=0'; chars = 'chars=1'; empty = 'empty=1'; case = 'case=1'; eol = 'eol=1'
	changedSpaces = 'chsp=1'; allSpaces = 'allsp=1'; emptyEol = 'empty=1 eol=1'; all = 'empty=1 eol=1 allsp=1 case=1'; charsAllSpaces = 'chars=1 allsp=1'
	regexIgnore = 'regex=1'; regexIgnoreEol = 'regex=1 eol=1'; regexMatch = 'regex=1 invert=1 eol=1'; regexMatchToo = 'regex=1 invert=1 nomatch=1 eol=1'
	similar60 = 'sim=60'; similar0 = 'sim=1'; neverMark = 'empty=1 eol=1 never=1' }
$keys = @{ moves = 'DetectMoves', 'detect_moves'; sub = 'DetectSubBlockDiffs', 'detect_sub_block_diffs'; line = 'DetectSubLineMoves', 'detect_sub_line_moves'
	chars = 'DetectCharDiffs', 'detect_character_diffs'; empty = 'IgnoreEmptyLines', 'ignore_empty_lines'; case = 'IgnoreCase', 'ignore_case'; eol = 'IgnoreEOL', 'ignore_eol'
	chsp = 'IgnoreChangedSpaces', 'ignore_changed_spaces'; allsp = 'IgnoreAllSpaces', 'ignore_all_spaces'; regex = 'IgnoreRegex', 'ignore_regex'
	invert = 'InvertRegex', 'invert_regex'; nomatch = 'InclRegexNomatchLines', 'incl_regex_nomatch_lines'; sim = 'Similarity', 'changed_resemblance'; never = 'NeverMarkIgnored', 'never_colorize_ignored_lines' }
$jobs = @(); foreach ($n in $sets.Keys) { if (-not $Only -or ($Only -split ',') -contains $n) { foreach ($p in $Pairs -split ',') { $jobs += , @($n, $sets[$n], $p) } } }
$run = {
	param($jobs, $lane, $theirs, $ours, $data, $keys)
	foreach ($j in $jobs) {
		$name, $opts, $pair = $j
		$pattern = if ($opts -match 'invert') { '\w+\(' } else { '\d+' }
		$o = "[Compare]`r`nNavigationBar=0`r`n"; $t = "[main_settings]`r`ncheck_encodings=0`r`nnavigation_bar=0`r`n"
		$color = ''
		foreach ($kv in $opts -split ' ' | Where-Object { $_ }) { $k, $v = $kv -split '='; $o += "$($keys[$k][0])=$v`r`n"; if ($k -eq 'sim') { $color = "[color_settings]`r`nchanged_resemblance=$v`r`n" } else { $t += "$($keys[$k][1])=$v`r`n" } }
		$o += "[Regex]`r`n0=|$pattern|`r`n"; $t += "ignore_regex_strings=$pattern`r`n$color"
		[IO.File]::WriteAllText("$ours$lane\plugins\Config\FasterCompare.ini", $o, [Text.Encoding]::Unicode)
		[IO.File]::WriteAllText("$theirs$lane\plugins\Config\ComparePlus.ini", $t, [Text.Encoding]::Unicode)
		$a = "`"$data\${pair}_a.txt`""; $b = "`"$data\${pair}_b.txt`""; $lists = @()
		foreach ($side in 'theirs', 'ours') {
			$env:FASTCMP_LIST = "$data\list_${name}_${pair}_$side.txt"; $lists += $env:FASTCMP_LIST
			Remove-Item $env:FASTCMP_LIST -ErrorAction SilentlyContinue
			if ($side -eq 'theirs') { $env:CMPBENCH_OUT = "$data\bench_$lane.txt"; $exe = "$theirs$lane\notepad++.exe"; $arg = '-multiInst', '-nosession', '-pluginMessage=compare', $b, $a }
			else { $env:FASTCMP_DUMP = "$data\dump_${name}_$pair.txt"; $env:FASTCMP_ROWS = '0'; $exe = "$ours$lane\notepad++.exe"; $arg = '-multiInst', '-nosession', $a, $b }
			$p = Start-Process $exe -PassThru -WindowStyle Minimized -ArgumentList $arg
			if (-not $p.WaitForExit(20000)) { Stop-Process -Id $p.Id -Force }
			Remove-Item Env:\CMPBENCH_OUT, Env:\FASTCMP_DUMP -ErrorAction SilentlyContinue
		}
		$x = if (Test-Path $lists[0]) { [IO.File]::ReadAllLines($lists[0]) }; $y = if (Test-Path $lists[1]) { [IO.File]::ReadAllLines($lists[1]) }
		$check = (Get-Content "$data\dump_${name}_$pair.txt" -ErrorAction SilentlyContinue | Select-Object -Last 1) -replace '.*bad_rows=', 'bad_rows='
		if (-not $x -or -not $y) { [pscustomobject]@{ Name = $name; Pair = $pair; Lines = 0; Kind = "theirs=$([bool]$x) ours=$([bool]$y)"; Marks = ''; Check = $check; Ex = @() }; continue }
		$kind = 0; $marks = 0; $ex = @()
		$plain = foreach ($l in $x, $y) { @($l -match '^\d \d+  ').Count }
		for ($i = 0; $i -lt $x.Count; $i++) {
			if ($x[$i] -ceq $y[$i]) { continue }
			$kx = ($x[$i] -split ' ', 4); $ky = ($y[$i] -split ' ', 4)
			$cx = $x[$i][$kx[0].Length + $kx[1].Length + 2]; $cy = $y[$i][$ky[0].Length + $ky[1].Length + 2]
			if ($cx -ne $cy) { $kind++; $ex += "    line $($i): theirs '$cx' ours '$cy'" } else { $marks++; $ex += "    theirs $($x[$i])`n    ours   $($y[$i])" }
		}
		[pscustomobject]@{ Name = $name; Pair = $pair; Lines = $x.Count; Kind = $kind; Marks = $marks; Check = "unmarked $($plain[0])/$($plain[1])  $check"; Ex = $ex }
	}
}
$bg = 1..$Lanes | ForEach-Object { $l = $_; $mine = @(for ($i = $l - 1; $i -lt $jobs.Count; $i += $Lanes) { , $jobs[$i] }); Start-Job $run -ArgumentList $mine, $l, $Theirs, $Ours, $Data, $keys }
$all = $bg | Wait-Job | Receive-Job
foreach ($r in $all | Sort-Object Pair, Name) {
	'{0,-16} {1,-8} lines {2,5}  different state {3,4}  different highlights {4,4}  {5}' -f $r.Name, $r.Pair, $r.Lines, $r.Kind, $r.Marks, $r.Check
	$r.Ex | Select-Object -First $Show
}
