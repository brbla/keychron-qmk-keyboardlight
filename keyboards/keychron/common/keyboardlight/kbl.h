/* KeyBoardLight extensions for Keychron QMK keyboards
 * https://github.com/brbla/keyboardlight
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * Features (all off / stock behaviour until enabled from the app or VIA):
 *   - OS (Win/Mac) indicator LEDs and Caps/Num indicator LEDs can be switched off
 *   - Caps Lock tints the letter keys + Caps key, Num Lock tints the numpad + Num key
 *   - lighting slots (e.g. Day / Night / Learning), cycled with Ctrl + "next effect" key
 *   - temporary key highlight ("overlay") for host notifications, RAM only, auto-expires
 *
 * Raw HID command 0xB0 (see docs/keychron-protocol.md in the KeyBoardLight repo) and
 * VIA custom channel 0 (values below) for usevia.app.
 */

#pragma once

#define KBL_PROTOCOL_VERSION 2 // 2: KBL_GET/SET_SET_COLORS

#ifndef KBL_SLOTS
#    define KBL_SLOTS 3
#endif
#ifndef KBL_EXTRA_SETS          // per-key colour tables besides Keychron's own one
#    define KBL_EXTRA_SETS 1
#endif
#ifndef KBL_OVERLAY_MAX_TIMEOUT // x 100 ms
#    define KBL_OVERLAY_MAX_TIMEOUT 255
#endif

#ifndef __ASSEMBLER__ // eeconfig_kb.h (and so this file) also reaches assembler sources via config.h
#include <stdint.h>
#include <stdbool.h>

enum kbl_flags {
    KBL_F_OS_LEDS    = 1 << 0, // 1 = Win/Mac LEDs follow the switch (stock), 0 = always off
    KBL_F_LOCK_LEDS  = 1 << 1, // 1 = Caps/Num indicator LEDs work (stock), 0 = always off
    KBL_F_CAPS_TINT  = 1 << 2, // Caps Lock tints letters + Caps key
    KBL_F_NUM_TINT   = 1 << 3, // Num Lock tints numpad + Num key
    KBL_F_SLOT_KEY   = 1 << 4, // Ctrl + next-effect key cycles slots
    KBL_F_OS_LEDS_BRIEF = 1 << 5, // with KBL_F_OS_LEDS off: the Win/Mac LED lights for KBL_OS_LED_BRIEF_MS after
                                  // power-on and after the switch is moved, then goes off (older firmware: always off)
};

#ifndef KBL_OS_LED_BRIEF_MS
#    define KBL_OS_LED_BRIEF_MS 3000
#endif
#ifndef KBL_POWER_ON_LED_MS
#    define KBL_POWER_ON_LED_MS 3000 // the boards' POWER_ON_LED_DURATION (all indicator LEDs on after power-on)
#endif

enum kbl_caps {
    KBL_C_OS_LEDS   = 1 << 0,
    KBL_C_LOCK_LEDS = 1 << 1,
    KBL_C_RGB       = 1 << 2,
    KBL_C_PER_KEY   = 1 << 3,
    KBL_C_TRAVEL    = 1 << 4,
    KBL_C_BATTERY   = 1 << 5,
    KBL_C_LED_QUESTION = 1 << 6, // Kana / Compose host LEDs light the answer keys (works over Bluetooth)
    KBL_C_OS_LEDS_BRIEF = 1 << 7, // KBL_F_OS_LEDS_BRIEF is supported
};

typedef struct __attribute__((packed)) {
    uint8_t flags;
    uint8_t caps_h, caps_s, caps_v;
    uint8_t num_h, num_s, num_v;
    uint8_t active_slot; // 0xFF = none applied yet
} kbl_settings_t;        // 8 bytes

typedef struct __attribute__((packed)) {
    uint8_t flags;       // bit0 used, bit1 backlight enabled
    uint8_t mode;        // rgb_matrix mode
    uint8_t h, s, v;
    uint8_t speed;
    uint8_t set;         // per-key colour table: 0 = Keychron's, 1.. = extra
    uint8_t pk_type;     // Keychron per-key effect type
} kbl_slot_t;            // 8 bytes

#define KBL_SLOT_USED 0x01
#define KBL_SLOT_ON 0x02

enum kbl_cmd {
    KBL_GET_INFO = 0x01,
    KBL_GET_SETTINGS,
    KBL_SET_SETTINGS,
    KBL_GET_SLOT,
    KBL_SET_SLOT,
    KBL_CAPTURE_SLOT,
    KBL_ACTIVATE_SLOT,
    KBL_GET_ACTIVE_SLOT,
    KBL_OVERLAY_SET,     // flags: bit0 append, bit1 blink, bit2 dim the rest to 20 % (RAM only)
    KBL_OVERLAY_CLEAR,
    KBL_DEFAULT_SET,     // reset an extra per-key table to the generated finger colours
    KBL_BOOTLOADER,      // jump to the ROM DFU bootloader WITHOUT erasing EEPROM; payload "KBL-DFU"
    KBL_GET_TRAVEL_ROW,  // HE: travel of every key in row p[0], 1/60 mm per unit (analog_matrix_get_travel)
    KBL_GET_BATTERY,     // percent, voltage mV (LE16), charging, transport (1 USB, 2 BT, 4 2.4 GHz)
    KBL_SET_YES_KEY,     // LED of the key that types 'y' in the host layout (EEPROM header byte 3, 0 = KC_Y)
    KBL_GET_YES_KEY,
    KBL_GET_SET_COLORS,  // stored per-key colour table p[0] (0 = Keychron's own, 1.. = extra), LEDs p[1]..+p[2] (≤ 9)
    KBL_SET_SET_COLORS,  // same addressing, HSV triples from p[3]; written to EEPROM (and shown if it is the current one)
};

// VIA custom channel 0 value ids
enum kbl_via_value {
    KBL_V_OS_LEDS = 1,
    KBL_V_LOCK_LEDS,
    KBL_V_CAPS_TINT,
    KBL_V_CAPS_COLOR,
    KBL_V_NUM_TINT,
    KBL_V_NUM_COLOR,
    KBL_V_SLOT,
    KBL_V_SLOT_KEY,
    KBL_V_OS_LEDS_BRIEF,
};

void kbl_init(void);
/* [0xA7, 0xB0, cmd, …]: the same commands inside the Keychron misc group – the 2.4 GHz receiver passes only
   command ids it knows, so 0xB0 itself never reaches the keyboard that way */
void kbl_tunnel_rx(uint8_t *data, uint8_t length);
void kbl_task(void);
bool process_record_kbl(uint16_t keycode, void *record);
void kbl_raw_hid_rx(uint8_t *data, uint8_t length);
bool kbl_allow_shutdown(void);     // false while a tint / overlay must stay visible
void kbl_indicators(void);          // called from os_state_indicate()
uint8_t *kbl_per_key_save_addr(void); // where Keychron's RGB_SAVE stores per_key_led (NULL = default)
#endif // __ASSEMBLER__
