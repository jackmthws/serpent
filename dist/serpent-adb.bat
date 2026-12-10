@echo off
setlocal enabledelayedexpansion

set "ACTION=unlock"
if not "%~1"=="" (
    if /i "%~1"=="-h" goto :usage
    if /i "%~1"=="--help" goto :usage
    if /i "%~1"=="unlock" (
        set "ACTION=unlock"
    ) else if /i "%~1"=="lock" (
        set "ACTION=lock"
    ) else (
        echo Unknown argument: %~1
        goto :usage_err
    )
)
if not "%~2"=="" (
    echo Too many arguments.
    goto :usage_err
)

set "PAYLOAD=%~dp0serpent.sh"
set "REMOTE=/data/local/tmp/serpent.sh"

if not exist "%PAYLOAD%" (
    echo Error: serpent.sh not found next to this script.
    goto :fail
)

where adb >nul 2>&1
if errorlevel 1 (
    echo Error: adb not found in PATH. Install Android Platform Tools first.
    goto :fail
)

for /f "delims=" %%S in ('adb get-state 2^>nul') do set "STATE=%%S"
if /i not "!STATE!"=="device" (
    echo Error: no Android device ready over ADB.
    echo Enable USB Debugging, connect the tablet, and authorize this computer.
    goto :fail
)

adb shell "su -c id" 2>nul | findstr /c:"uid=0" >nul
if errorlevel 1 (
    echo Error: root access via 'su' failed. Ensure the device is rooted and grant root to ADB shell.
    goto :fail
)

echo Pushing serpent.sh to device...
adb push "%PAYLOAD%" "%REMOTE%" >nul
if errorlevel 1 (
    echo Error: failed to push serpent.sh to device.
    goto :fail
)

set "ENV_PREFIX="
if defined SERPENT_FORCE set "ENV_PREFIX=!ENV_PREFIX!SERPENT_FORCE=%SERPENT_FORCE% "
if defined SERPENT_MIN_BATTERY set "ENV_PREFIX=!ENV_PREFIX!SERPENT_MIN_BATTERY=%SERPENT_MIN_BATTERY% "
if defined LOG_LEVEL set "ENV_PREFIX=!ENV_PREFIX!LOG_LEVEL=%LOG_LEVEL% "

echo Running serpent (!ACTION!) on device...
adb shell "su -c '!ENV_PREFIX!sh %REMOTE% !ACTION!'"
set "RC=%ERRORLEVEL%"
adb shell "rm -f %REMOTE%" >nul 2>&1

if not "%RC%"=="0" (
    echo Serpent exited with error code %RC%.
    goto :fail
)

echo %CMDCMDLINE% | find /i "/c" >nul && pause
exit /b 0

:usage
echo Usage: %~nx0 [unlock^|lock]
echo.
echo Pushes serpent.sh to a rooted Android device over ADB and runs stage 1.
echo   unlock    Unlock the bootloader (default)
echo   lock      Re-lock the bootloader (requires stock partitions)
echo %CMDCMDLINE% | find /i "/c" >nul && pause
exit /b 0

:usage_err
echo Usage: %~nx0 [unlock^|lock]
:fail
echo %CMDCMDLINE% | find /i "/c" >nul && pause
exit /b 1
