@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
set "args=/nologo /std:c++17 /W4 /EHsc /utf-8 /O2 /DNDEBUG /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 /MD /I..\Common /I..\FileServer"
cl %args% ..\Tests\Portable\test_source_notes.cpp
if errorlevel 1 exit /b 1
test_source_notes.exe
if errorlevel 1 exit /b 1
cl %args% ..\Tests\Portable\test_source_retry_policy.cpp
if errorlevel 1 exit /b 1
test_source_retry_policy.exe
if errorlevel 1 exit /b 1
cl %args% Test-ManagedWatcher.cpp /Fe:ManagedWatcher.exe /link /LTCG ..\build\x64\Release\Common.lib Advapi32.lib
if errorlevel 1 exit /b 1
ManagedWatcher.exe
exit /b %errorlevel%
