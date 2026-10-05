param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [ValidateSet("dev", "staging", "prod")]
    [string]$Profile = "dev",
    [switch]$Build
)

& (Join-Path $PSScriptRoot "launch.ps1") -Configuration $Configuration -Profile $Profile -Build:$Build -StatsDump -Wait
exit $LASTEXITCODE
