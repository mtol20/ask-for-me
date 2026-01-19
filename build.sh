#!/bin/bash
# Build script for C++ GTK3 application

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUTPUT_FILE="$SCRIPT_DIR/create-usb-autoinstall"
SOURCE_FILE="$SCRIPT_DIR/create-usb-autoinstall.cpp"

echo "╔════════════════════════════════════════════════════════╗"
echo "║   Building C++ GTK3 USB Autoinstall Creator           ║"
echo "╚════════════════════════════════════════════════════════╝"
echo

# Check for required tools
if ! command -v g++ &> /dev/null; then
    echo "Error: g++ compiler not found"
    echo "Install with: sudo apt-get install -y build-essential"
    exit 1
fi

if ! pkg-config --exists gtkmm-3.0 2>/dev/null; then
    echo "Error: GTK3 C++ development files not found"
    echo "Installing..."
    sudo apt-get update
    sudo apt-get install -y libgtkmm-3.0-dev pkg-config
fi

# Compile
echo "Compiling C++ application..."
g++ -std=c++17 -O0 -g -o "$OUTPUT_FILE" "$SOURCE_FILE" \
    `pkg-config --cflags --libs gtkmm-3.0` -lstdc++fs

if [ $? -eq 0 ]; then
    chmod +x "$OUTPUT_FILE"
    echo
    echo "✓ Build successful!"
    echo "Executable: $OUTPUT_FILE"
    echo
    echo "To run:"
    echo "  $OUTPUT_FILE"
    echo
    echo "To install system-wide:"
    echo "  sudo cp $OUTPUT_FILE /usr/local/bin/"
else
    echo
    echo "✗ Build failed"
    exit 1
fi
