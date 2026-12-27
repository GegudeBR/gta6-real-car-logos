@echo off
rem Needs Visual Studio (C++ tools). If it is not found, set VCVARS to the path of vcvars64.bat.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not defined VCVARS for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul 2>&1
cd /d "%~dp0"
cl /nologo /O2 /W3 /LD /MT carswap.c /Fe:carswap.dll /link user32.lib
