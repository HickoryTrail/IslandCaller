[CmdletBinding()]
param(
    [switch]$VerifyOnly,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\artifacts\urlhandler')
)

$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'Install Visual Studio with the Desktop development with C++ workload.' }

$project = Join-Path $PSScriptRoot '..\IslandCaller.UrlHandler\IslandCaller.UrlHandler.vcxproj'
if (!$VerifyOnly) {
    & "$installation\MSBuild\Current\Bin\MSBuild.exe" $project /nologo /verbosity:minimal /p:Configuration=Release /p:Platform=x64
    if ($LASTEXITCODE -ne 0) { throw 'Failed to build IslandCaller.UrlHandler.' }
}

$exe = Join-Path (Split-Path $project) 'bin\x64\Release\IslandCaller.UrlHandler.exe'
$toolsVersion = (Get-Content "$installation\VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt" -Raw).Trim()
$dependencies = & "$installation\VC\Tools\MSVC\$toolsVersion\bin\Hostx64\x64\dumpbin.exe" /dependents $exe
if ($LASTEXITCODE -ne 0) { throw 'Failed to inspect UrlHandler dependencies.' }
$runtime = $dependencies -match '^\s*(msvcp|vcruntime|concrt|ucrtbase|api-ms-win-crt-).*\.dll\s*$'
if ($runtime) { throw "Unexpected dynamic C/C++ runtime dependency: $runtime" }

if ($VerifyOnly) { return }
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
Copy-Item -LiteralPath $exe -Destination $OutputDirectory -Force
