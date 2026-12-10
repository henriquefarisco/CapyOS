#Requires -Modules Hyper-V
#Requires -RunAsAdministrator
[CmdletBinding(DefaultParameterSetName="Disk")]
param([Parameter(Mandatory,ParameterSetName="Disk")][string]$BaseVhd,
      [Parameter(Mandatory,ParameterSetName="ISO")][string]$InstallerIso,
      [string]$SwitchName = "Default Switch", [switch]$ExercisePromotion,
      [switch]$FullProfile, [ValidateRange(2, 1024)][int]$DiskSizeGiB = 2)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
if ($InstallerIso) {
    $source = (Resolve-Path -LiteralPath $InstallerIso).Path
    if ([IO.Path]::GetExtension($source) -ne ".iso") { throw "Expected an installer ISO" }
    $FullProfile = $true
} else {
    $disk = Get-VHD -Path (Resolve-Path -LiteralPath $BaseVhd).Path
    if ($disk.VhdType -ne "Fixed" -or $disk.VhdFormat -ne "VHD" -or $disk.Attached) {
        throw "Select an offline fixed VHD for the Gen2 baseline."
    }
    $source = $disk.Path
}
$id = [guid]::NewGuid().ToString("N")
$name = "CapyOS-Gen2-$id"
$out = Join-Path $repo "build/ci/hyperv/$id"
New-Item -ItemType Directory -Path $out | Out-Null
$copy = Join-Path $out "guest.vhdx"

