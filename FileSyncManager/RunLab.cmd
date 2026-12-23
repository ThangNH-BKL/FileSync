@echo off
setlocal
if not defined VSCMD_VER call "C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
pushd "%~dp0"
set "out=..\build\obj\ManagerTests"
if not exist "%out%" mkdir "%out%"
cl /std:c++17 /nologo /W4 /utf-8 /EHsc /O2 /DNDEBUG /DUNICODE /D_UNICODE /MD /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DWINVER=0x0601 /D_WIN32_WINNT=0x0601 /I"..\Common" /Fo"%out%\ManagerTests.obj" /Fe"%out%\ManagerTests.exe" ManagerTests.cpp /link /LTCG /SUBSYSTEM:CONSOLE "..\build\x64\Release\Common.lib" ws2_32.lib advapi32.lib bcrypt.lib iphlpapi.lib shell32.lib ole32.lib
if errorlevel 1 goto finish
"%out%\ManagerTests.exe"
:finish
set "rc=%errorlevel%"
popd
exit /b %rc%
