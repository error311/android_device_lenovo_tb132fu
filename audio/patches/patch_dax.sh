#!/bin/sh
# Usage: patch_dax.sh <in.xml> <out.xml>
# Speaker only: volmax-boost -> 0 in every profile, virtual bass off in speaker tunings.
# The speaker regulator is left as tuned by Lenovo.
awk '
  /<endpoint_type id="speaker">/ { ep = 1 }
  /<\/endpoint_type>/ { ep = 0 }
  /<tuning [^>]*endpoint_type="speaker"/ { tu = 1 }
  /<\/tuning>/ { tu = 0 }
  ep && /<volmax-boost value="[0-9]+"\/>/ { sub(/value="[0-9]+"/, "value=\"0\""); vm++ }
  tu && /<virtual-bass-mode value="[0-9]+"\/>/ { sub(/value="[0-9]+"/, "value=\"0\""); vb++ }
  { print }
  END { exit (vm >= 1 && vb == 2) ? 0 : 1 }
' "$1" > "$2"
