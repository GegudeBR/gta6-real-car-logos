@echo off
rem Needs Rust and Visual Studio 2022 (C++ tools).
call "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set RUSTFLAGS=-C target-feature=+crt-static --remap-path-prefix=%USERPROFILE%=u
cd /d "%~dp0"
cargo build --release --locked
