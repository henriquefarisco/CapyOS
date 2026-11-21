#Requires -Modules Hyper-V
#Requires -RunAsAdministrator
[CmdletBinding()]
param([Parameter(Mandatory)][string]$BaseVhd, [string]$SwitchName = "Default Switch",
      [switch]$ExercisePromotion)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
$disk = Get-VHD -Path (Resolve-Path -LiteralPath $BaseVhd).Path
if ($disk.VhdType -ne "Fixed" -or $disk.VhdFormat -ne "VHD" -or $disk.Attached) {
    throw "Select an offline fixed VHD for the Gen2 baseline."
}
$id = [guid]::NewGuid().ToString("N")
$name = "CapyOS-Gen2-$id"
$out = Join-Path $repo "build/ci/hyperv/$id"
New-Item -ItemType Directory -Path $out | Out-Null
$copy = Join-Path $out "guest.vhdx"

$vm = $null
$python = (Get-Command python.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
$priorLabPassword = $env:CAPYOS_HYPERV_LAB_PASSWORD
try {
    (Get-FileHash -LiteralPath $disk.Path -Algorithm SHA256).Hash | Set-Content (Join-Path $out "source.sha256")
    $inspect = Join-Path $out "inspect-disk.log"
    & $python -E -s (Join-Path $PSScriptRoot "inspect_disk.py") $disk.Path | Set-Content -Encoding UTF8 $inspect
    if ($LASTEXITCODE -ne 0) { throw "Disk inspection failed" }
    Convert-VHD -Path $disk.Path -DestinationPath $copy -VHDType Fixed
    $vm = New-VM -Name $name -Generation 2 -MemoryStartupBytes 1GB -VHDPath $copy -Path $out -SwitchName $SwitchName
    Set-VM -VM $vm -AutomaticStartAction Nothing -AutomaticStopAction TurnOff -CheckpointType Disabled
    Set-VMMemory -VM $vm -DynamicMemoryEnabled $false
    Set-VMProcessor -VM $vm -Count 2
    Set-VMFirmware -VM $vm -EnableSecureBoot Off -FirstBootDevice (Get-VMHardDiskDrive -VM $vm)
    Set-VMComPort -VM $vm -Number 1 -Path "\\.\pipe\$name"
    & (Join-Path $PSScriptRoot "hyperv_host_preflight.ps1") -Name $name -OutDir $out
    $env:CAPYOS_HYPERV_LAB_PASSWORD = [guid]::NewGuid().ToString("N").Substring(0,16)
    foreach ($boot in 1,2) {
        $flags = @()
        if ($boot -eq 2) {
            $flags += "--second-boot"
            if ($ExercisePromotion) { $flags += "--exercise-promotion" }
        }
        $serial = Join-Path $out "boot$boot.log"
        Start-VM -VM $vm
        & $python -E -s (Join-Path $PSScriptRoot "capture_hyperv_guest.py") $name $serial @flags > (Join-Path $out "guest-boot$boot.log")
        if ($LASTEXITCODE -ne 0) { throw "Guest boot $boot failed. See $out" }
        & $python -E -s (Join-Path $PSScriptRoot "check_hyperv_baseline_evidence.py") --log $serial `
            --extra-log (Join-Path $out "hyperv-preflight.txt") --strict-commands `
            --extra-log $inspect --require-inspect-disk --require-host-preflight --summary (Join-Path $out "baseline-$boot.json")
        if ($LASTEXITCODE -ne 0) { throw "Boot $boot evidence failed. See $out" }
        Stop-VM -VM $vm -TurnOff -Confirm:$false
    }
    Write-Output "Gen2 boot capture: $out"
} catch {
    $_ | Out-String | Set-Content (Join-Path $out "failure.log")
    throw
} finally {
    $env:CAPYOS_HYPERV_LAB_PASSWORD = $priorLabPassword
    if ($vm) {
        if ((Get-VM -Id $vm.Id).State -ne "Off") { Stop-VM -VM $vm -TurnOff -Confirm:$false }
        Remove-VM -VM $vm -Force
    }
}
