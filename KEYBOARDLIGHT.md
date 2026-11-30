# Keychron QMK firmware – KeyBoardLight extensions

Fork of [Keychron/qmk_firmware](https://github.com/Keychron/qmk_firmware), branch `2025q3`, with extensions
used by the Linux app [KeyBoardLight](https://github.com/brbla/keyboardlight). Everything else is unchanged and
the Keychron Launcher keeps working. Without changing any setting the keyboard behaves like the stock firmware.

All changes live in `keyboards/keychron/common` (shared by Keychron's QMK boards); the new code is in
`keyboards/keychron/common/keyboardlight/`.

| Feature | Notes |
|---|---|
| Win/Mac indicator LEDs on/off | `1` = follow the side switch (stock), `0` = always off |
| Caps/Num indicator LEDs on/off | boards with discrete lock LEDs |
| Caps Lock tint | letters + Caps key take a colour of your choice (works with the backlight off, too) |
| Num Lock tint | numpad + Num key |
| Lighting slots | 3 slots (default *Day* = off, *Night* = dim red, *Learning* = touch-typing finger colours), cycled with **Ctrl + the "next effect" key**; the key alone works as before |
| Per-key brightness | the per-key RGB effect respects each key's brightness (stock firmware ignores it) |
| Temporary highlight | host can light chosen keys for a few seconds (RAM only, expires by itself) – e.g. a terminal waiting for yes/no |
| Safe DFU jump | enter the ROM bootloader from the app without erasing settings (holding Esc erases EEPROM) |

Settings are reachable through raw HID command `0xB0` (see `keyboardlight/kbl.h`) and VIA custom channel 0.

**Status:** tested on Keychron K10 HE ANSI (STM32F401). Other boards build but are untested.

## Build

```sh
make keychron/k10_he/ansi:keychron ALLOW_WARNINGS=yes   # GCC 15+ warns on stock Keychron code
```

## Flashing without losing settings

On STM32F4 boards sector 1 (`0x08004000`–`0x08007FFF`) holds the emulated EEPROM. Writing the whole `.bin`
from `0x08000000` overwrites it. The KeyBoardLight app (`tools/keychron_flash.py`) writes sector 0 and
`0x08008000…` separately, backs up the complete flash first and verifies the write.

License: GPL-2.0-or-later, like QMK.