$vm = $null
$splashJob = $null
$python = (Get-Command python.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
$priorLabPassword = $env:CAPYOS_HYPERV_LAB_PASSWORD
$priorKey = $env:CAPYOS_HYPERV_VOLUME_KEY
try {
    (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash | Set-Content (Join-Path $out "source.sha256")
    $inspect = Join-Path $out "inspect-disk.log"
    if ($InstallerIso) {
        New-VHD -Path $copy -SizeBytes ([uint64]$DiskSizeGiB * 1GB) -PhysicalSectorSizeBytes 4096 -Fixed | Out-Null
    } else {
        & $python -E -s (Join-Path $PSScriptRoot "inspect_disk.py") $source | Set-Content -Encoding UTF8 $inspect
        if ($LASTEXITCODE -ne 0) { throw "Disk inspection failed" }
        Convert-VHD -Path $source -DestinationPath $copy -VHDType Fixed
    }
    $vm = New-VM -Name $name -Generation 2 -MemoryStartupBytes 1GB -VHDPath $copy -Path $out -SwitchName $SwitchName
    Set-VM -VM $vm -AutomaticStartAction Nothing -AutomaticStopAction TurnOff -CheckpointType Disabled
    Set-VMMemory -VM $vm -DynamicMemoryEnabled $false
    Set-VMProcessor -VM $vm -Count 2
    Set-VMFirmware -VM $vm -EnableSecureBoot Off -FirstBootDevice (Get-VMHardDiskDrive -VM $vm)
    Set-VMComPort -VM $vm -Number 1 -Path "\\.\pipe\$name"
    & (Join-Path $PSScriptRoot "hyperv_host_preflight.ps1") -Name $name -OutDir $out
    $env:CAPYOS_HYPERV_LAB_PASSWORD = [guid]::NewGuid().ToString("N").Substring(0,16)
    if ($InstallerIso) {
        $dvd = Add-VMDvdDrive -VM $vm -Path $source -Passthru
        Set-VMFirmware -VM $vm -FirstBootDevice $dvd
        # The first UEFI prompt can be emitted before Start-VM returns.
        # Arm the reader first. The recovery key stays in the process pipe.
        $armed = Join-Path $out "iso-reader.ready"
        $start = New-Object System.Diagnostics.ProcessStartInfo
        $start.FileName = $python
        $start.Arguments = '-E -s "{0}" "{1}" "{2}" --install-iso --target-size-mib {3} --armed-file "{4}"' -f (Join-Path $PSScriptRoot "capture_hyperv_guest.py"), $name, (Join-Path $out "iso.log"), ($DiskSizeGiB * 1024), $armed
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.RedirectStandardOutput = $true
        $reader = [System.Diagnostics.Process]::Start($start)
        try {
            $timer = [Diagnostics.Stopwatch]::StartNew()
            while (!(Test-Path -LiteralPath $armed)) {
                if ($reader.HasExited -or $timer.Elapsed.TotalSeconds -gt 20) { throw "ISO reader did not start" }
                Start-Sleep -Milliseconds 50
            }
            Start-VM -VM $vm
            $key = $reader.StandardOutput.ReadToEnd().Trim()
            $reader.WaitForExit()
            if ($reader.ExitCode -ne 0 -or !$key) { throw "ISO installation failed. See $out" }
            $env:CAPYOS_HYPERV_VOLUME_KEY = $key
        } finally {
            if (!$reader.HasExited) { $reader.Kill() }
            $reader.Dispose()
        }
        if ((Get-VM -Id $vm.Id).State -ne "Off") { Stop-VM -VM $vm -TurnOff -Confirm:$false }
        Remove-VMDvdDrive -VMDvdDrive $dvd
        Set-VMFirmware -VM $vm -FirstBootDevice (Get-VMHardDiskDrive -VM $vm)
        $installed = Join-Path $out "installed.vhd"
        Convert-VHD -Path $copy -DestinationPath $installed -VHDType Fixed
        & $python -E -s (Join-Path $PSScriptRoot "inspect_disk.py") $installed | Set-Content -Encoding UTF8 $inspect
        if ($LASTEXITCODE -ne 0) { throw "Installed disk inspection failed" }
    }
    if ($FullProfile) {
        Start-VM -VM $vm
        & $python -E -s (Join-Path $PSScriptRoot "capture_hyperv_guest.py") $name (Join-Path $out "install.log") --install-full > (Join-Path $out "guest-install.log")
        if ($LASTEXITCODE -ne 0) { throw "Full module installation failed. See $out" }
        if ((Get-VM -Id $vm.Id).State -ne "Off") { Stop-VM -VM $vm -TurnOff -Confirm:$false }
    }
    foreach ($boot in 1,2) {
        $flags = @()
        if ($FullProfile) { $flags += "--full-profile" }
        if ($boot -eq 2) {
            $flags += "--second-boot"
            if ($ExercisePromotion) { $flags += "--exercise-promotion" }
        }
        $serial = Join-Path $out "boot$boot.log"
        if ($FullProfile -and $boot -eq 2) {
            $splashJob = Start-Job -FilePath (Join-Path $PSScriptRoot 'hyperv_display_probe.ps1') -ArgumentList $name,'Splash',$out
            $timer = [Diagnostics.Stopwatch]::StartNew()
            while (!(Test-Path -LiteralPath (Join-Path $out 'splash-reader.ready'))) {
                if ($splashJob.State -eq 'Failed') { Receive-Job $splashJob -ErrorAction Stop }
                if ($timer.Elapsed.TotalSeconds -gt 30) { throw 'Splash reader did not arm' }
                Start-Sleep -Milliseconds 50
            }
        }
        Start-VM -VM $vm
        & $python -E -s (Join-Path $PSScriptRoot "capture_hyperv_guest.py") $name $serial @flags > (Join-Path $out "guest-boot$boot.log")
        if ($LASTEXITCODE -ne 0) { throw "Guest boot $boot failed. See $out" }
        & $python -E -s (Join-Path $PSScriptRoot "check_hyperv_baseline_evidence.py") --log $serial `
            --extra-log (Join-Path $out "hyperv-preflight.txt") --strict-commands `
            --extra-log $inspect --require-inspect-disk --require-host-preflight --summary (Join-Path $out "baseline-$boot.json")
        if ($LASTEXITCODE -ne 0) { throw "Boot $boot evidence failed. See $out" }
        if ($splashJob) {
            $null = Wait-Job $splashJob -Timeout 80
            Receive-Job $splashJob -ErrorAction Stop
            if ($splashJob.State -ne 'Completed') { throw 'Splash frame capture failed' }
        }
        Stop-VM -VM $vm -TurnOff -Confirm:$false
    }
    Write-Output "Gen2 boot capture: $out"
} catch {
    $_ | Out-String | Set-Content (Join-Path $out "failure.log")
    throw
} finally {
    $env:CAPYOS_HYPERV_VOLUME_KEY = $priorKey
    if ($splashJob) { Remove-Job $splashJob -Force }
    $env:CAPYOS_HYPERV_LAB_PASSWORD = $priorLabPassword
    if ($vm) {
        if ((Get-VM -Id $vm.Id).State -ne "Off") { Stop-VM -VM $vm -TurnOff -Confirm:$false }
        Remove-VM -VM $vm -Force
    }
}
