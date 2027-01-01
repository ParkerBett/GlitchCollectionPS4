#!/usr/bin/env bash
set -Eeuo pipefail

# Glitch Collection PS4 build. Run from MSYS2 on Windows.
cd "$(dirname "${BASH_SOURCE[0]}")"

export OO_PS4_TOOLCHAIN="${OO_PS4_TOOLCHAIN:-/c/OpenOrbis/PS4Toolchain}"
LLD="/c/Clang+LLVM/bin/ld.lld.exe"
OO_BIN="$OO_PS4_TOOLCHAIN/bin"
OO_WINDOWS_BIN="$OO_BIN/windows"

fail() {
    echo "ERROR: $*" >&2
    exit 1
}

command -v make >/dev/null 2>&1 || fail "make was not found. Install it in MSYS2 with: pacman -S make"
command -v cp >/dev/null 2>&1 || fail "cp was not found in MSYS2."
command -v rm >/dev/null 2>&1 || fail "rm was not found in MSYS2."
command -v powershell.exe >/dev/null 2>&1 || fail "powershell.exe was not found. Run this script from MSYS2 on Windows."

[[ -f "$OO_PS4_TOOLCHAIN/link.x" ]] || fail "OpenOrbis link.x was not found at $OO_PS4_TOOLCHAIN/link.x"
[[ -f "$OO_BIN/clang.exe" ]] || fail "OpenOrbis clang.exe was not found at $OO_BIN/clang.exe"
[[ -f "$OO_WINDOWS_BIN/create-fself.exe" ]] || fail "OpenOrbis create-fself.exe was not found."
[[ -f "$OO_WINDOWS_BIN/create-gp4.exe" ]] || fail "OpenOrbis create-gp4.exe was not found."
[[ -f "$OO_WINDOWS_BIN/PkgTool.Core.exe" ]] || fail "OpenOrbis PkgTool.Core.exe was not found."
[[ -f "$LLD" ]] || fail "Clang+LLVM ld.lld.exe was not found at $LLD"
[[ -f "sce_sys/param.sfo" ]] || fail "sce_sys/param.sfo is missing."

export PATH="/c/devkitPro/msys2/usr/bin:$OO_BIN:$OO_WINDOWS_BIN:$PATH"

echo
echo "=========================================="
echo "  Glitch Collection PS4 - Build"
echo "=========================================="
echo
echo "Project:   $PWD"
echo "Toolchain: $OO_PS4_TOOLCHAIN"
echo "Linker:    $LLD"
echo

echo "Cleaning previous build..."
make clean

echo
echo "Building EBOOT and PKG..."
make pkg

echo
echo "=========================================="
echo "  BUILD COMPLETED"
echo "=========================================="
echo
echo "Package output: $PWD/bin"
echo "Intermediate files kept in: $PWD/build"
