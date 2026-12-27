#!/bin/sh
# Fetch only the four submodules required to build the plug-in and test hosts.
set -eu
if [ "$#" -ne 1 ]; then
    echo "Usage: sh plugins/vst3/fetch-sdk.sh path/to/new/checkout" >&2
    exit 2
fi

dst=$1
tag=v3.8.1_build_84
revision=3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96
if [ -e "$dst" ] || [ -L "$dst" ]; then
    echo "Use a new destination or point CT_SDK at your existing SDK checkout." >&2
    exit 1
fi
git clone --branch "$tag" --depth 1 -- https://github.com/steinbergmedia/vst3sdk.git "$dst"
if [ "$(git -C "$dst" rev-parse HEAD)" != "$revision" ]; then
    echo "Unexpected SDK revision. Stopping before submodule checkout." >&2
    exit 1
fi
git -C "$dst" submodule update --init --depth 1 -- base cmake pluginterfaces public.sdk
