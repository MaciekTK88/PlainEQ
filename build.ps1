# Builds PlainEQ, runs all tests and puts the finished program in dist\PlainEQ.exe.
# Needs Visual Studio 2022 (Desktop development with C++) and CMake; downloads nothing.
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
cmake -S . -B build -G 'Visual Studio 17 2022' -A x64
if ($LASTEXITCODE) { exit 1 }
cmake --build build --config Release --parallel
if ($LASTEXITCODE) { exit 1 }
ctest --test-dir build -C Release -j 8 --output-on-failure
if ($LASTEXITCODE) { exit 1 }
New-Item -ItemType Directory -Force dist | Out-Null
Copy-Item build\Release\PlainEQ.exe dist\PlainEQ.exe -Force
Write-Host "Ready: $PSScriptRoot\dist\PlainEQ.exe"
