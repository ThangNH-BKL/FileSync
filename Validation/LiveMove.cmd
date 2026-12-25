@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
python -c "from pathlib import Path;s=Path('../Common/ServerEngine.cpp').read_text(encoding='utf-8-sig');addr='addr.sin_addr.s_addr = INADDR_ANY;';assert s.count(addr)==1;Path('MoveServer.cpp').write_text(s.replace(addr,'addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);'),encoding='utf-8')"
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /utf-8 /O2 /DNDEBUG /DUNICODE /D_UNICODE /MD /I"..\Common" /I"..\Tests" LiveMove.cpp MoveServer.cpp /Fe:LiveMove.exe /link /LTCG ..\build\x64\Release\Common.lib Advapi32.lib
if errorlevel 1 exit /b 1
LiveMove.exe
exit /b %errorlevel%
