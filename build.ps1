<#
.SYNOPSIS
Builds Steamgrator-Switch on Windows, with podman or docker. See BUILDING.md.
.EXAMPLE
.\build.ps1 image     # once: the container image with the Switch 2 devkit
.\build.ps1           # everything: out\sd\ and out\steamgrator-proxy.exe
.\build.ps1 proxy     # only the proxy (with Visual Studio when installed, else in the container)
#>
param(
  [ValidateSet('all', 'image', 'deps', 'app', 'proxy', 'package')][string]$Stage = 'all',
  [string]$Image = 'steamgrator-switch',
  [string]$Proxy = '',        # optional, proxy.txt on the SD is the usual way
  [string]$Version = '1.0',
  [string]$UpdateUrl = ''
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

function Invoke-Tool([string]$exe, [string[]]$arguments) {
  & $exe @arguments
  if ($LASTEXITCODE) { throw "$exe failed ($LASTEXITCODE)" }
}

function Get-Engine {
  foreach ($e in 'podman', 'docker') { if (Get-Command $e -ErrorAction SilentlyContinue) { return $e } }
  throw 'podman or docker is needed (BUILDING.md)'
}

function Invoke-Container([string]$what) {   # no network, everything is in the image or in deps
  Invoke-Tool (Get-Engine) @('run', '--rm', '--network', 'none', '-v', "${root}:/work", '-w', '/work',
    '-e', "SG_PROXY=$Proxy", '-e', "SG_VERSION=$Version", '-e', "SG_UPDATE_URL=$UpdateUrl", $Image, 'bash', 'build.sh', $what)
}

function Get-Deps {
  foreach ($line in Get-Content "$root\app\third_party.txt") {
    if (-not $line.Trim() -or $line.StartsWith('#')) { continue }
    $name, $url, $commit = -split $line
    $dir = "$root\app\third_party\$name"
    if ((Test-Path "$dir\.commit") -and (Get-Content "$dir\.commit" -TotalCount 1) -eq $commit) { continue }
    Write-Host "deps: $name $($commit.Substring(0, 12))"
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory -Force $dir | Out-Null
    Invoke-Tool git @('-C', $dir, 'init', '-q')
    Invoke-Tool git @('-C', $dir, '-c', 'core.autocrlf=false', 'fetch', '-q', '--depth', '1', $url, $commit)
    Invoke-Tool git @('-C', $dir, '-c', 'core.autocrlf=false', 'checkout', '-q', 'FETCH_HEAD')
    [IO.File]::WriteAllText("$dir\.commit", "$commit`n")
  }
}

function Build-Proxy {
  & "$root\proxy\build.bat" "$root\out"
  if ($LASTEXITCODE) {
    Write-Host 'Building the proxy in the container instead.'
    Invoke-Container proxy
  }
}

switch ($Stage) {
  'image' { Invoke-Tool (Get-Engine) @('build', '-t', $Image, $root) }
  'deps' { Get-Deps }
  'proxy' { Build-Proxy }
  'all' { Get-Deps; Invoke-Container app; Build-Proxy; Invoke-Container package }
  default { Invoke-Container $Stage }
}
