@echo off
rem ps5-native-tool.exe for toolchain 2: PS5_Vulkan tooling/native (commit 7f492b4) and zlib 1.3.2, for
rem baseline x86-64 (no AVX/AVX-512, so it runs on any 64-bit PC and CI runner). Put tooling\native from
rem that commit and zlib (with zconf.h's configure-time Z_HAVE_UNISTD_H set to #if 0) beside this script.
rem Its output is byte-identical to toolchain 1's AVX-512 build (checked on the 1.2.1 runtime eboot).
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set LLVM=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin
cd /d "%~dp0"
if exist out rmdir /s /q out
mkdir out
"%LLVM%\clang-cl.exe" /nologo /O2 /MT -march=x86-64 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /I zlib /c zlib\*.c /Foout\ || exit /b 1
"%LLVM%\clang-cl.exe" /nologo /O2 /MT /EHsc /std:c++20 -march=x86-64 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /I zlib ^
  tooling\native\native_app_builder.cpp tooling\native\self_container.cpp tooling\native\elf_object.cpp ^
  tooling\native\sce_module_writer.cpp out\*.obj /Feout\ps5-native-tool.exe || exit /b 1
echo built out\ps5-native-tool.exe
