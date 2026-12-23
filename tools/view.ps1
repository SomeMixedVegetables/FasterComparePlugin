# Compares two files in a portable Notepad++ (with FasterCompareBench.dll installed as the plugin) and prints
# the result as text: both sides row by row, then a check of every row.
#   ' ' same   '~' changed   '+' added   '-' removed   '.' padding   '#' past the end   [[ ]] highlighted words
# -Steps: comma-separated actions to run after comparing: next, prev, clear, compare, scroll (checks synced scrolling),
#   insert (edits the right file), break (misaligns on purpose, to test the check)
param([Parameter(Mandatory)][string]$Npp, [Parameter(Mandatory)][string]$A, [Parameter(Mandatory)][string]$B,
	[string]$Steps = '', [int]$Context = 2, [int]$Rows = 80, [int]$Width = 78, [int]$TimeoutSec = 60)
$out = [IO.Path]::GetTempFileName()
$set = @{ FASTCMP_DUMP = $out; FASTCMP_STEPS = $Steps; FASTCMP_CONTEXT = $Context; FASTCMP_ROWS = $Rows; FASTCMP_WIDTH = $Width }
foreach ($k in $set.Keys) { Set-Item "Env:\$k" "$($set[$k])" }
try {
	$p = Start-Process $Npp -PassThru -WindowStyle Minimized -ArgumentList '-multiInst','-nosession',"`"$(Resolve-Path $A)`"","`"$(Resolve-Path $B)`""
	if (-not $p.WaitForExit($TimeoutSec * 1000)) { Stop-Process -Id $p.Id -Force; "TIMEOUT after ${TimeoutSec}s" }
	Get-Content $out -Encoding UTF8
} finally {
	foreach ($k in $set.Keys) { Remove-Item "Env:\$k" -ErrorAction SilentlyContinue }
	Remove-Item $out -ErrorAction SilentlyContinue
}
