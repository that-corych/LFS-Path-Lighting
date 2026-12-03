param([Parameter(Mandatory)][string]$GameDirectory, [ValidateRange(2,6)][int]$Multiplier=2, [Parameter(Mandatory)][string]$DependencyDirectory)
$ErrorActionPreference='Stop'
$game=Get-Item -LiteralPath $GameDirectory
$work=Get-Item -LiteralPath $DependencyDirectory
$hsf=Get-Item "$work/hsf-release"
$flow=Get-Item "$work/launchpad/iMMERSE-f57d3afa1ebe5d1fd6152d4f6fb9a2e75bd1d1cb"
if (!(Test-Path "$game/LFS.exe")) { throw 'LFS.exe missing' }
$shader=New-Item "$game/reshade-shaders/Shaders" -ItemType Directory -Force
$texture=New-Item "$game/reshade-shaders/Textures" -ItemType Directory -Force
$files=@{
    "$hsf/hsf.addon32"="$game/hsf.addon32"
    "$hsf/reshade-shaders/Shaders/HSF.fx"="$shader/HSF.fx"
    "$flow/Shaders/MartysMods_LAUNCHPAD.fx"="$shader/MartysMods_LAUNCHPAD.fx"
    "$hsf/LICENSE.txt"="$game/HSF_streamline/licenses/HSF-LICENSE.txt"
    "$flow/LICENSE"="$game/HSF_streamline/licenses/iMMERSE-LICENSE.txt"
}
foreach($folder in @(@("$hsf/HSF_streamline","$game/HSF_streamline"),@("$hsf/licenses","$game/HSF_streamline/licenses"),@("$flow/Shaders/MartysMods","$shader/MartysMods"))){
    Get-ChildItem -LiteralPath $folder[0] -File | ForEach-Object {$files[$_.FullName]=Join-Path $folder[1] $_.Name}
}
Get-ChildItem "$flow/Textures/iMMERSE*png" | ForEach-Object {$files[$_.FullName]=Join-Path $texture.FullName $_.Name}
foreach($source in $files.Keys){
    $target=$files[$source]
    if(Test-Path -LiteralPath $target){
        if((Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath $source).Hash){throw "Different existing file: $target"}
        continue
    }
    [void](New-Item (Split-Path $target) -ItemType Directory -Force)
    Copy-Item -LiteralPath $source -Destination $target
}
if(!(Test-Path "$game/HSF.ini")){
    Set-Content "$game/HSF.ini" @('[HSF]','Extra=1','FgEngine=dlssg',("DlssgFrames="+($Multiplier-1)),'Overlay=0','MfgKey=0','ViewKey=0','InputKey=0','DepthKey=0','RecordKey=0','DlssgCameraKey=0') -Encoding ascii
}
$preset=Join-Path $game.FullName 'ReShadePreset.ini'
$lines=if(Test-Path $preset){@(Get-Content -LiteralPath $preset)}else{@('Techniques=')}
$launch='MartysMods_Launchpad@MartysMods_LAUNCHPAD.fx'
$active=@($lines | Where-Object {$_ -match '^Techniques='} | Select-Object -First 1)
if(!$active.Count){$lines=@('Techniques=')+@($lines);$active=@('Techniques=')}
$techniques=@($active[0].Substring(11).Split(',') | Where-Object {$_})
if($techniques -notcontains $launch){
    $enabled='Techniques='+((@($launch)+$techniques) -join ',')
    $lines | ForEach-Object {if($_ -match '^Techniques='){$enabled}else{$_}} | Set-Content -LiteralPath $preset -Encoding UTF8
}
