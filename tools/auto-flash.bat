@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0"
if errorlevel 1 exit /b 1
setlocal EnableDelayedExpansion
set "boot=liuqin-macos-boot-v3.img"
set "errorlevel="
set "serial="
for /f "tokens=1,2" %%A in ('fastboot.exe devices ^& if errorlevel 1 echo QUERY_FAILED') do (
    if "%%A"=="QUERY_FAILED" goto :deviceError
    if "%%B"=="fastboot" (
        if defined serial goto :deviceError
        set "serial=%%A"
    )
)
if not defined serial goto :deviceError
echo Fastboot device: !serial!
dir /b /a-d "%boot%" >nul 2>nul
if errorlevel 1 goto :bootError
for %%F in ("%boot%") do if %%~zF EQU 0 goto :bootError

rem Both Codemagic and img2simg.py number parts from 000.
set "count=0"
for /f "delims=" %%F in ('dir /b /a-d /on userdata-root.sparse.*.img 2^>nul') do (
    call :partName
    if /i not "%%F"=="!part!" goto :partError
    if %%~zF EQU 0 goto :partError
    echo   %%F
    set /a count+=1 >nul
)
if !count! EQU 0 goto :partError
echo WARNING: This overwrites userdata and boot_a on !serial! and reboots.
echo Verify all !count! parts and %boot% are for your Xiaomi Pad 6 Pro.
set "answer="
set /p "answer=Type y to continue: "
if /i not "!answer!"=="y" (
    echo Cancelled.
    goto :failed
)

set "total=!count!"
set "count=0"
:flashPart
call :partName
echo Flashing !part!
fastboot.exe -s "!serial!" flash userdata "!part!"
if not "%errorlevel%"=="0" goto :flashError
set /a count+=1 >nul
if !count! LSS !total! goto :flashPart

fastboot.exe -s "!serial!" flash boot_a "%boot%"
if not "%errorlevel%"=="0" goto :flashError
fastboot.exe -s "!serial!" reboot
if not "%errorlevel%"=="0" goto :flashError
exit /b 0

:partName
set "index=00%count%"
set "part=userdata-root.sparse.%index:~-3%.img"
exit /b 0

:deviceError
echo Install fastboot.exe and connect exactly one device in fastboot mode.
goto :failed
:bootError
echo Missing or empty %boot%.
goto :failed
:partError
echo Expected nonempty userdata-root.sparse.000.img, 001.img, etc. without gaps.
goto :failed
:flashError
echo Fastboot failed. Stopping.
:failed
exit /b 1
