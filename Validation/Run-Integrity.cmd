@echo off
setlocal
cd /d "%~dp0.."
where MSBuild.exe >nul 2>&1
if errorlevel 1 (
  echo Run in Developer Command Prompt for VS 2022 with C++ and MFC installed.
  exit /b 2
)
MSBuild.exe FileSync.sln /t:Rebuild /m /p:Configuration=Release /p:Platform=x64
if errorlevel 1 exit /b 1
MSBuild.exe FileSyncManager\FileSyncManager.vcxproj /t:Build /m /p:Configuration=Release /p:Platform=x64 "/p:SolutionDir=%CD%/"
if errorlevel 1 exit /b 1
if not exist "build\x64\Release\Tests.exe" exit /b 2
"build\x64\Release\Tests.exe"
exit /b %ERRORLEVEL%
