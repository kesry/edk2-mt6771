#!/usr/bin/env bash

set -e

# Initialize variables
CLEAN=false
SETUP=false
TARGET="RELEASE"
VENDOR_PKG=""

usage() {
    echo "Usage: $0 [OPTIONS] <vendor_pkg>"
    echo "Options:"
    echo "  -c, --clean           Clean build environment"
    echo "  -s, --setup           Setup and update environment"
    echo "  -t, --target TARGET   Set build target (default: DEBUG)"
    echo "  -D, --define KEY=VAL  Pass a build define (repeatable), e.g. -D A3_ENABLE_ACPI=TRUE"
    echo "Example:"
    echo "  $0 -s -t RELEASE Vendor/devicePkg"
    exit 1
}

# Build defines collected by -D. Declared before the parse loop: an assignment
# after it would wipe what the loop just collected.
DEFINES=()

# Parse arguments
while [[ $# -gt 0 ]]; do
    case "$1" in
        -c|--clean)
            CLEAN=true
            shift
            ;;
        -s|--setup)
            SETUP=true
            shift
            ;;
        -t|--target)
            if [[ -n "$2" ]]; then
                TARGET="$2"
                shift 2
            else
                echo "Error: --target requires an argument"
                usage
            fi
            ;;
        -D|--define)
            if [[ -n "$2" ]]; then
                DEFINES+=("$2")
                shift 2
            else
                echo "Error: --define requires an argument"
                usage
            fi
            ;;
        -h|--help)
            usage
            ;;
        *)
            if [[ -z "$VENDOR_PKG" ]]; then
                VENDOR_PKG="$1"
                shift
            else
                echo "Error: Unknown argument '$1'"
                usage
            fi
            ;;
    esac
done

if [[ -z "$VENDOR_PKG" ]]; then
    echo "Error: vendor_pkg is required."
    usage
fi


PLATFORM_SCRIPT="Platform/${VENDOR_PKG}/PlatformBuild.py"

# Setup
if [ "$SETUP" = true ]; then
    python3 "$PLATFORM_SCRIPT" --setup -t "$TARGET"
    python3 "$PLATFORM_SCRIPT" --update -t "$TARGET"
    exit 0
fi

# Clean
if [ "$CLEAN" = true ]; then
    python3 "$PLATFORM_SCRIPT" --cleanonly
    find Common/edk2/BaseTools -type f \( -name "*.o" -o -name "*.d" \) -delete
    make -C BootShim clean
    exit 0
fi

# Apply MT6771-specific patches to the pinned EDK2 submodule. The submodule is
# a gitlink we cannot commit to, so patches are applied idempotently at build
# time. Currently: MTK xHCI periodic-endpoint scheduling hint (reserved[0]).
python3 Patches/apply_edk2_mtk_patches.py

# Build BaseTools
make -C Common/edk2/BaseTools

# Main build
# stuart has no -D of its own, so PlatformBuild.py takes --define and turns each
# pair into BLD_*_<name>, which the EDK2 build reads as -D <name>=<value>.
# The ${X[@]+"${X[@]}"} form keeps bash from tripping over an empty array under set -u.
DEF_ARGS=()
for d in ${DEFINES[@]+"${DEFINES[@]}"}; do
    DEF_ARGS+=("--define" "$d")
    echo "define: $d"
done
python3 "$PLATFORM_SCRIPT" "TARGET=$TARGET" ${DEF_ARGS[@]+"${DEF_ARGS[@]}"}
