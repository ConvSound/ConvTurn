#!/bin/sh
# Compatibility entry point for existing build scripts.
exec cmake -P "$(dirname "$0")/fetch-sdk.cmake" "$@"
