@echo off
setlocal DisableDelayedExpansion
pushd "%~dp0" || exit /b 1
py -3 -I -B -X utf8 scripts\memory-stress.py --menu %*
set "rc=%errorlevel%"
if not "%rc%"=="0" echo FAILED: %rc%
popd
pause
exit /b %rc%
