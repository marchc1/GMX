param(
	[ValidateSet("debug", "release")]
	[string]$Config = "debug",
	[switch]$Test,
	[switch]$Deploy,
	# the game client: launcher.dll and gmx.dll, after the stock launcher.dll is kept as launcher_stock.dll
	[switch]$DeployClient,
	# vbsp, vvis and vrad from tools/mapbuild
	[switch]$MapTools
)

$installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
$env:PATH = "$installer;$env:PATH"
$vs = & "$installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "No Visual Studio install with the x64 C++ tools found" }

Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll" -ErrorAction Stop
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" | Out-Null

# Machine paths (GMX_DEDICATED_DIR, GMX_CLIENT_DIR) as environment variables, kept out of the repo
$local = Join-Path $PSScriptRoot "build.local.ps1"
if (Test-Path $local) { . $local }

# VS ships a newer cmake and ninja than whatever is on PATH
$env:PATH = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;$env:PATH"

Push-Location $PSScriptRoot
try {
	cmake --preset windows "-DGMX_BUILD_MAP_TOOLS=$(if ($MapTools) { 'ON' } else { 'OFF' })"
	if ($LASTEXITCODE) { throw "configure failed" }

	cmake --build --preset "windows-$Config"
	if ($LASTEXITCODE) { throw "build failed" }

	if ($Test) {
		ctest --preset "windows-$Config"
		if ($LASTEXITCODE) { throw "tests failed" }
	}

	if ($Deploy) {
		cmake --build --preset "windows-$Config" --target deploy-dedicated
		if ($LASTEXITCODE) { throw "deploy failed" }
	}

	if ($DeployClient) {
		cmake --build --preset "windows-$Config" --target deploy-client
		if ($LASTEXITCODE) { throw "client deploy failed" }
	}
}
finally {
	Pop-Location
}
