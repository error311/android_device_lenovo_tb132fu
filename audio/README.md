The speaker profile restores Dolby DAP on music and uses Lenovo's existing
speaker-protection tuning. Speaker boost and virtual bass are disabled; music
uses delta preset 3 and a -3 dB maximum speaker curve. Other volume curves and
factory calibration remain unchanged. DAP selects its endpoint for the active route.

Configuration patchers and the listening-derived profile come from Alex's
Pure Pixel `tb132fu-dolby-dap-v6` and `tb132fu-speaker-limit-v3` modules.
`tools/prepare-audio.py` generates source-locked private XML payloads from the
retained vendor files and verifies every intended change. Android's existing
rotation callbacks publish the MediaTek key; no polling daemon is installed.
