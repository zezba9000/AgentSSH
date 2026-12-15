@echo off
setlocal
pushd "%~dp0" || exit /b 1

where cl.exe >nul 2>&1 && goto build
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto missing
set "VSROOT="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT goto missing
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" || goto failed

:build
if not exist build mkdir build || goto failed
if not exist dist mkdir dist || goto failed
set "FLAGS=/nologo /std:c11 /utf-8 /W4 /O2 /MT /D_CRT_SECURE_NO_WARNINGS /Fobuild\"
set "LIBS=/link ws2_32.lib /MANIFEST:EMBED /MANIFESTINPUT:utf8.manifest"
set "COMMON=protocol.c transport.c transfer.c crypto.c win32_net.c win32_fs.c win32_password.c win32_random.c"
cl %FLAGS% /Fedist\assh.exe main_client.c http.c %COMMON% %LIBS% || goto failed
cl %FLAGS% /Fedist\asshd.exe main_server.c commands.c win32_diagnostics.c %COMMON% %LIBS% || goto failed
if /i "%~1"=="test" (
    cl %FLAGS% /Febuild\crypto_test.exe tests\crypto_test.c crypto.c || goto failed
    build\crypto_test.exe || goto failed
    powershell.exe -NoProfile -File tests\smoke.ps1 || goto failed
    powershell.exe -NoProfile -File tests\smoke.ps1 -Encrypt || goto failed
)
echo Published dist\assh.exe and dist\asshd.exe
popd
exit /b 0

:missing
echo MSVC not found. Install Desktop development with C++ and a Windows SDK. 1>&2
:failed
echo AgentSSH build failed. 1>&2
popd
exit /b 1
