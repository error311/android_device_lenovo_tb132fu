# Lenovo pen prebuilt

`PenService.apk` is a locally derived proprietary Lenovo component and is
intentionally not committed. Its only code change replaces the unconditional
`PenIMEApp.onCreate()` call that enrolls LenovoIME for every fresh user with
three DEX NOP instructions. Pen features and explicit handwriting opt-in remain
available, while Gboard stays the sole keyboard during Setup Wizard.

Extract the original APK from the matching TB132FU stock image and verify:

```text
stock SHA-256  7d43d5a67de8934bd96dfa4119caf145937f78353d25f493fcc812a661f967ef
package  com.lenovo.penservice
version  1.3.7.021620241106 (13070216)
```

Generate and verify the exact build input:

```sh
tools/patch_penservice_no_auto_ime.py patch \
    /path/to/stock/PenService.apk prebuilt/PenService.apk
tools/patch_penservice_no_auto_ime.py verify prebuilt/PenService.apk
```

The expected derived SHA-256 is
`ea84bb8f625792c9d9d0adc969fb8fda80fcef186d58acfc5832e1b80b3fcc98`.
The build refuses any other input and re-signs this package with the ROM
platform certificate because its manifest uses `android.uid.system`.

`bootanimation.zip` is the black 2560x1600 Pixel Tablet animation extracted
from the official `tangorpro` build `CP41.260731.005.A2` payload (SHA-256
`df7265cfd8466a3e4e5b4d3f897d4d1c53f0b15872da93deba6d32f44b7e8f41`).
`bootanimation-landscape.zip` is the generated fallback produced by
`tools/rotate_bootanimation.py`. The qualified product candidate instead pairs
Google's untouched `bootanimation.zip` with Android's standard
`ro.bootanim.set_orientation_logical_0=ORIENTATION_90` contract. BootAnimation
and WindowManager then share one landscape projection from early boot through
the first framework surface, while portrait remains the natural application
orientation and accelerometer rotation remains enabled.

Regenerate it from the retained black source animation with:

```text
python3 tools/rotate_bootanimation.py \
    prebuilt/bootanimation.zip prebuilt/bootanimation-landscape.zip \
    --direction clockwise
```

The generator also canonicalizes ZIP entry order. Android's native boot
animation player consumes frames in archive order rather than sorting their
filenames, while the retained source ZIP stores its numbered frames out of
order.
