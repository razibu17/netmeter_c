@echo off
rem ==========================================================================
rem Builds netmeter.exe with the Microsoft C compiler from Visual Studio.
rem
rem Usage:   build.bat              normal build
rem          build.bat /DFORCE_HOVER  test build that always shows the list
rem
rem Any arguments are passed on to the compiler (that is what %* does below).
rem ==========================================================================

rem setlocal: variables set by this script disappear when it ends.
setlocal

rem --- 1. Find Visual Studio ------------------------------------------------
rem The compiler (cl.exe) is not on the PATH by default. vswhere.exe, installed
rem with every Visual Studio, tells us where Visual Studio is.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo Visual Studio Installer not found.
    exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio with the "Desktop development with C++" tools not found.
    exit /b 1
)

rem vcvars64.bat sets PATH, INCLUDE and LIB so cl.exe, rc.exe and the Windows
rem headers and libraries are found, for 64-bit programs.
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1

rem Work in the folder this script is in (%~dp0), wherever it was run from.
cd /d "%~dp0"

rem --- 2. Compile the resources (icon and manifest) ---------------------------
rc /nologo netmeter.rc || exit /b 1

rem --- 3. Compile and link ----------------------------------------------------
rem   /O1                optimise for small size
rem   /W4                show nearly all warnings
rem   /MT                put the C runtime inside the .exe (no extra DLLs needed)
rem   /std:c17           the 2017 C standard
rem   /utf-8             the source file is UTF-8 (it contains "×")
rem   /Fe:               name of the output program
rem   /link ...          options for the linker:
rem     /SUBSYSTEM:WINDOWS  a GUI program: no console window
rem     /MANIFEST:NO        our manifest comes from netmeter.rc instead
rem     *.lib               the Windows libraries we call
cl /nologo /O1 /W4 /MT /std:c17 /utf-8 %* netmeter.c netmeter.res /Fe:netmeter.exe ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:NO user32.lib gdi32.lib iphlpapi.lib dwmapi.lib || exit /b 1

echo.
echo Built netmeter.exe
