[CmdletBinding()]
param([Parameter(Mandatory)][ValidatePattern('^CapyOS-Gen2-[a-fA-F0-9]{32}$')][string]$Name,
      [Parameter(Mandatory)][ValidateSet('Splash','Mouse')][string]$Mode,
      [Parameter(Mandatory)][string]$OutDir)
$ErrorActionPreference = 'Stop'
$vm = Get-VM -Name $Name
if ($vm.Generation -ne 2) { throw 'Expected a Gen2 lab VM' }
$ns = 'root\virtualization\v2'
$guest = Get-WmiObject -Namespace $ns -Class Msvm_ComputerSystem -Filter "Name='$($vm.Id)'"
$svc = Get-WmiObject -Namespace $ns -Class Msvm_VirtualSystemManagementService
$settings = @($guest.GetRelated('Msvm_VirtualSystemSettingData') | Where-Object {
    $_.VirtualSystemType -eq 'Microsoft:Hyper-V:System:Realized'
})[0]
function Get-Frame {
    $r = $svc.GetVirtualSystemThumbnailImage($settings.__PATH,640,480)
    if ($r.ReturnValue -ne 0 -or $r.ImageData.Length -lt 614400) {
        throw "Thumbnail unavailable ($($r.ReturnValue))"
    }
    return ,([byte[]]$r.ImageData)
}
if ($Mode -eq 'Splash') {
    # Retain only frames matching the boot logo palette. Other boot UI can
    # contain installer or login information and must never be persisted here.
    Add-Type -TypeDefinition @"
public static class CapySplashFrame {
    public static int Fill(byte[] data) {
        int start=data.Length-640*480*2, bg=0, icon=0, fill=0;
        for(int i=start;i<data.Length;i+=2) {
            int pixel=data[i] | (data[i+1]<<8);
            int r=pixel>>11, g=(pixel>>5)&63, b=pixel&31;
            if(r<=2 && g>=4 && g<=7 && b>=1 && b<=3) bg++;
            if(r<=1 && g>=40 && g<=43 && b>=9 && b<=11) icon++;
            if(r<=1 && g>=47 && g<=50 && b>=11 && b<=13) fill++;
        }
        return bg>200000 && icon>100 ? fill : -1;
    }
}
"@
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $first = -1
    New-Item -ItemType File -Path (Join-Path $OutDir 'splash-reader.ready') | Out-Null
    while ($timer.Elapsed.TotalSeconds -lt 75) {
        if ((Get-VM -Id $vm.Id).State -eq 'Running') {
            $frame = Get-Frame
            $fill = [CapySplashFrame]::Fill($frame)
            if ($fill -ge 0 -and ($first -lt 0 -or $fill -gt $first+15)) {
                [IO.File]::WriteAllBytes((Join-Path $OutDir "splash-$fill.rgb565"),$frame)
                if ($first -ge 0) { return }
                $first = $fill
            }
        }
        Start-Sleep -Milliseconds 40
    }
    throw "Did not observe an advancing boot bar (first=$first)"
}
$mouse = @(Get-CimInstance -Namespace $ns -ClassName Msvm_SyntheticMouse -Filter "SystemName='$($vm.Id)'")
$controller = @($guest.GetRelated('Msvm_SyntheticDisplayController'))
if ($controller.Count -ne 1) { throw 'Expected one synthetic display' }
$head = @($controller[0].GetRelated('Msvm_VideoHead') | Where-Object { $_.CurrentHorizontalResolution -gt 0 })
if ($mouse.Count -ne 1 -or $head.Count -ne 1) { throw 'Expected one synthetic mouse and active video head' }
function Move-Pointer([double]$x,[double]$y) {
    $result = Invoke-CimMethod -InputObject $mouse[0] -MethodName SetAbsolutePosition -Arguments @{
        horizontalPosition=[int]($head[0].CurrentHorizontalResolution*$x)
        verticalPosition=[int]($head[0].CurrentVerticalResolution*$y)
    }
    if ($result.ReturnValue -ne 0) { throw "Move failed ($($result.ReturnValue))" }
}
function Save-Frame([string]$stage) {
    Start-Sleep -Milliseconds 450
    [IO.File]::WriteAllBytes((Join-Path $OutDir "mouse-$stage.rgb565"),(Get-Frame))
}
Move-Pointer 0.25 0.45
Save-Frame 'first'
Move-Pointer 0.60 0.45
Save-Frame 'second'
$result = Invoke-CimMethod -InputObject $mouse[0] -MethodName ClickButton -Arguments @{buttonIndex=[uint32]2}
if ($result.ReturnValue -ne 0) { throw "Click failed ($($result.ReturnValue))" }
Save-Frame 'click'
