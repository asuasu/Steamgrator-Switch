@echo off
rem Usage: proxy\build.bat [output folder]
setlocal
set "HERE=%~dp0"
set "OUT=%~1"
if "%OUT%"=="" set "OUT=%HERE%..\out"
where cl >nul 2>nul && goto build
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto novs
set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS goto novs
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
:build
if not exist "%OUT%" mkdir "%OUT%"
set "OBJ=%TEMP%\steamgrator-proxy-build"
if not exist "%OBJ%" mkdir "%OBJ%"
pushd "%HERE%"
rc /nologo /fo "%OBJ%\proxy.res" proxy.rc || goto fail
cl /nologo /c /O2 /MT /w /Fo"%OBJ%\\" zstd\zstd.c || goto fail
cl /nologo /std:c++17 /utf-8 /O2 /MT /W4 /EHsc /D_CRT_SECURE_NO_WARNINGS /Fo"%OBJ%\\" /Fe"%OUT%\steamgrator-proxy.exe" proxy.cpp library.cpp "%OBJ%\zstd.obj" "%OBJ%\proxy.res" /link ws2_32.lib iphlpapi.lib shell32.lib advapi32.lib /MANIFEST:NO || goto fail
popd
exit /b 0
:fail
popd
exit /b 1
:novs
echo Visual Studio with the C++ tools was not found. Install "Build Tools for Visual Studio" or use proxy/build.sh with MinGW-w64.
exit /b 1
