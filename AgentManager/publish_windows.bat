@echo off
setlocal
pushd "%~dp0.." || exit /b 1
set "CPU=%PROCESSOR_ARCHITEW6432%"
if not defined CPU set "CPU=%PROCESSOR_ARCHITECTURE%"
set "TARGET=x86"
if /i "%CPU%"=="AMD64" set "TARGET=x64"
if /i "%CPU%"=="ARM64" set "TARGET=arm64"
call publish_windows_%TARGET%.bat || exit /b 1
set "OUT=dist\AgentManager"
dotnet publish AgentManager\AgentManager\AgentManager.csproj -c Release --self-contained false -o "%OUT%" || exit /b 1
copy /y dist\assh.exe "%OUT%\assh.exe" >nul || exit /b 1
echo Published %OUT%\AgentManager.exe
popd
