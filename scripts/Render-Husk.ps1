<#
Renders a USD file to disk with husk and hdUE. No Houdini window is needed.

  .\scripts\Render-Husk.ps1 -InputUsd shot.usd -Output out\shot.$F4.exr -Settings /Render/rendersettings -Frames 1,24
  .\scripts\Render-Husk.ps1 -InputUsd shot.usd -Settings /Render/hdUE      # as saved after an hdUE_settings node

-Settings names the render settings prim, also one made for Karma; its camera,
resolution and pictures are used unless given here. -LightModel applies where
the file has no hdUE:lightModel. Run nothing else of Houdini meanwhile.
A sequence with light groups (outputs named C_*) stops before it starts, because
it takes many times longer than one run per light; see docs/karma-workflow.md.
-AllowLightGroups renders it anyway.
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
    [switch]$AllowLightGroups,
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
$FrameCount=0   # As the file says.
if ($Frames.Count) {
    $Last=if ($Frames.Count -gt 1) {$Frames[1]} else {$Frames[0]}; $Step=if ($Frames.Count -gt 2) {$Frames[2]} else {1}
    if ($Step -lt 1 -or $Last -lt $Frames[0]) {throw 'The frame range is empty.'}
    $FrameCount=[int][math]::Floor(($Last-$Frames[0])/$Step)+1
    $Arguments+=@('-f',$Frames[0],'-n',$FrameCount,'-i',$Step)
}
if ($FrameCount -ne 1 -and -not $AllowLightGroups) {
    $Libraries=@(Get-ChildItem (Join-Path $HoudiniRoot 'houdini') -Directory -Filter 'python3.*libs')[0]
    $Before=@{}; foreach ($Name in @('PATH','PYTHONPATH','HFS')) {$Before[$Name]=[Environment]::GetEnvironmentVariable($Name,'Process')}
    try {
        $env:HFS=$HoudiniRoot; $env:PATH="$HoudiniRoot\bin;$env:PATH"; $env:PYTHONPATH=$Libraries.FullName
        $Python=Join-Path $HoudiniRoot (($Libraries.Name -replace 'libs$','' -replace '\.','')+'\python.exe')
        $ErrorActionPreference='Continue'
        # An empty argument would get lost on its way to a program.
        $Found=@(& $Python (Join-Path $PSScriptRoot 'husk_light_groups.py') $InputUsd $(if ($Settings) {$Settings} else {'-'}) $FrameCount 2>$null)
        $Checked=$LASTEXITCODE -eq 0 -and $Found.Count
    } catch {$Checked=$false} finally {$ErrorActionPreference='Stop'; Restore-HdUEEnvironment -Snapshot $Before}
    if (-not $Checked) {Write-Warning 'Could not check the file for light groups.'}
    else {
        $Groups=@($Found | Select-Object -Skip 1 | Where-Object {$_})
        if ([int]$Found[0] -gt 1 -and $Groups.Count) {
            throw ("This sequence of {0} frames asks for light groups ({1}). They settle again in every picture and take many times longer. " -f $Found[0],($Groups -join ', '))+
                'Render the sequence once per light, with the other lights inactive, and add the pictures; see docs/karma-workflow.md. -AllowLightGroups renders it anyway.'
        }
    }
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
