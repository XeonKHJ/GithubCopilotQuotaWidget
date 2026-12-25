#Requires -Version 5.1
[CmdletBinding()]
param([switch]$Register, [switch]$Test, [switch]$Live)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed (exit $LASTEXITCODE)." }
}

function Restore-Package([string]$Id, [string]$Version) {
    $target = Join-Path $PSScriptRoot ".packages\$Id.$Version"
    if (!(Test-Path "$target\.restored")) {
        $archive = "$target.zip"
        Invoke-WebRequest -UseBasicParsing "https://api.nuget.org/v3-flatcontainer/$Id/$Version/$Id.$Version.nupkg" -OutFile $archive
        Expand-Archive -LiteralPath $archive -DestinationPath $target -Force
        Remove-Item -LiteralPath $archive
        New-Item -ItemType File -Path "$target\.restored" -Force | Out-Null
    }
    return $target
}

$kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
$sdk = Get-ChildItem "$kits\UnionMetadata" -Directory |
    Where-Object { (Test-Path "$($_.FullName)\Windows.winmd") -and (Test-Path "$kits\bin\$($_.Name)\x64\makeappx.exe") } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$sdk -or ([version]$sdk.Name -lt [version]'10.0.22621.0')) { throw 'Install the Windows 11 SDK (22621 or later).' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path $vswhere)) { throw 'Install Visual Studio or Build Tools with Desktop development with C++.' }
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Install Visual Studio or Build Tools with Desktop development with C++.' }
$env:PATH = "$(Split-Path $vswhere);$env:PATH"

$version = ([xml](Get-Content -Raw -LiteralPath 'AppxManifest.xml')).Package.Identity.Version
$stage = Join-Path $PSScriptRoot "out\package-$version"
$gen = Join-Path $PSScriptRoot 'out\generated'
New-Item -ItemType Directory -Force '.packages', $gen, "$stage\Assets" | Out-Null
$cpp = Restore-Package 'microsoft.windows.cppwinrt' '2.0.250303.1'
$widgets = Restore-Package 'microsoft.windowsappsdk.widgets' '2.7.2'
$cppwinrt = Get-ChildItem $cpp -Filter cppwinrt.exe -Recurse | Select-Object -First 1
$widgetMetadata = Get-ChildItem $widgets -Filter Microsoft.Windows.Widgets.winmd -Recurse | Select-Object -First 1
if (!$cppwinrt -or !$widgetMetadata) { throw 'C++/WinRT or Widgets metadata missing from the NuGet packages.' }

Invoke-Checked $cppwinrt.FullName @('-input', "$($sdk.FullName)\Windows.winmd", $widgetMetadata.FullName, '-output', $gen)

function Compile([string]$Sources, [string]$Output, [string]$Libraries) {
    $setup = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
    $command = "call `"$setup`" $($sdk.Name) >nul && cl /nologo /std:c++20 /permissive- /EHsc /O2 /MT /W4 /WX /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /I out\generated /Foout\ $Sources /Fe:$Output /link windowsapp.lib ole32.lib user32.lib $Libraries"
    Invoke-Checked $env:ComSpec @('/d', '/c', $command)
}
Compile 'src\main.cpp src\quota.cpp src\models.cpp' "out\package-$version\CopilotQuota.exe" 'shell32.lib advapi32.lib credui.lib winhttp.lib gdi32.lib'
& "$PSScriptRoot\assets.ps1" -Destination "$stage\Assets"
Copy-Item -LiteralPath 'AppxManifest.xml' -Destination $stage
Invoke-Checked "$kits\bin\$($sdk.Name)\x64\makeappx.exe" @('pack', '/d', $stage, '/p', "$PSScriptRoot\out\CopilotQuota.msix", '/o')

if ($Test -or $Live) {
    Compile 'src\tests.cpp src\quota.cpp src\models.cpp' 'out\QuotaTests.exe' 'psapi.lib shell32.lib advapi32.lib credui.lib winhttp.lib gdi32.lib'
    Invoke-Checked "$PSScriptRoot\out\QuotaTests.exe" @()
    if ($Live) { Invoke-Checked "$PSScriptRoot\out\QuotaTests.exe" @('--live') }
}

if ($Register) {
    Add-AppxPackage -Register "$stage\AppxManifest.xml"
    Get-AppxPackage -Name CopilotQuotaWidget | Select-Object Name, Version, Status
}
