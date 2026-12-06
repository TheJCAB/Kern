@echo off

rem Runs one build step inside the Visual Studio developer environment, so that a command declared in
rem Kern.build.json needs no environment of its own and the harness never has to reconstruct one.
rem Usage: build-vsdev.bat ^<configure^|build^|test^>
setlocal EnableExtensions

rem This script lives in .Kern\workspace, so the repository root is two levels up and must be derived from the
rem script's own location rather than the caller's working directory.
set "ROOT=%~dp0..\..\"

set "ACTION=%~1"

rem vswhere ships in a fixed place and reports preview channels too when asked with -prerelease, which is what an
rem Insiders installation needs. The parentheses in ProgramFiles(x86) are read outside any parenthesised block on
rem purpose: a bare %ProgramFiles(x86)% inside `for (...)` would end the block early.
set "PF86=%ProgramFiles(x86)%"
set "PF=%ProgramFiles%"

set "VSDIR="
set "VSWHERE=%PF86%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -property installationPath`) do set "VSDIR=%%i"
if defined VSDIR if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" set "VSDIR="
if defined VSDIR goto :found

rem Fall back to the installation layouts themselves, for a machine where vswhere is absent or reports nothing usable.
:scan
for %%r in ("%PF86%" "%PF%") do (
    if exist "%%~r\Microsoft Visual Studio" (
        for /d %%c in ("%%~r\Microsoft Visual Studio\*") do (
            if exist "%%~c\Common7\Tools\VsDevCmd.bat" set "VSDIR=%%~c"
            for /d %%e in ("%%~c\*") do (
                if exist "%%~e\Common7\Tools\VsDevCmd.bat" set "VSDIR=%%~e"
            )
        )
    )
)

:found
if not defined VSDIR (
    echo build-vsdev.bat: no Visual Studio developer environment was found: no VsDevCmd.bat under a Visual Studio installation.>&2
    exit /b 1
)

call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64
if errorlevel 1 (
    echo build-vsdev.bat: calling "%VSDIR%\Common7\Tools\VsDevCmd.bat" failed.>&2
    exit /b 1
)

rem Visual Studio's bundled CMake is not always on the path after VsDevCmd, and the manifest calls bare `cmake`.
set "CMAKEBIN=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
if exist "%CMAKEBIN%" set "PATH=%CMAKEBIN%;%PATH%"

if /i "%ACTION%"=="configure" goto :configure
if /i "%ACTION%"=="build" goto :build
if /i "%ACTION%"=="test" goto :test
echo build-vsdev.bat: usage: build-vsdev.bat ^<configure^|build^|test^>.>&2
exit /b 2

:configure
cmake --preset MSVC-Kern-Test
exit /b %ERRORLEVEL%

:build
cmake --build ./build/Kern-Test
exit /b %ERRORLEVEL%

:test
pushd "%ROOT%build\Kern-Test"
ctest --output-on-failure
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%
