@echo off
rem nup-extract.exe (nup-extract.c with third_party\zstd), for baseline x86-64. The builder workflow builds it the same
rem way with the runner's Visual Studio; locally this needs the Visual Studio 2022 Build Tools (C++).
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -property installationPath`) do set "VS=%%i"
if not defined VS (echo Visual Studio with C++ was not found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist out mkdir out
cl /nologo /O2 /MT /DNDEBUG /W3 nup-extract.c /Fo:out\nup-extract.obj /Fe:out\nup-extract.exe || exit /b 1
echo built %~dp0out\nup-extract.exe
