@echo off
rem Called by the publish_windows_<target>.bat entry points: TARGET [test]
setlocal
pushd "%~dp0.." || exit /b 1

rem The Visual Studio component that holds the compiler for each target.
set "TARGET=%~1"
set "COMPONENT="
if "%TARGET%"=="x64" set "COMPONENT=x86.x64"
if "%TARGET%"=="x86" set "COMPONENT=x86.x64"
if "%TARGET%"=="arm64" set "COMPONENT=ARM64"
if "%TARGET%"=="arm" set "COMPONENT=ARM"
if not defined COMPONENT goto usage
if not "%~3"=="" goto usage
if not "%~2"=="" if /i not "%~2"=="test" goto usage

rem A 32-bit prompt on 64-bit Windows has the real CPU in PROCESSOR_ARCHITEW6432.
set "CPU=%PROCESSOR_ARCHITEW6432%"
if not defined CPU set "CPU=%PROCESSOR_ARCHITECTURE%"
set "HOST=x86"
if /i "%CPU%"=="AMD64" set "HOST=x64"
if /i "%CPU%"=="ARM64" set "HOST=arm64"

rem Only a build for this computer's own CPU goes straight into dist\.
set "DIST=dist"
set "BUILD=build"
set "ARCH=%TARGET%"
if not "%TARGET%"=="%HOST%" (
    set "DIST=dist\windows-%TARGET%"
    set "BUILD=build\windows-%TARGET%"
    set "ARCH=%HOST%_%TARGET%"
)

rem A developer prompt that already targets this CPU is used as it is.
if /i "%VSCMD_ARG_TGT_ARCH%"=="%TARGET%" where cl.exe >nul 2>&1 && goto build
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto missing
set "VSROOT="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.%COMPONENT% -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT goto missing
rem Windows SDKs after 10.0.22621 have no 32-bit ARM libraries, so name the
rem newest one that has them. The other targets use the newest SDK.
set "SDK="
if "%TARGET%"=="arm" for /f "delims=" %%v in ('dir /b /ad /on "%ProgramFiles(x86)%\Windows Kits\10\Lib" 2^>nul') do if exist "%ProgramFiles(x86)%\Windows Kits\10\Lib\%%v\um\arm\ws2_32.lib" set "SDK=%%v"
if "%TARGET%"=="arm" if not defined SDK goto missing_sdk
call "%VSROOT%\VC\Auxiliary\Build\vcvarsall.bat" %ARCH% %SDK% || goto missing
where cl.exe >nul 2>&1 || goto missing
if /i not "%VSCMD_ARG_TGT_ARCH%"=="%TARGET%" goto missing

:build
if defined WindowsSdkDir if not exist "%WindowsSdkDir%Lib\%WindowsSDKLibVersion%um\%TARGET%\ws2_32.lib" goto missing_sdk
if not exist %BUILD% mkdir %BUILD% || goto failed
if not exist %DIST% mkdir %DIST% || goto failed
set "FLAGS=/nologo /std:c11 /utf-8 /W4 /O2 /MT /D_CRT_SECURE_NO_WARNINGS /Fo%BUILD%\"
set "LIBS=/link ws2_32.lib /MANIFEST:EMBED /MANIFESTINPUT:utf8.manifest"
set "COMMON=protocol.c transport.c transfer.c crypto.c win32_net.c win32_fs.c win32_password.c win32_random.c"
cl %FLAGS% /Fe%DIST%\assh.exe main_client.c http.c %COMMON% %LIBS% || goto failed
cl %FLAGS% /Fe%DIST%\asshd.exe main_server.c commands.c discovery.c nat.c win32_lan.c win32_exec.c %COMMON% iphlpapi.lib advapi32.lib user32.lib %LIBS% || goto failed
if /i "%~2"=="test" (
    %DIST%\assh.exe --help >nul 2>&1 || goto foreign
    cl %FLAGS% /Fe%BUILD%\crypto_test.exe tests\crypto_test.c crypto.c || goto failed
    %BUILD%\crypto_test.exe || goto failed
    cl %FLAGS% /Fe%BUILD%\nat_test.exe tests\nat_test.c nat.c || goto failed
    %BUILD%\nat_test.exe || goto failed
    set "ASSH_TEST_DIST=%CD%\%DIST%"
    powershell.exe -NoProfile -File tests\smoke.ps1 || goto failed
    powershell.exe -NoProfile -File tests\smoke.ps1 -Encrypt || goto failed
)
echo Published %DIST%\assh.exe and %DIST%\asshd.exe
popd
exit /b 0

:usage
echo Usage: publish_windows_^<x64^|x86^|arm64^|arm^>.bat [test] 1>&2
popd
exit /b 2

:foreign
echo This computer cannot run %TARGET% programs. Publish without test, then test on the target computer. 1>&2
goto failed

:missing_sdk
echo No Windows SDK with %TARGET% libraries found. 1>&2
if "%TARGET%"=="arm" echo 32-bit ARM needs Windows SDK 10.0.22621 or older. 1>&2
goto failed

:missing
if "%TARGET%"=="arm64" echo MSVC for ARM64 not found. Add the C++ ARM64 build tools in the Visual Studio Installer ^(Microsoft.VisualStudio.Component.VC.Tools.ARM64^). 1>&2
if "%TARGET%"=="arm" echo MSVC for 32-bit ARM not found. Add the C++ ARM build tools to Visual Studio 2022 or older ^(Microsoft.VisualStudio.Component.VC.Tools.ARM^). 1>&2
if "%COMPONENT%"=="x86.x64" echo MSVC not found. Install Desktop development with C++ and a Windows SDK. 1>&2
:failed
echo AgentSSH build failed. 1>&2
popd
exit /b 1
