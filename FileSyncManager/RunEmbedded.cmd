@echo off
setlocal
cd /d "%~dp0"
if not defined VSCMD_VER call "C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
set "out=..\build\obj\ManagerTests"
if not exist "%out%" mkdir "%out%"
set "bin=..\build\x64\Release"
cl /std:c++17 /nologo /W4 /utf-8 /EHsc /O2 /DNDEBUG /DUNICODE /D_UNICODE /MD /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DWINVER=0x0601 /D_WIN32_WINNT=0x0601 /I"..\Common" /Fo"%out%\EmbeddedTests.obj" /Fe"%out%\EmbeddedTests.exe" EmbeddedTests.cpp /link /LTCG /SUBSYSTEM:CONSOLE "%bin%\Common.lib" ws2_32.lib advapi32.lib bcrypt.lib iphlpapi.lib shell32.lib ole32.lib
if errorlevel 1 exit /b 1
"%out%\EmbeddedTests.exe" "%bin%\FileClient.exe" "%bin%\FolderService\FileClient.exe" "%bin%\FileServer.exe"
exit /b %errorlevel%
