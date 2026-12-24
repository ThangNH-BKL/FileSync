@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /utf-8 /O2 /DNDEBUG /DUNICODE /D_UNICODE /MD /I"..\Common" /I"..\Tests" InventoryLab.cpp MoveServer.obj /Fe:InventoryLab.exe /link /LTCG ..\build\x64\Release\Common.lib Advapi32.lib
if errorlevel 1 exit /b 1
InventoryLab.exe
exit /b %errorlevel%
