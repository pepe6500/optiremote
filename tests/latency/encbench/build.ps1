# encbench를 만든다. 사용: build.ps1 -Source <measure.patch를 적용한 소스> -Build <build.ps1의 Cache> -NvHeader <nvEncodeAPI.h가 있는 폴더> -Out <폴더>
param([Parameter(Mandatory)]$Source,[Parameter(Mandatory)]$Build,[Parameter(Mandatory)]$NvHeader,[Parameter(Mandatory)]$Out)
$ErrorActionPreference='Stop'
$vs='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force $Out | Out-Null
$libs=(Get-ChildItem "$Build\build-x64" -Recurse -Filter '*.lib' | Where-Object { $_.FullName -match '\\Release\\' -and $_.Name -in 'media.lib','lat_trace.lib' }).FullName | ForEach-Object { '"'+$_+'"' }
$cmd='call "'+$vs+'" >nul && cl /nologo /std:c++20 /utf-8 /O2 /MT /GL /GR- /EHs-c- /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /D_HAS_EXCEPTIONS=0 /I"'+$Source+'\windows\host" /I"'+$NvHeader+'" /Fo"'+$Out+'\\" /Fe"'+$Out+'\encbench.exe" "'+$PSScriptRoot+'\encbench.cpp" "'+$Source+'\windows\host\NoEhStubs.cpp" '+($libs -join ' ')+' d3d11.lib dxgi.lib mf.lib mfplat.lib mfuuid.lib ole32.lib oleaut32.lib winmm.lib user32.lib gdi32.lib advapi32.lib d3dcompiler.lib windowsapp.lib shcore.lib'
$bat="$Out\build.cmd"; Set-Content -LiteralPath $bat -Value ('@echo off',$cmd) -Encoding ascii
& cmd /c $bat
exit $LASTEXITCODE
