#!/bin/sh
# Preserve the original shell entry point and forward the runner's status.
exec python3 -I -B "$(dirname "$0")/headless.py" "$@"
