#!/bin/sh
# Usage: patch_device.sh <in.xml> <out.xml> <delta>
# Sets "SPKn Delta Select" in the speaker music path only (stock: 1; 3 is the voice tuning).
awk -v delta="$3" '
  /<path name="speaker_output_mode_music"/ { inpath = 1 }
  inpath && /<\/path>/ { inpath = 0 }
  inpath && /<kctl name="SPK[1-4] Delta Select" value="[0-9]+"/ { sub(/value="[0-9]+"/, "value=\"" delta "\""); done++ }
  { print }
  END { exit done == 4 ? 0 : 1 }
' "$1" > "$2"
