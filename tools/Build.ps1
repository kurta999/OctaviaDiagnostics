[CmdletBinding()]
param(
    [string] $CubeG4 = (Join-Path $env:USERPROFILE 'STM32Cube\Repository\STM32Cube_FW_G4_V1.6.3'),
    [string] $CubeIde = 'C:\ST\STM32CubeIDE_2.2.0\STM32CubeIDE'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

function Find-Tool([string] $Name, [string] $Plugin) {
    $plugins = Join-Path $CubeIde 'plugins'
    if (Test-Path -LiteralPath $plugins) {
        $pluginDirectories = Get-ChildItem -LiteralPath $plugins -Directory -Filter $Plugin |
            Sort-Object Name -Descending
        foreach ($directory in $pluginDirectories) {
            $candidate = Join-Path $directory.FullName "tools\bin\$Name"
            if (Test-Path -LiteralPath $candidate) { return $candidate }
        }
    }
    $command = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    throw "Cannot find $Name. Put it on PATH or set -CubeIde to the STM32CubeIDE program folder."
}

$cmake = Find-Tool 'cmake.exe' 'com.st.stm32cube.ide.mcu.externaltools.cmake.win32_*'
$ninja = Find-Tool 'ninja.exe' 'com.st.stm32cube.ide.mcu.externaltools.ninja.win32_*'
$gcc = Find-Tool 'arm-none-eabi-gcc.exe' 'com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.*.win32_*'

$build = Join-Path $root 'build'
$toolchain = Join-Path $root 'cmake\arm-gcc.cmake'
$oldPath = $env:PATH
try {
    $env:PATH = "$(Split-Path -Parent $gcc);$oldPath"
    $configure = @(
        '-S', $root, '-B', $build, '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$ninja",
        "-DCMAKE_TOOLCHAIN_FILE=$toolchain", "-DSTM32_CUBE_G4=$CubeG4", '-DCMAKE_BUILD_TYPE=Debug'
    )
    & $cmake @configure
    if ($LASTEXITCODE -ne 0) { throw 'CMake configuration failed.' }
    & $cmake --build $build
    if ($LASTEXITCODE -ne 0) { throw 'Firmware build failed.' }
} finally {
    $env:PATH = $oldPath
}
