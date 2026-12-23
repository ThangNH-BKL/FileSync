@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
link /nologo /LTCG /out:LoopbackSuite.exe ..\build\obj\Tests\x64\Release\*.obj MoveServer.obj ..\build\x64\Release\Common.lib Advapi32.lib
if errorlevel 1 exit /b 1
LoopbackSuite.exe > suite-final.txt 2> suite-stderr.txt
exit /b %errorlevel%
