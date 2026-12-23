@echo off
rem Double-click to pick a game from a list, or: install.bat "Expedition 33"  /  install.bat "D:\Games\Some Game"
rem Put nvngx_latewarp.dll (version 310.7, see README.md) next to this file, or set FW_LATEWARP_DIR.
title FrameWarp installer
set "LW_ARGS="
if not defined FW_LATEWARP_DIR if exist "%~dp0nvngx_latewarp.dll" set "LW_ARGS=-Latewarp "%~dp0nvngx_latewarp.dll""
if "%~1"=="" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %LW_ARGS%
) else if exist "%~1\" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -GameDir "%~1" %LW_ARGS%
) else (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -Game "%~1" %LW_ARGS%
)
pause
