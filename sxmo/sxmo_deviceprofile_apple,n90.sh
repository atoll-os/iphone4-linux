#!/bin/sh
# Sxmo device profile for the iPhone 4 (N90AP), picked by the first
# /proc/device-tree/compatible entry ("apple,n90").

# No GPU driver for the SGX535 3D core: render with pixman, at an integer
# scale (fractional scaling is expensive on the CPU). 640x960 -> 320x480.
export WLR_RENDERER=pixman
export SXMO_SWAY_SCALE="2"

# All five buttons are one gpio-keys device. Alpine ships no bonsaid, so Sxmo
# falls back to its multikey handler, which needs the device ids:
# Volume up = app menu, Volume down = close window, Power = lock/screen;
# inside a menu Volume moves and Power selects.
export SXMO_POWER_BUTTON="1:1:gpio-keys"
export SXMO_VOLUME_BUTTON="1:1:gpio-keys"

# No touchscreen driver yet, so an on-screen keyboard cannot be used.
export SXMO_NO_VIRTUAL_KEYBOARD=1

# No audio driver yet (codec CS42L61 and the A4 I2S are not brought up).
export SXMO_NO_AUDIO=1
