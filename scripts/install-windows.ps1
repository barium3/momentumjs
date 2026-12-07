[CmdletBinding()]
param(
  [ValidateSet('Debug', 'Release')]
  [string]$Configuration = 'Release',

  [string]$ArtifactDirectory = '',

  [string]$PluginDirectory =
    'C:\Program Files\Adobe\Common\Plug-ins\7.0\MediaCore\Momentum',

  [string]$CepDirectory =
    (Join-Path $env:APPDATA 'Adobe\CEP\extensions\momentumjs'),

  [string]$RuntimeDirectory =
    (Join-Path $env:LOCALAPPDATA 'Momentum\runtime'),

  [string]$UninstallerDirectory =
    (Join-Path $env:LOCALAPPDATA 'Momentum\uninstall'),

  [ValidateRange(6, 20)]
  [int[]]$CepMajorVersions = @(6, 7, 8, 9, 10, 11, 12, 13, 14, 15),

  [switch]$SkipCepDebugMode,

  [Parameter(DontShow = $true)]
  [switch]$AutoElevate,

  [Parameter(DontShow = $true)]
  [switch]$Elevated
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Test-Administrator {
  $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
  $principal = [Security.Principal.WindowsPrincipal]::new($identity)
  return $principal.IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator
  )
}

$rootDirectory = Split-Path -Parent $PSScriptRoot
$releaseExtensionDirectory = Join-Path $rootDirectory 'extension'
if (Test-Path (Join-Path $releaseExtensionDirectory 'CSXS\manifest.xml')) {
  $extensionDirectory = $releaseExtensionDirectory
} else {
  $extensionDirectory = $rootDirectory
}

