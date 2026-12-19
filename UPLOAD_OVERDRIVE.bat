@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"
title OVERDRIVE - HOOP BLITZ - one-click uploader

rem ---- make sure package-manager installs of arduino-cli are on PATH ----
set "PATH=%PATH%;%LOCALAPPDATA%\Microsoft\WinGet\Links;%ProgramFiles%\Arduino CLI;%ProgramData%\chocolatey\bin;%USERPROFILE%\scoop\shims;%LOCALAPPDATA%\Programs\arduino-cli"

set "PORT_A=COM4"
set "PORT_B=COM3"
set "FQBN=esp32:esp32:esp32"

echo ==============================================================
echo   OVERDRIVE : HOOP BLITZ
echo   38-pin Node A = COM4    30-pin Node B = COM3
echo ==============================================================
echo.

rem =====================================================================
rem 1) arduino-cli present?
rem =====================================================================
where arduino-cli >nul 2>nul
if errorlevel 1 goto INSTALL_CLI
goto CLI_OK

:INSTALL_CLI
echo [1/6] arduino-cli NOT found - attempting automatic install...
echo.
echo Trying winget...
winget install --id ArduinoSA.CLI -e --accept-source-agreements --accept-package-agreements
where arduino-cli >nul 2>nul
if not errorlevel 1 goto CLI_OK
echo Trying chocolatey...
choco install arduino-cli -y
where arduino-cli >nul 2>nul
if not errorlevel 1 goto CLI_OK
echo.
echo ==============================================================
echo  AUTOMATIC INSTALL FAILED - please install manually, then re-run:
echo   - Easiest: open PowerShell and run:
echo       winget install ArduinoSA.CLI
echo   - Or download from:
echo       https://arduino.github.io/arduino-cli/latest/installation/
echo   - Or: choco install arduino-cli      /    scoop install arduino-cli
echo ==============================================================
pause
exit /b 1

:CLI_OK
echo [1/6] arduino-cli found:
arduino-cli version
echo.

rem =====================================================================
rem 2) Espressif ESP32 core + libraries
rem =====================================================================
echo [2/6] Configuring ESP32 board support...
arduino-cli config init >nul 2>nul
arduino-cli config get board_manager.additional_urls 2>nul | findstr /i "espressif" >nul
if errorlevel 1 arduino-cli config add board_manager.additional_urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core update-index
arduino-cli core list | findstr /i "esp32:esp32" >nul
if errorlevel 1 arduino-cli core install esp32:esp32
arduino-cli core list | findstr /i "esp32:esp32" >nul
if errorlevel 1 goto CORE_FAIL

echo [3/6] Checking libraries for Node A TFT...
arduino-cli lib list | findstr /i "Adafruit ILI9341" >nul
if errorlevel 1 arduino-cli lib install "Adafruit ILI9341"
arduino-cli lib list | findstr /i "Adafruit GFX" >nul
if errorlevel 1 arduino-cli lib install "Adafruit GFX Library"
arduino-cli lib list | findstr /i "Adafruit ST7735" >nul
if errorlevel 1 arduino-cli lib install "Adafruit ST7735 and ST7789 Library"
echo       Libraries OK.
echo.

rem =====================================================================
rem 3) git pull (graceful if offline / not a repo)
rem =====================================================================
echo [4/6] Checking for newer code on GitHub...
if not exist "%~dp0.git" goto NO_GIT
git -C "%~dp0" pull --ff-only
if errorlevel 1 echo [GIT] pull failed - continuing with the local files already here.
goto AFTER_GIT
:NO_GIT
echo       Not a git checkout - using local files.
:AFTER_GIT
echo.

rem =====================================================================
rem 4) Sync shared config into both sketch folders
rem =====================================================================
:SYNC
echo [5/6] Syncing config.h + shared_protocol.h into sketch folders...
copy /Y "%~dp0config.h"          "%~dp0control_node_38pin\config.h"          >nul
copy /Y "%~dp0shared_protocol.h" "%~dp0control_node_38pin\shared_protocol.h" >nul
copy /Y "%~dp0config.h"          "%~dp0hoop_node_lidar\config.h"          >nul
copy /Y "%~dp0shared_protocol.h" "%~dp0hoop_node_lidar\shared_protocol.h" >nul
echo       Synced. Remember: edit the ROOT config.h only.
echo.

echo [6/6] Ready.
echo.

rem =====================================================================
rem MENU
rem =====================================================================
:MENU
echo ==============================================================
echo   OVERDRIVE : HOOP BLITZ  -  MAIN MENU
echo ==============================================================
echo   [1] Upload NODE A - 38-pin Control + TFT + Wi-Fi   [default COM4]
echo   [2] Upload NODE B - 30-pin Hoop LiDAR + 7-Segment  [default COM3]
echo   [3] Check connected ports
echo   [4] Open Serial Monitor at 115200
echo   [5] Start local server_dashboard web server
echo   [0] Exit
echo ==============================================================
echo   NOTE: close the Arduino IDE Serial Monitor / any open COM
echo         port before uploading - a locked port fails the flash.
echo ==============================================================
set "CHOICE="
set /p "CHOICE=Select [0-5]: "
if "%CHOICE%"=="1" goto UP_A
if "%CHOICE%"=="2" goto UP_B
if "%CHOICE%"=="3" goto PORTS
if "%CHOICE%"=="4" goto MON
if "%CHOICE%"=="5" goto SERVER
if "%CHOICE%"=="0" goto BYE
echo.
echo [?] Unknown option.
goto MENU

