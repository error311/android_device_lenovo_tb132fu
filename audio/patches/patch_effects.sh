#!/bin/sh
# Usage: patch_effects.sh <in.xml> <out.xml>
# Adds the stock Dolby DAP before the Dolby music volume listener in the active postprocess block.
# Already applied (an earlier version of this module is mounted): keep the file as is.
if grep -q '<apply effect="dap"/>' "$1"; then cp "$1" "$2"; exit 0; fi
awk '
  /<apply effect="dlb_music_listener"\/>/ { line = $0; sub(/<apply.*/, "", line); print line "<apply effect=\"dap\"/>"; done++ }
  { print }
  END { exit done == 1 ? 0 : 1 }
' "$1" > "$2"
