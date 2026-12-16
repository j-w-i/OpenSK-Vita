#!/bin/sh
# Kept for existing commands and notes: the conversion is scripts/convert_all.py (macOS, Windows, Linux). Same options.
exec python3 "$(cd "$(dirname "$0")" && pwd)/convert_all.py" "$@"