if ([string]::IsNullOrWhiteSpace($ArtifactDirectory)) {
  $releaseArtifactDirectory = Join-Path $rootDirectory 'native\windows'
  $sourceArtifactDirectory = Join-Path `
    $rootDirectory "build-windows-static\$Configuration"
  if (Test-Path (Join-Path $releaseArtifactDirectory 'Momentum.aex')) {
    $ArtifactDirectory = $releaseArtifactDirectory
  } else {
    $ArtifactDirectory = $sourceArtifactDirectory
  }
}

$pluginSource = Join-Path $ArtifactDirectory 'Momentum.aex'
$analysisSource = Join-Path $ArtifactDirectory 'MomentumAnalysis.exe'
if (Get-Process AfterFX -ErrorAction SilentlyContinue) {
  throw 'After Effects is running. Close it before installing Momentum.'
}
if (!(Test-Path $pluginSource)) {
  throw "Missing plugin artifact: $pluginSource"
}
if (!(Test-Path -LiteralPath $analysisSource -PathType Leaf)) {
  throw "Missing Windows analysis helper: $analysisSource"
}
if (!(Test-Path (Join-Path $extensionDirectory 'CSXS\manifest.xml'))) {
  throw "Missing CEP extension payload: $extensionDirectory"
}

function Copy-DirectoryContents {
  param(
    [Parameter(Mandatory = $true)][string]$Source,
    [Parameter(Mandatory = $true)][string]$Destination
  )

  if (!(Test-Path $Source)) {
    throw "Missing extension directory: $Source"
  }
  New-Item -ItemType Directory -Force -Path $Destination | Out-Null
  Get-ChildItem -Force $Source | ForEach-Object {
    Copy-Item -Force -Recurse -Path $_.FullName -Destination $Destination
  }
}

$installedPlugin = Join-Path $PluginDirectory 'Momentum.aex'
if (Test-Administrator) {
  New-Item -ItemType Directory -Force -Path $PluginDirectory | Out-Null
  Copy-Item -Force $pluginSource (Join-Path $PluginDirectory 'Momentum.aex')

  $sourceHash = (Get-FileHash -Algorithm SHA256 $pluginSource).Hash
  $installedHash = (Get-FileHash -Algorithm SHA256 $installedPlugin).Hash
  if ($sourceHash -ne $installedHash) {
    throw "Installed plug-in verification failed: $installedPlugin"
  }

  $artifactDlls = @(Get-ChildItem $ArtifactDirectory -File -Filter '*.dll')
  $artifactDllNames = @($artifactDlls | ForEach-Object { $_.Name })
  $artifactDlls | ForEach-Object {
    Copy-Item -Force $_.FullName (Join-Path $PluginDirectory $_.Name)
  }
  Get-ChildItem $PluginDirectory -File -Filter '*.dll' | Where-Object {
    $artifactDllNames -notcontains $_.Name
  } | ForEach-Object {
    Write-Host "Removing stale plugin dependency: $($_.Name)"
    Remove-Item -Force $_.FullName
  }

  $obsoletePluginRuntime = Join-Path $PluginDirectory 'runtime'
  if (Test-Path $obsoletePluginRuntime) {
    Remove-Item -Recurse -Force $obsoletePluginRuntime
    Write-Host "Removed obsolete plugin runtime: $obsoletePluginRuntime"
  }
  if ($Elevated) { return }
} elseif ($AutoElevate -and !$Elevated) {
  # Only the MediaCore files belong to the machine. The parent process keeps
  # its own profile and HKCU even when UAC prompts for another account.
  $artifactPath = (Resolve-Path -LiteralPath $ArtifactDirectory).ProviderPath
  $pluginPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($PluginDirectory)
  $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'),
    '-Elevated', '-ArtifactDirectory', ('"' + ($artifactPath -replace '(\\+)$', '$1$1') + '"'),
    '-PluginDirectory', ('"' + ($pluginPath -replace '(\\+)$', '$1$1') + '"'))
  $process = Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $arguments -Wait -PassThru
  if ($process.ExitCode -ne 0) { exit $process.ExitCode }
} else {
  throw 'Use install.cmd or run the installation from an elevated PowerShell session.'
}

New-Item -ItemType Directory -Force -Path $RuntimeDirectory | Out-Null
New-Item -ItemType Directory -Force -Path $CepDirectory | Out-Null
foreach ($directoryName in @('bundle', 'CSXS', 'footage', 'js', 'jsx')) {
  $destination = Join-Path $CepDirectory $directoryName
  if (Test-Path $destination) {
    Remove-Item -Recurse -Force $destination
  }
  Copy-DirectoryContents `
    -Source (Join-Path $extensionDirectory $directoryName) `
    -Destination $destination
}
foreach ($fileName in @('index.html', 'styles.css')) {
  $source = Join-Path $extensionDirectory $fileName
  if (!(Test-Path $source)) {
    throw "Missing extension file: $source"
  }
  Copy-Item -Force $source (Join-Path $CepDirectory $fileName)
}

$analysisDirectory = Join-Path $CepDirectory 'bin'
New-Item -ItemType Directory -Force -Path $analysisDirectory | Out-Null
$analysisDestination = Join-Path $analysisDirectory 'MomentumAnalysis.exe'
Copy-Item -LiteralPath $analysisSource -Destination $analysisDestination -Force
$webViewLoader = Join-Path $ArtifactDirectory 'WebView2Loader.dll'
if (Test-Path -LiteralPath $webViewLoader -PathType Leaf) {
  Copy-Item -LiteralPath $webViewLoader -Destination $analysisDirectory -Force
}
if ((Get-FileHash -Algorithm SHA256 $analysisSource).Hash -ne
    (Get-FileHash -Algorithm SHA256 $analysisDestination).Hash) {
  throw "Installed analysis helper verification failed: $analysisDestination"
}

New-Item -ItemType Directory -Force -Path $UninstallerDirectory | Out-Null
Copy-Item -Force `
  (Join-Path $rootDirectory 'uninstall.cmd') `
  (Join-Path $UninstallerDirectory 'uninstall.cmd')
Copy-Item -Force `
  (Join-Path $rootDirectory 'scripts\uninstall-windows.ps1') `
  (Join-Path $UninstallerDirectory 'uninstall-windows.ps1')

$userSource = Join-Path $extensionDirectory 'user'
$userDestination = Join-Path $CepDirectory 'user'
New-Item -ItemType Directory -Force -Path $userDestination | Out-Null
if (Test-Path $userSource) {
  Get-ChildItem $userSource -Recurse -File | ForEach-Object {
    $relativePath = $_.FullName.Substring($userSource.Length).TrimStart('\')
    $destinationPath = Join-Path $userDestination $relativePath
    if (!(Test-Path $destinationPath)) {
      New-Item -ItemType Directory -Force -Path `
        (Split-Path -Parent $destinationPath) | Out-Null
      Copy-Item $_.FullName $destinationPath
    }
  }
}

if (!$SkipCepDebugMode) {
  foreach ($version in ($CepMajorVersions | Sort-Object -Unique)) {
    $debugKey = "HKCU:\Software\Adobe\CSXS.$version"
    New-Item -Force -Path $debugKey | Out-Null
    New-ItemProperty `
      -Path $debugKey `
      -Name 'PlayerDebugMode' `
      -PropertyType String `
      -Value '1' `
      -Force | Out-Null
  }
}

Write-Host 'Momentum for Windows installed.'
Write-Host "Plugin: $installedPlugin"
Write-Host "Runtime: $RuntimeDirectory"
Write-Host "CEP extension: $CepDirectory"
Write-Host "Uninstaller: $(Join-Path $UninstallerDirectory 'uninstall.cmd')"
if ($SkipCepDebugMode) {
  Write-Host 'Unsigned CEP mode was not changed.'
} else {
  Write-Host "Unsigned CEP mode enabled for CSXS versions: $CepMajorVersions"
}
Write-Host 'Restart After Effects before testing.'
