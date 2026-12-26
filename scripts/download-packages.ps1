# Download Windows App SDK NuGet dependency closure (~323 MB)
# into local feed folder packages-cache\ so msbuild restore runs offline.
# Uses curl.exe (built into Windows 10+), resume supported.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dir  = Join-Path $root 'packages-cache'
New-Item -ItemType Directory -Force -Path $dir | Out-Null

$base = 'https://api.nuget.org/v3-flatcontainer'
$pkgs = @(
    @('Microsoft.WindowsAppSDK',                '1.8.260804001'),
    @('Microsoft.WindowsAppSDK.Base',           '1.8.251216001'),
    @('Microsoft.Windows.SDK.BuildTools',       '10.0.26100.4654'),
    @('Microsoft.Windows.SDK.BuildTools.MSIX',  '1.7.20250829.1'),
    @('Microsoft.WindowsAppSDK.Foundation',     '1.8.260803002'),
    @('Microsoft.WindowsAppSDK.InteractiveExperiences', '1.8.260708001'),
    @('Microsoft.WindowsAppSDK.WinUI',          '1.8.260803003'),
    @('Microsoft.Web.WebView2',                 '1.0.3179.45'),
    @('Microsoft.WindowsAppSDK.DWrite',         '1.8.25122902'),
    @('Microsoft.WindowsAppSDK.Widgets',        '1.8.251231004'),
    @('Microsoft.WindowsAppSDK.AI',             '1.8.79'),
    @('Microsoft.WindowsAppSDK.ML',             '1.8.2197'),
    @('Microsoft.WindowsAppSDK.Runtime',        '1.8.260804001'),
    @('Microsoft.Windows.CppWinRT',             '2.0.250303.1'),
    @('System.Numerics.Tensors',                '9.0.0')
)

foreach ($p in $pkgs) {
    $id = $p[0]; $ver = $p[1]
    $idl = $id.ToLower()
    $file = Join-Path $dir "$idl.$ver.nupkg"
    if ((Test-Path $file) -and ((Get-Item $file).Length -gt 50000)) {
        Write-Host "[skip] $id $ver"
        continue
    }
    Write-Host "[get ] $id $ver"
    & curl.exe -fL --retry 3 -C - -o $file "$base/$idl/$ver/$idl.$ver.nupkg"
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[FAIL] $id $ver (curl exit $LASTEXITCODE)"
        exit 1
    }
}

Write-Host ''
Write-Host 'Done. 15 packages in packages-cache'
Write-Host 'Now run build-ui.bat'
