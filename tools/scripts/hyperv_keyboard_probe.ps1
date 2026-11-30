[CmdletBinding()]
param([Parameter(Mandatory)][ValidatePattern('^CapyOS-Gen2-[a-fA-F0-9]{32}$')][string]$Name)
$ErrorActionPreference = "Stop"
$vm = Get-VM -Name $Name
if ($vm.State -ne "Running" -or $vm.Generation -ne 2) {
    throw "Expected a running Gen2 lab VM"
}
$keyboard = @(Get-CimInstance -Namespace root/virtualization/v2 -ClassName Msvm_Keyboard -Filter "SystemName='$($vm.Id)'")
if ($keyboard.Count -ne 1) { throw "Could not identify the lab VM keyboard" }
# Type net-gw and Enter on the synthetic keyboard. COM1 only observes the reply.
foreach ($key in 0x4E,0x45,0x54,0xBD,0x47,0x57,0x0D) {
    $result = Invoke-CimMethod -InputObject $keyboard[0] -MethodName TypeKey -Arguments @{keyCode=[uint32]$key}
    if ($result.ReturnValue -ne 0) { throw "Hyper-V TypeKey returned $($result.ReturnValue)" }
    Start-Sleep -Milliseconds 50
}
