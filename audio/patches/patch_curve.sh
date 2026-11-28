#!/bin/sh
# Usage: patch_curve.sh <in.xml> <out.xml> <millibel>
# Rewrites only the 100% point of DEFAULT_DEVICE_CATEGORY_SPEAKER_VOLUME_CURVE.
awk -v atten="$3" '
  /<reference name="DEFAULT_DEVICE_CATEGORY_SPEAKER_VOLUME_CURVE">/ { inref = 1 }
  inref && /<point>100,0<\/point>/ { sub(/<point>100,0<\/point>/, "<point>100," atten "</point>"); done++ }
  inref && /<\/reference>/ { inref = 0 }
  { print }
  END { exit done == 1 ? 0 : 1 }
' "$1" > "$2"
