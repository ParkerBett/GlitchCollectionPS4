@echo off
setlocal
cd /d "%~dp0"

rem Glitch Collection PS4 build (master; no feature-branch requirement)

set "MSYS_BIN=C:\devkitPro\msys2\usr\bin"
set "OO_PS4_TOOLCHAIN=C:\OpenOrbis\PS4Toolchain"
set "LLD=C:\Clang+LLVM\bin\ld.lld.exe"
set "OO_BIN=%OO_PS4_TOOLCHAIN%\bin"
set "OO_WINDOWS_BIN=%OO_BIN%\windows"

if not exist "%MSYS_BIN%\make.exe" (
    echo ERROR: MSYS2 make.exe was not found:
    echo   %MSYS_BIN%\make.exe
    goto :failed
)

if not exist "%MSYS_BIN%\mkdir.exe" (
    echo ERROR: MSYS2 mkdir.exe was not found:
    echo   %MSYS_BIN%\mkdir.exe
    goto :failed
)

if not exist "%MSYS_BIN%\cp.exe" (
    echo ERROR: MSYS2 cp.exe was not found:
    echo   %MSYS_BIN%\cp.exe
    goto :failed
)

if not exist "%MSYS_BIN%\rm.exe" (
    echo ERROR: MSYS2 rm.exe was not found:
    echo   %MSYS_BIN%\rm.exe
    goto :failed
)

where powershell.exe >nul 2>&1
if errorlevel 1 (
    echo ERROR: powershell.exe was not found in PATH.
    goto :failed
)

if not exist "%OO_PS4_TOOLCHAIN%\link.x" (
    echo ERROR: OpenOrbis link.x was not found:
    echo   %OO_PS4_TOOLCHAIN%\link.x
    goto :failed
)

if not exist "%OO_BIN%\clang.exe" (
    echo ERROR: OpenOrbis clang.exe was not found:
    echo   %OO_BIN%\clang.exe
    goto :failed
)

if not exist "%OO_WINDOWS_BIN%\create-fself.exe" (
    echo ERROR: OpenOrbis create-fself.exe was not found:
    echo   %OO_WINDOWS_BIN%\create-fself.exe
    goto :failed
)

if not exist "%OO_WINDOWS_BIN%\create-gp4.exe" (
    echo ERROR: OpenOrbis create-gp4.exe was not found:
    echo   %OO_WINDOWS_BIN%\create-gp4.exe
    goto :failed
)

if not exist "%OO_WINDOWS_BIN%\PkgTool.Core.exe" (
    echo ERROR: OpenOrbis PkgTool.Core.exe was not found:
    echo   %OO_WINDOWS_BIN%\PkgTool.Core.exe
    goto :failed
)

if not exist "%LLD%" (
    echo ERROR: Clang+LLVM ld.lld.exe was not found:
    echo   %LLD%
    goto :failed
)

if not exist "sce_sys\param.sfo" (
    echo ERROR: sce_sys\param.sfo is missing.
    goto :failed
)

set "OO_PS4_TOOLCHAIN=%OO_PS4_TOOLCHAIN%"
set "PATH=%MSYS_BIN%;%OO_BIN%;%OO_WINDOWS_BIN%;%PATH%"

echo.
echo ==========================================
echo   Glitch Collection PS4 - Build
echo ==========================================
echo.
echo Project:   %CD%
echo Toolchain: %OO_PS4_TOOLCHAIN%
echo Linker:    %LLD%
echo.

echo Cleaning previous build...
"%MSYS_BIN%\make.exe" clean
if errorlevel 1 goto :failed

echo.
echo Building EBOOT and PKG...
"%MSYS_BIN%\make.exe" pkg
if errorlevel 1 goto :failed

echo.
echo ==========================================
echo   BUILD COMPLETED
echo ==========================================
echo.
echo Package output: %CD%\bin
echo Intermediate files kept in: %CD%\build
echo.
pause
exit /b 0

:failed
echo.
echo BUILD FAILED. Any remaining build files have been kept for troubleshooting.
pause
exit /b 1
