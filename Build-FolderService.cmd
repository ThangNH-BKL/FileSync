@echo off
cd /d "%~dp0"
MSBuild.exe FileClient.sln /t:FileClient /m /p:Configuration=Release /p:Platform=x64 /p:FileSyncFolderService=true
exit /b %ERRORLEVEL%
