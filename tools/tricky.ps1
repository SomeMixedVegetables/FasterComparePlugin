# Runs fcmp --verify on tricky pairs made by gen.exe and compares the edit count with the edits actually made.
param([Parameter(Mandatory)][string]$Tools, [Parameter(Mandatory)][string]$Data, [int]$SizeMB = 100, [string]$Only = '')
$spec = 'ublocks unique 1000 blocks','rblocks repeat 1000 blocks','uswap unique 0 swap','rswap repeat 0 swap','uslice unique 0 slice','rslice repeat 0 slice',
	'usparse unique 0 sparse','rsparse repeat 0 sparse','alldiff unique 0 alldiff','unrel unique 0 unrelated','uhead unique 0 head','rhead repeat 0 head',
	'u30pct unique 300000 blocks','r30pct repeat 300000 blocks','short short 1000 blocks','short30 short 300000 blocks'
if ($Only) { $spec = $spec | Where-Object { ($Only -split ',') -contains ($_ -split ' ')[0] } }
foreach ($l in $spec) {
	$n, $kind, $ppm, $shape = $l -split ' '
	$mb = if ($kind -eq 'short') { [math]::Max(1, $SizeMB / 5) } else { $SizeMB }
	$f = "$Data\t${mb}_$n"
	if (-not (Test-Path "$f.edits")) { & "$Tools\gen.exe" "${f}_a.txt" "${f}_b.txt" $mb $kind $ppm $shape | Set-Content "$f.edits" }
	$made = [long]((Get-Content "$f.edits") -replace '.*planted_edits=', '')
	$r = & "$Tools\fcmp.exe" diff "${f}_a.txt" "${f}_b.txt" --verify
	if ($r -notmatch 'index_ms=([\d.]+) diff_ms=([\d.]+).*hunks=(\d+) del=(\d+) ins=(\d+).*MB=(\d+) verify=(\w+)') { "$n FAILED: $r"; continue }
	$c = [long]$Matches[4] + [long]$Matches[5]
	"{0,-8} index {1,7} diff {2,8} ms  hunks {3,8}  edits {4,9} of {5,9} made ({6:N2}x)  {7,5} MB  verify={8}" -f $n, $Matches[1], $Matches[2], $Matches[3], $c, $made, ($c / [math]::Max(1, $made)), $Matches[6], $Matches[7]
}
