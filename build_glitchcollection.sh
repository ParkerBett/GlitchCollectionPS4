#!/usr/bin/env bash
set -Eeuo pipefail

# Run this script from the repository root, or place it in the repository root.
cd "$(dirname "${BASH_SOURCE[0]}")"

export OO_PS4_TOOLCHAIN="${OO_PS4_TOOLCHAIN:-/c/OpenOrbis/PS4Toolchain}"

if ! command -v make >/dev/null 2>&1; then
    echo "ERROR: make was not found. Install it in MSYS2 with: pacman -S make"
    exit 1
fi

if ! command -v mkdir >/dev/null 2>&1; then
    echo "ERROR: mkdir was not found. Check your MSYS2 installation and PATH."
    exit 1
fi

if [[ ! -f "$OO_PS4_TOOLCHAIN/link.x" ]]; then
    echo "ERROR: OpenOrbis toolchain not found at: $OO_PS4_TOOLCHAIN"
    echo "Set OO_PS4_TOOLCHAIN to your actual toolchain directory and try again."
    exit 1
fi

echo
echo "Cleaning previous build..."
make clean

echo
echo "Building Glitch Collection package..."
make pkg

echo
echo "Build succeeded. Removing temporary build folder..."
rm -rf -- build

echo "Temporary build folder removed."
echo "Package output is in the bin folder. The bin folder has been kept."
