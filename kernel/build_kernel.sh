#!/bin/bash
# Get the Ubuntu kernel source, add get_cpu_time, and build the packages.
# This script does not install anything. Do not run it as root.
# Usage: kernel/build_kernel.sh [build folder]

set -e -o pipefail

PATCH=$(realpath "$(dirname "$0")/get_cpu_time.patch")
BUILD_DIR=${1:-$HOME/kernel-build}
ARCHIVE=/usr/src/linux-source-7.0.0.tar.bz2
SOURCE=$BUILD_DIR/linux-source-7.0.0
LOG=$BUILD_DIR/build.log

if [ "$(id -u)" -eq 0 ]; then
	echo "Do not build as root."
	exit 1
fi

# --- 1. Source and patch ----------------------------------------------
mkdir -p "$BUILD_DIR"
if [ ! -d "$SOURCE" ]; then
	echo "Extracting the kernel source..."
	tar xf "$ARCHIVE" -C "$BUILD_DIR"
fi
cd "$SOURCE"
if ! grep -q get_cpu_time kernel/sys.c; then
	patch -p1 < "$PATCH"
fi

# --- 2. Configuration -------------------------------------------------
# Start from the Ubuntu config. The two key files are not in the source
# package, so remove them. No debug information: faster and smaller.
if [ ! -f .config ]; then
	cp "/boot/config-$(uname -r)" .config
	./scripts/config --set-str SYSTEM_TRUSTED_KEYS "" \
		--set-str SYSTEM_REVOCATION_KEYS "" \
		--set-str LOCALVERSION "-rr" \
		-d DEBUG_INFO_DWARF5 -e DEBUG_INFO_NONE
	make olddefconfig

	# Build only the modules that this VM uses now, plus some groups.
	# "yes" ends with an error when make stops reading. That is normal.
	lsmod > "$BUILD_DIR/lsmod.txt"
	(yes "" 2> /dev/null || true) | make LSMOD="$BUILD_DIR/lsmod.txt" \
		LMC_KEEP="drivers/usb:drivers/gpu:drivers/net:drivers/virtio:fs:net" \
		localmodconfig > "$BUILD_DIR/config.log" 2>&1
fi

version=$(make -s kernelrelease)
echo "Kernel version: $version"
case $version in
*-rr) ;;
*) echo "The version must end in -rr."; exit 1 ;;
esac

# --- 3. Build ---------------------------------------------------------
# First only our file, because an error there shows up fast.
make kernel/sys.o

echo "Building the packages. This takes a long time. Log: $LOG"
if ! make -j"$(nproc)" bindeb-pkg > "$LOG" 2>&1; then
	tail -n 30 "$LOG"
	echo "The build FAILED."
	exit 1
fi
echo "Done. The packages:"
ls -lh "$BUILD_DIR"/*.deb
