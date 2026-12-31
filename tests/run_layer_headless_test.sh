#!/bin/sh
# SPDX-License-Identifier: MIT
# Run the headless layer test with the build-tree test manifest visible to the
# Vulkan loader. The loader reads its layer path environment before main(), so
# this has to happen in a wrapper. When VK_LAYER_PATH is already set (for
# example to a local validation-layer manifest), prepend to it because the
# loader ignores VK_ADD_LAYER_PATH in that case; otherwise use
# VK_ADD_LAYER_PATH so the system layer directories remain visible.
set -eu
build_dir="$1"
shift
exe="$1"
shift
if [ -n "${VK_LAYER_PATH:-}" ]; then
    VK_LAYER_PATH="$build_dir:$VK_LAYER_PATH"
    export VK_LAYER_PATH
else
    VK_ADD_LAYER_PATH="$build_dir${VK_ADD_LAYER_PATH:+:$VK_ADD_LAYER_PATH}"
    export VK_ADD_LAYER_PATH
fi
exec "$exe" "$@"
