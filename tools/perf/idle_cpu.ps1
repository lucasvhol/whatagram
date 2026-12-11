# SPDX-License-Identifier: GPL-3.0-or-later
#
# ZF1: idle cost of a running Whatagram. Samples the process for a while
# (5 minutes by default) and prints the CPU seconds it used, its peak
# working set and its thread count. Reads only process counters: no window
# contents, names or messages.
#
# Run it twice, with Whatagram already started and signed in:
#   1. Window open and idle on a chat (don't touch it while sampling).
#   2. Network adapter disabled (Whatagram shows it is offline), window idle.
#
#   pwsh tools/perf/idle_cpu.ps1                 # 300 s, process "Whatagram"
#   pwsh tools/perf/idle_cpu.ps1 -Seconds 60 -Name Whatagram -Interval 5
#
# Record the results in internal/zapfast-parity/BENCH.md.

param(
	[int]$Seconds = 300,
	[string]$Name = "Whatagram",
	[int]$Interval = 10
)

$ErrorActionPreference = "Stop"

$process = Get-Process -Name $Name -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $process) {
	Write-Error "No running process named '$Name'. Start Whatagram first."
	exit 1
}

$startCpu = $process.TotalProcessorTime.TotalSeconds
$peakWorkingSet = $process.WorkingSet64
$maxThreads = $process.Threads.Count
$clock = [System.Diagnostics.Stopwatch]::StartNew()
Write-Host ("Sampling {0} (pid {1}) for {2} s..." -f $Name, $process.Id, $Seconds)

while ($clock.Elapsed.TotalSeconds -lt $Seconds) {
	Start-Sleep -Seconds ([Math]::Min($Interval, [Math]::Max(1, $Seconds - [int]$clock.Elapsed.TotalSeconds)))
	$process.Refresh()
	if ($process.HasExited) {
		Write-Error "Whatagram exited while it was being sampled."
		exit 1
	}
	$peakWorkingSet = [Math]::Max($peakWorkingSet, $process.WorkingSet64)
	$maxThreads = [Math]::Max($maxThreads, $process.Threads.Count)
	$cpu = $process.TotalProcessorTime.TotalSeconds - $startCpu
	Write-Host ("  {0,4:N0} s  cpu {1,7:N2} s  ws {2,7:N1} MB  threads {3}" -f `
		$clock.Elapsed.TotalSeconds, $cpu, ($process.WorkingSet64 / 1MB), $process.Threads.Count)
}

$process.Refresh()
$elapsed = $clock.Elapsed.TotalSeconds
$cpuSeconds = $process.TotalProcessorTime.TotalSeconds - $startCpu
$cores = [Environment]::ProcessorCount
Write-Host ""
Write-Host ("Wall time:        {0:N0} s" -f $elapsed)
Write-Host ("CPU seconds:      {0:N2} s ({1:N3}% of one core, {2} logical cores)" -f `
	$cpuSeconds, (100 * $cpuSeconds / $elapsed), $cores)
Write-Host ("Peak working set: {0:N1} MB (process peak {1:N1} MB)" -f `
	($peakWorkingSet / 1MB), ($process.PeakWorkingSet64 / 1MB))
Write-Host ("Threads:          {0} now, {1} max sampled" -f $process.Threads.Count, $maxThreads)
