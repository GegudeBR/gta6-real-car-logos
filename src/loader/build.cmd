@echo off
rem Needs Visual Studio 2022 (C++ tools).
call "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "%~dp0"
cl /nologo /O2 /W3 /LD /MT carswap.c /Fe:carswap.dll /link user32.lib
