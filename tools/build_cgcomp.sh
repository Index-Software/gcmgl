#!/bin/bash
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

LOG_DIR="$ROOT_DIR/build/logs"
mkdir -p "$LOG_DIR"
exec > >(tee "$LOG_DIR/build_cgcomp.log") 2>&1

PSL1GHT_COMMIT="dd4e8c9be744e3273d665c393fa6d97a87402e2e"

PATCH_DIR="$ROOT_DIR/tools/patches/cgcomp"
OUT_DIR="$ROOT_DIR/tools/cgcomp"

for tool in git make g++; do
	if ! command -v "$tool" >/dev/null 2>&1; then
		echo "[ERROR] $tool not found"

		exit 1
	fi
done

# cgcomp loads the NVIDIA Cg runtime with dlopen at run time
if ! ldconfig -p 2>/dev/null | grep -q "libCg.so"; then
	echo "[WARNING] libCg.so not found, cgcomp will need the NVIDIA Cg Toolkit to run"
fi

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
JOBS="$(nproc 2>/dev/null || echo 4)"

echo "Fetching PSL1GHT $PSL1GHT_COMMIT..."
git init -q "$WORK_DIR/psl1ght"
git -C "$WORK_DIR/psl1ght" fetch -q --depth 1 https://github.com/ps3dev/PSL1GHT.git "$PSL1GHT_COMMIT"
git -C "$WORK_DIR/psl1ght" checkout -q FETCH_HEAD

echo "Applying cgcomp patches..."
for patch_file in "$PATCH_DIR"/*.patch; do
	git -C "$WORK_DIR/psl1ght" apply "$patch_file"
	echo "Applied $(basename "$patch_file")"
done

echo "Building cgcomp..."
make -C "$WORK_DIR/psl1ght/tools/cgcomp" -j"$JOBS" >/dev/null

mkdir -p "$OUT_DIR"
cp "$WORK_DIR/psl1ght/tools/cgcomp/cgcomp" "$OUT_DIR/cgcomp"

echo "Installed $OUT_DIR/cgcomp"