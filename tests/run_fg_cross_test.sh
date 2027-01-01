#!/bin/sh
# SPDX-License-Identifier: MIT
# Exercise fg-cross-lab's pull and push transports on one device and compare
# the generated frames byte-for-byte. Skips when no Vulkan device is present.
set -eu
build_dir="$1"
shift
tool="$1"
shift
tmp="${TMPDIR:-/tmp}/openfg-cross-test-$$"
mkdir -p "$tmp"
trap 'rm -rf "$tmp"' EXIT INT TERM

run_tool() {
    out="$1"
    transport="$2"
    multiplier="$3"
    "$tool" --local-gpu auto --gen-gpu auto --force-cross \
        --width 160 --height 90 --frames 4 --warmup 2 \
        --format rgba8 --generator blend --multiplier "$multiplier" \
        --transport "$transport" --out "$out" >"$tmp/$transport.log" 2>&1
}

for multiplier in 2 4; do
    for transport in push pull; do
        if ! run_tool "$tmp/$transport-$multiplier.rgba" "$transport" "$multiplier"; then
            if grep -q "No Vulkan device" "$tmp/$transport.log"; then
                echo "skip: no Vulkan device"
                exit 77
            fi
            cat "$tmp/$transport.log" >&2
            exit 1
        fi
    done
    if ! cmp -s "$tmp/push-$multiplier.rgba" "$tmp/pull-$multiplier.rgba"; then
        echo "push and pull outputs differ (multiplier $multiplier)" >&2
        exit 1
    fi
done
exit 0
