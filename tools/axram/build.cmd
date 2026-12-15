@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" x64_arm64 >nul || exit /b 1
set "wdk=C:\Program Files (x86)\Windows Kits\10"
set ver=10.0.28000.0
set "inc=%wdk%\Include\%ver%"
set "libkm=%wdk%\Lib\%ver%\km\arm64"
cd /d "%~dp0"
cl /nologo /c /O2 /W4 /WX /Zl /GS /kernel /D_ARM64_ /DARM64 /D_WIN64 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /I"%inc%\km" /I"%inc%\shared" /I"%inc%\km\crt" axram.c || exit /b 1
link /nologo /driver /nodefaultlib /machine:arm64 /entry:GsDriverEntry /subsystem:native /release /integritycheck /opt:ref /out:axram.sys /libpath:"%libkm%" axram.obj ntoskrnl.lib hal.lib BufferOverflowFastFailK.lib aux_klib.lib libcntpr.lib
