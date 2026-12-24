@echo off
setlocal
pushd "%~dp0"
python peak.py dev %*
if errorlevel 1 pause
popd
