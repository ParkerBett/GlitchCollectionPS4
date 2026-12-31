@echo off
setlocal
cd /d "%~dp0"

set "MSYS_BIN=C:\devkitPro\msys2\usr\bin"
set "OO_PS4_TOOLCHAIN=C:\OpenOrbis\PS4Toolchain"

if not exist "%MSYS_BIN%\make.exe" (
    echo ERROR: MSYS2 make.exe was not found at:
    echo %MSYS_BIN%\make.exe
    pause
    exit /b 1
)

if not exist "%MSYS_BIN%\mkdir.exe" (
    echo ERROR: MSYS2 mkdir.exe was not found at:
    echo %MSYS_BIN%\mkdir.exe
    pause
    exit /b 1
)

if not exist "%OO_PS4_TOOLCHAIN%\link.x" (
    echo ERROR: OpenOrbis toolchain was not found at:
    echo %OO_PS4_TOOLCHAIN%
    pause
    exit /b 1
)

set "PATH=%MSYS_BIN%;%PATH%"

echo.
echo Cleaning previous build...
"%MSYS_BIN%\make.exe" clean
if errorlevel 1 goto :failed

echo.
echo Building Glitch Collection package...
"%MSYS_BIN%\make.exe" pkg
if errorlevel 1 goto :failed

echo.
echo Build succeeded. Removing temporary build folder...
if exist "build" rmdir /s /q "build"
if exist "build" (
    echo WARNING: Could not remove the build folder.
) else (
    echo Temporary build folder removed.
)

echo.
echo Package output is in the bin folder.
echo The bin folder has been kept.
pause
exit /b 0

:failed
echo.
echo BUILD FAILED. The build folder has been kept for troubleshooting.
pause
exit /b 1