rem ---------------------------------------------------------------- Node A
:UP_A
echo.
echo ---- NODE A: 38-pin Control + TFT + Wi-Fi ----
set "P="
set /p "P=Enter port for Node A [%PORT_A%] - press ENTER for default: "
if not "%P%"=="" set "PORT_A=%P%"
echo Using port %PORT_A%
echo Close any Serial Monitor now...
call :SYNC
echo Compiling control_node_38pin ...
arduino-cli compile --fqbn %FQBN% "%~dp0control_node_38pin"
if errorlevel 1 goto FAIL
echo Uploading to %PORT_A% ...
arduino-cli upload --fqbn %FQBN% -p %PORT_A% "%~dp0control_node_38pin"
if errorlevel 1 goto FAIL
echo.
echo ==============================================================
echo   SUCCESS: NODE A uploaded to %PORT_A%
echo   Open Serial Monitor [4] at 115200 to copy the MAC address
echo   into config.h MAC_CONTROL_NODE.
echo ==============================================================
pause
goto MENU

rem ---------------------------------------------------------------- Node B
:UP_B
echo.
echo ---- NODE B: 30-pin Hoop LiDAR + 7-Segment ----
set "P="
set /p "P=Enter port for Node B [%PORT_B%] - press ENTER for default: "
if not "%P%"=="" set "PORT_B=%P%"
echo Using port %PORT_B%
echo Close any Serial Monitor now...
call :SYNC
echo Compiling hoop_node_lidar ...
arduino-cli compile --fqbn %FQBN% "%~dp0hoop_node_lidar"
if errorlevel 1 goto FAIL
echo Uploading to %PORT_B% ...
arduino-cli upload --fqbn %FQBN% -p %PORT_B% "%~dp0hoop_node_lidar"
if errorlevel 1 goto FAIL
echo.
echo ==============================================================
echo   SUCCESS: NODE B uploaded to %PORT_B%
echo   Open Serial Monitor [4] at 115200 to copy the MAC address
echo   into config.h MAC_HOOP_NODE.
echo ==============================================================
pause
goto MENU

rem ---------------------------------------------------------------- ports
:PORTS
echo.
echo ---- Connected boards ----
arduino-cli board list
echo.
echo Reminder: close the Arduino IDE Serial Monitor / any terminal
echo that holds a COM port before uploading. Press ENTER to continue.
pause
goto MENU

rem ---------------------------------------------------------------- monitor
:MON
echo.
set "M="
set /p "M=Which port to watch - 4=COM4 Node A, 3=COM3 Node B, or type COMx: "
if "%M%"=="4" set "M=COM4"
if "%M%"=="3" set "M=COM3"
if "%M%"=="" set "M=%PORT_A%"
echo Opening %M% at 115200 baud... (Ctrl+C to leave the monitor)
arduino-cli monitor -p %M% -c baudrate=115200
goto MENU

rem ---------------------------------------------------------------- server
:SERVER
echo.
where node >nul 2>nul
if errorlevel 1 goto NO_NODE
cd /d "%~dp0server_dashboard"
if not exist node_modules npm install --no-audit --no-fund
start "OVERDRIVE Server" cmd /k "node server.js"
echo.
echo ==============================================================
echo   SUCCESS: server starting in its own window.
echo   Dashboard:  http://localhost:8080/
echo   In config.h set SERVER_URL to this PC's LAN IP, e.g.
echo     http://192.168.1.50:8080/api/event
echo   Allow Node.js through the Windows firewall on private networks.
echo ==============================================================
cd /d "%~dp0"
timeout /t 2 >nul
start "" http://localhost:8080/
pause
goto MENU

:NO_NODE
echo ==============================================================
echo   Node.js is required for server_dashboard.
echo   Install it, then re-run this option:
echo     winget install OpenJS.NodeJS.LTS
echo   - or download the LTS installer from https://nodejs.org
echo ==============================================================
pause
goto MENU

rem ---------------------------------------------------------------- errors
:FAIL
echo.
echo ==============================================================
echo   FAILED - read the error output above.
echo   Hints:
echo     - is the board on the expected COM port? try menu [3]
echo     - close Serial Monitor / Arduino IDE first (port lock)
echo     - try a different USB cable / port
echo     - compile error about onDataSent? set HB_ESPNOW_SEND_CB_V2
echo       (or _V1) in config.h - see PINOUTS_AND_TROUBLESHOOTING.md
echo ==============================================================
pause
goto MENU

:CORE_FAIL
echo.
echo ==============================================================
echo   FAILED to install the ESP32 core (esp32:esp32).
echo   Check your internet connection and re-run this script.
echo ==============================================================
pause
exit /b 1

:BYE
echo Bye - OVERDRIVE out.
endlocal
exit /b 0
