# Runs a compare plugin built with BenchTimers.h (FasterCompareBench.dll, installed as the plugin) in a portable Notepad++ on generated file pairs.
# Cases run one at a time so timings don't disturb each other.
param(
	[Parameter(Mandatory)][string]$Npp,      # portable notepad++.exe with the instrumented plugin
	[Parameter(Mandatory)][string]$Data,     # folder holding <case>_a.txt / <case>_b.txt
	[Parameter(Mandatory)][string]$Results,
	[Parameter(Mandatory)][string[]]$Cases,
	[int]$Repeat = 1,
	[int]$TimeoutSec = 60,
	[double]$MinFreeCommitGB = 3             # stop a run rather than exhaust system memory
)
$Cases = $Cases -split ','
New-Item -ItemType Directory -Force $Results | Out-Null
foreach ($case in $Cases) {
	for ($r = 1; $r -le $Repeat; $r++) {
		$log = Join-Path $Results "$case.$r.txt"
		if (Test-Path $log) { Remove-Item $log }
		$env:CMPBENCH_OUT = $log
		$sw = [Diagnostics.Stopwatch]::StartNew()
		$p = Start-Process $Npp -PassThru -ArgumentList '-multiInst','-nosession','-pluginMessage=compare',"`"$Data\${case}_a.txt`"","`"$Data\${case}_b.txt`""
		$end = 'done'
		while (-not $p.WaitForExit(500)) {
			$free = (Get-CimInstance Win32_OperatingSystem -Property FreeVirtualMemory).FreeVirtualMemory / 1MB
			if ($sw.Elapsed.TotalSeconds -gt $TimeoutSec) { $end = "TIMEOUT ${TimeoutSec}s" }
			elseif ($free -lt $MinFreeCommitGB) { $end = 'STOPPED low memory' }
			if ($end -ne 'done') { Stop-Process -Id $p.Id -Force; $p.WaitForExit(); break }
		}
		$vals = if (Test-Path $log) { (Get-Content $log) -join '; ' } else { 'no compare started' }
		"[$case #$r] $end, wall $([int]$sw.Elapsed.TotalSeconds)s: $vals"
	}
}
Remove-Item Env:\CMPBENCH_OUT -ErrorAction SilentlyContinue
