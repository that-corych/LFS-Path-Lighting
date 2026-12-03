[CmdletBinding()]
param([Parameter(Mandatory)][string]$GameDirectory, [switch]$FrameGeneration)
$ErrorActionPreference='Stop'
$game=Get-Item -LiteralPath $GameDirectory
$exe=Join-Path $game.FullName 'LFS.exe'
if(!(Test-Path -LiteralPath $exe) -or (Get-FileHash -LiteralPath $exe).Hash -ne '5529B94E731746EFF85465CBE05AFEB169457E78C3531894789826FCD8AB41F7'){
    throw 'Select the directory containing the tested Windows LFS 0.8C42 executable.'
}
foreach($file in 'LfsPathLighting.addon32','LfsPathRenderer.exe'){
    if(!(Test-Path "$PSScriptRoot/$file")){throw 'Extract the Windows release ZIP and run its Install.ps1.'}
}
if(Get-Process LFS -ErrorAction SilentlyContinue | Where-Object {$_.Path -eq $exe}){
    throw 'Close this copy of LFS and run the installer again.'
}
$cache=Join-Path ([IO.Path]::GetTempPath()) ('lfs-path-lighting-'+[guid]::NewGuid().ToString('N'))
[void](New-Item $cache -ItemType Directory)
$ProgressPreference='SilentlyContinue'
function Get-VerifiedFile($url,$path,$sha){
    Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $path
    if((Get-FileHash -LiteralPath $path).Hash -ne $sha){throw "SHA-256 mismatch for $url"}
}
$sdk='https://raw.githubusercontent.com/NVIDIA/DLSS/9981c6350dc58c0ce21f024fd65e31e851c31689/lib/Windows_x86_64/rel'
$models=@{
    'nvngx_dlss.dll'='D00B5B0AB29C3CA101B70C3A5ECB3A01B7EF33766A3383A28A18623083E6123E'
    'nvngx_dlssd.dll'='B49435AE346F227FEAFE7BBE937D88277EA0EE7323975EC06488F377FDB46CEE'
}
$runtime=Join-Path $game.FullName 'LfsPathNGX'
try{
    foreach($name in $models.Keys){
        $existing=Join-Path $runtime $name
        if((Test-Path $existing) -and (Get-FileHash $existing).Hash -eq $models[$name]){continue}
        Get-VerifiedFile "$sdk/$name" "$cache/$name" $models[$name]
        $sign=Get-AuthenticodeSignature "$cache/$name"
        if($sign.Status -ne 'Valid' -or $sign.SignerCertificate.Subject -notmatch 'NVIDIA'){throw "Unexpected publisher for $name"}
    }
    if($FrameGeneration){
        Get-VerifiedFile 'https://github.com/Capt-Hunter/HSF/releases/download/v0.10.1/HSF-0.10.1.zip' "$cache/hsf.zip" '41E1A6FDF5A4E4963E50BBF55C2B69B002E6052290647886307A5448B3CFD384'
        Get-VerifiedFile 'https://codeload.github.com/martymcmodding/iMMERSE/zip/f57d3afa1ebe5d1fd6152d4f6fb9a2e75bd1d1cb' "$cache/flow.zip" 'F9B0C851C4F184743561AA90D1CE503260CF1E7B5C0E8C34AD5CDCEE3C151A6A'
        Expand-Archive "$cache/hsf.zip" "$cache/hsf-release"
        Expand-Archive "$cache/flow.zip" "$cache/launchpad"
    }
    [void](New-Item $runtime -ItemType Directory -Force)
    foreach($name in $models.Keys){
        if(Test-Path "$cache/$name"){Copy-Item "$cache/$name" $runtime -Force}
    }
    foreach($name in 'LfsPathRenderer.exe','LfsPathLighting.addon32'){
        Copy-Item "$PSScriptRoot/$name" $game.FullName -Force
    }
    if($FrameGeneration){
        & "$PSScriptRoot/Install-FrameGen.ps1" -GameDirectory $game.FullName -DependencyDirectory $cache
    }
    Write-Output "Installed LFS Path Lighting in $game"
}finally{
    if((Split-Path $cache -Parent) -eq ([IO.Path]::GetTempPath()).TrimEnd('\') -and (Split-Path $cache -Leaf) -match '^lfs-path-lighting-[a-f0-9]{32}$'){
        Remove-Item -LiteralPath $cache -Recurse -Force
    }
}
