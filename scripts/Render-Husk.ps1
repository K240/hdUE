<#
Renders a USD file to disk with husk and hdUE. No Houdini window is needed.

  .\scripts\Render-Husk.ps1 -InputUsd shot.usd -Output out\shot.$F4.exr -Settings /Render/rendersettings -Frames 1,24
  .\scripts\Render-Husk.ps1 -InputUsd shot.usd -Settings /Render/hdUE      # as saved after an hdUE_settings node

-Settings names the render settings prim, also one made for Karma; its camera,
resolution and pictures are used unless given here. -LightModel applies where
the file has no hdUE:lightModel. Run nothing else of Houdini meanwhile.
#>
param(
    [Parameter(Mandatory=$true)][string]$InputUsd,
    [string]$Output='',
    [string]$Settings='',
    [string]$Camera='',
    [int[]]$Resolution=@(),
    [int[]]$Frames=@(),
    [ValidateSet('karma','hdue')][string]$LightModel='karma',
    [string]$RuntimeConfig='',
    [string]$HoudiniRoot='',
    [string]$BuildDirectory='',
    [string]$Log='',
    [string[]]$HuskArguments=@()
)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'Local-Paths.ps1')
$TaskRoot=Split-Path -Parent $PSScriptRoot
$HoudiniRoot=Get-HdUELocalPath -Key houdini_root -Value $HoudiniRoot
$BuildDirectory=Get-HdUELocalPath -Key houdini_build_root -Value $BuildDirectory -Optional
if (-not $BuildDirectory) {$BuildDirectory=Join-Path $TaskRoot 'build\houdini-22.0.466'}
$RuntimeConfig=Get-HdUELocalPath -Key runtime_config -Value $RuntimeConfig -Optional
if (-not $RuntimeConfig) {$RuntimeConfig=Join-Path $TaskRoot 'out\project-assets\active-houdini.json'}
if (-not (Test-Path -LiteralPath $RuntimeConfig)) {throw 'Specify a prepared -RuntimeConfig.'}
$Runtime=Get-Content -LiteralPath $RuntimeConfig -Raw | ConvertFrom-Json
if (Get-Process houdini*,hython*,husk* -ErrorAction SilentlyContinue) {throw 'Houdini or husk is already running.'}
$InputUsd=(Resolve-Path -LiteralPath $InputUsd).Path
if ($Resolution.Count -notin 0,2) {throw '-Resolution takes a width and a height.'}
if ($Frames.Count -gt 3) {throw '-Frames takes first, last and step.'}
$Arguments=@('--verbose','3','-R','HdUEHoudiniRendererPlugin')
if ($Output) {
    $Output=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Output) | Out-Null
    $Arguments+=@('-o',$Output.Replace('\','/'))
}
if ($Settings) {$Arguments+=@('-s',$Settings)}
if ($Camera) {$Arguments+=@('-c',$Camera)}
if ($Resolution.Count) {$Arguments+=@('-r',$Resolution[0],$Resolution[1])}
if ($Frames.Count) {
    $Last=if ($Frames.Count -gt 1) {$Frames[1]} else {$Frames[0]}; $Step=if ($Frames.Count -gt 2) {$Frames[2]} else {1}
    if ($Step -lt 1 -or $Last -lt $Frames[0]) {throw 'The frame range is empty.'}
    $Arguments+=@('-f',$Frames[0],'-n',([math]::Floor(($Last-$Frames[0])/$Step)+1),'-i',$Step)
}
$Arguments+=$HuskArguments+$InputUsd.Replace('\','/')
if (-not $Log) {$Log=Join-Path $TaskRoot ('out\husk\'+(Get-Date -Format 'yyyyMMdd-HHmmss')+'.log')}
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Log) | Out-Null
$Names=@('HDUE_BACKEND_DLL','HDUE_PROJECT','HDUE_LIGHT_MODEL','PXR_PLUGINPATH_NAME')
$Previous=@{}; foreach ($Name in $Names) {$Previous[$Name]=[Environment]::GetEnvironmentVariable($Name,'Process')}
$Clock=[Diagnostics.Stopwatch]::StartNew()
try {
    $env:HDUE_BACKEND_DLL=$Runtime.backend_dll; $env:HDUE_PROJECT=$Runtime.runtime_project; $env:HDUE_LIGHT_MODEL=$LightModel
    $env:PXR_PLUGINPATH_NAME=Join-Path $BuildDirectory 'resources'
    $ErrorActionPreference='Continue'
    & (Join-Path $HoudiniRoot 'bin\husk.exe') @Arguments *> $Log
    $Code=$LASTEXITCODE
} finally {$ErrorActionPreference='Stop'; Restore-HdUEEnvironment -Snapshot $Previous}
$Text=Get-Content -LiteralPath $Log
$Saved=@($Text | Select-String 'Saved Image: (.+)$' | ForEach-Object {$_.Matches[0].Groups[1].Value.Trim()})
$Text | Select-String 'hdUE:|Unable to|Error saving' | Select-Object -First 20 | ForEach-Object {Write-Warning $_.Line}
if ($Code -or -not $Saved.Count) {throw "husk wrote no picture (exit $Code); see $Log"}
$Saved | ForEach-Object {Write-Output "Saved $_"}
Write-Output ("{0} pictures in {1:n1} s. Log: {2}" -f $Saved.Count,$Clock.Elapsed.TotalSeconds,$Log)
