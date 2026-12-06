/* KeyBoardLight extensions for Keychron QMK keyboards – see kbl.h
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 */

#include QMK_KEYBOARD_H
#include <string.h>
#include "kbl.h"
#include "eeconfig_kb.h"
#include "eeprom.h"
#include "raw_hid.h"
#include "keymap_common.h"
#include "action_layer.h"
#ifdef LK_WIRELESS_ENABLE
#    include "battery.h"
#    include "lpm.h"
#    include "transport.h"
#endif
#ifdef VIA_ENABLE
#    include "via.h"
#endif
#ifdef DIP_SWITCH_ENABLE
#    include "dip_switch.h"
#endif
#if defined(RGB_MATRIX_ENABLE) && defined(KEYCHRON_RGB_ENABLE)
#    include "keychron_rgb_type.h"
#    define KBL_HAS_PER_KEY 1
extern HSV     per_key_led[RGB_MATRIX_LED_COUNT];
extern uint8_t per_key_rgb_type;
extern void    kc_per_key_load_default_set(void); // keychron_rgb.c
extern void    kc_per_key_save_default_set(void);
#endif

#define KBL_MAGIC0 'K'
#define KBL_MAGIC1 'L'
#define KBL_EE_VERSION 1

#define KBL_EE ((uint8_t *)(EECONFIG_BASE_KBL))
#define KBL_EE_SETTINGS (KBL_EE + 4)
#define KBL_EE_SLOTS (KBL_EE_SETTINGS + sizeof(kbl_settings_t))
#define KBL_EE_SETS (KBL_EE_SLOTS + KBL_SLOTS * sizeof(kbl_slot_t))

static kbl_settings_t settings;
static kbl_slot_t     slots[KBL_SLOTS];
static uint8_t        current_set = 0;
static uint8_t        yes_led     = 0; // see KBL_SET_YES_KEY

#ifdef RGB_MATRIX_ENABLE
static uint8_t  overlay[(RGB_MATRIX_LED_COUNT + 7) / 8];
static uint8_t  overlay_blink[(RGB_MATRIX_LED_COUNT + 7) / 8];
static HSV      overlay_hsv[RGB_MATRIX_LED_COUNT];   // each key keeps the colour it was added with
static uint32_t overlay_timer;
static bool     overlay_dimmed;    // the rest of the keyboard is dimmed while the highlight is shown
static uint8_t  dim_saved_v, dim_v;

/* Dim in RAM only (no EEPROM write); restore unless someone changed the brightness meanwhile. */
static void overlay_dim(bool on) {
    if (on && !overlay_dimmed) {
        dim_saved_v           = rgb_matrix_config.hsv.v;
        dim_v                 = (uint16_t)dim_saved_v * 51 / 255; // 20 %
        rgb_matrix_config.hsv.v = dim_v;
        overlay_dimmed        = true;
    } else if (!on && overlay_dimmed) {
        if (rgb_matrix_config.hsv.v == dim_v) rgb_matrix_config.hsv.v = dim_saved_v;
        overlay_dimmed = false;
    }
}
static uint16_t overlay_timeout; // ms, 0 = inactive
#endif

static bool slot_key_down = false;
#ifdef KBL_HAS_PER_KEY
static bool sets_pending = false; // finger colours are generated once the dynamic keymap is ready
#endif
/* Time since power-on, latched in kbl_task(): timer_read32() is not monotonic (it wraps after 2^32 ms, and on
 * STM32F401 wireless boards it jumps by ~11.9 h on every wake from low-power mode), so "timer_read32() < X" alone
 * would reopen a boot window later. */
static bool after_2s, after_boot_leds;

// ---------------------------------------------------------------------------------------- storage
static void save_settings(void) {
    eeprom_update_block(&settings, KBL_EE_SETTINGS, sizeof(settings));
}

static void save_slot(uint8_t i) {
    eeprom_update_block(&slots[i], KBL_EE_SLOTS + i * sizeof(kbl_slot_t), sizeof(kbl_slot_t));
}

#ifdef KBL_HAS_PER_KEY
static uint8_t *set_addr(uint8_t set) {
    return KBL_EE_SETS + (uint32_t)(set - 1) * RGB_MATRIX_LED_COUNT * sizeof(HSV);
}

uint8_t *kbl_per_key_save_addr(void) {
    return (current_set >= 1 && current_set <= KBL_EXTRA_SETS) ? set_addr(current_set) : NULL;
}

static void load_set(uint8_t set) {
    if (set == current_set) return;
    if (set >= 1 && set <= KBL_EXTRA_SETS) {
        eeprom_read_block(per_key_led, set_addr(set), sizeof(HSV) * RGB_MATRIX_LED_COUNT);
    } else {
        set = 0;
        kc_per_key_load_default_set();
    }
    current_set = set;
}

/* Touch-typing finger colours, derived from the base layer so it works on any layout.
 * Colours and finger assignment follow the Czech "psaní všemi deseti" chart
 * (umimeto.org: 1 2 Q A Y = left little finger … 5 6 R T F G V B = left index, …). */
enum { F_NONE, F_LP, F_LR, F_LM, F_LI, F_RI, F_RM, F_RR, F_RP, F_TH };
//                                    -    LP yel LR grn LM red LI teal RI orng RM purp RR pale RP blue thumbs
static const uint8_t finger_hue[] = {0,   34,    100,   0,     125,    20,     200,    150,    145,    0};
static const uint8_t finger_sat[] = {0,   255,   255,   255,   255,    255,    170,    110,    255,    0};
static const uint8_t finger_val[] = {40,  255,   255,   255,   255,    255,    255,    255,    255,    110};

static uint8_t finger_of(uint16_t kc) {
    switch (kc) {
        case KC_1: case KC_2: case KC_Q: case KC_A: case KC_Z: case KC_NUBS: return F_LP;
        case KC_3: case KC_W: case KC_S: case KC_X: return F_LR;
        case KC_4: case KC_E: case KC_D: case KC_C: return F_LM;
        case KC_5: case KC_6: case KC_R: case KC_T: case KC_F: case KC_G: case KC_V: case KC_B: return F_LI;
        case KC_7: case KC_8: case KC_Y: case KC_U: case KC_H: case KC_J: case KC_N: case KC_M: return F_RI;
        case KC_9: case KC_I: case KC_K: case KC_COMM: return F_RM;
        case KC_0: case KC_O: case KC_L: case KC_DOT: return F_RR;
        case KC_MINS: case KC_EQL: case KC_P: case KC_LBRC: case KC_RBRC: case KC_BSLS: case KC_SCLN: case KC_QUOT:
        case KC_NUHS: case KC_SLSH:
            return F_RP;
        case KC_SPC: return F_TH;
        // numpad, right hand: index 1-4-7, middle 2-5-8, ring 3-6-9, little finger operators, thumb 0
        case KC_NUM: case KC_P7: case KC_P4: case KC_P1: return F_RI;
        case KC_PSLS: case KC_P8: case KC_P5: case KC_P2: return F_RM;
        case KC_PAST: case KC_P9: case KC_P6: case KC_P3: case KC_PDOT: return F_RR;
        case KC_PMNS: case KC_PPLS: case KC_PENT: return F_RP;
        case KC_P0: return F_TH;
        default: return F_NONE;
    }
}

static void fill_finger_colors(void) {
    uint8_t layer = get_highest_layer(default_layer_state);
    for (uint8_t i = 0; i < RGB_MATRIX_LED_COUNT; i++) per_key_led[i] = (HSV){0, 0, 0};
    for (uint8_t r = 0; r < MATRIX_ROWS; r++)
        for (uint8_t c = 0; c < MATRIX_COLS; c++) {
            uint8_t led = g_led_config.matrix_co[r][c];
            if (led >= RGB_MATRIX_LED_COUNT) continue;
            uint8_t f = finger_of(keymap_key_to_keycode(layer, (keypos_t){.row = r, .col = c}));
            per_key_led[led] = (HSV){finger_hue[f], finger_sat[f], finger_val[f]};
        }
}

static void reset_extra_set(uint8_t set) {
    HSV saved[RGB_MATRIX_LED_COUNT];
    memcpy(saved, per_key_led, sizeof(saved));
    fill_finger_colors();
    eeprom_update_block(per_key_led, set_addr(set), sizeof(saved));
    if (current_set != set) memcpy(per_key_led, saved, sizeof(saved));
}
#else
uint8_t *kbl_per_key_save_addr(void) {
    return NULL;
}
#endif

static void defaults(void) {
    settings = (kbl_settings_t){
        .flags       = KBL_F_OS_LEDS | KBL_F_LOCK_LEDS | KBL_F_SLOT_KEY,
        .caps_h      = 21, .caps_s = 255, .caps_v = 160,   // orange
        .num_h       = 128, .num_s = 255, .num_v = 160,    // cyan
        .active_slot = 0xFF,
    };
    memset(slots, 0, sizeof(slots));
#ifdef RGB_MATRIX_ENABLE
    // Day: backlight off
    slots[0] = (kbl_slot_t){KBL_SLOT_USED, RGB_MATRIX_SOLID_COLOR, 0, 0, 128, 128, 0, 0};
#    if KBL_SLOTS > 1
    // Night: dim red
    slots[1] = (kbl_slot_t){KBL_SLOT_USED | KBL_SLOT_ON, RGB_MATRIX_SOLID_COLOR, 0, 255, 72, 128, 0, 0};
#    endif
#    if KBL_SLOTS > 2 && defined(KBL_HAS_PER_KEY) && KBL_EXTRA_SETS > 0
    // Learning: finger colours (extra per-key table 1)
    slots[2] = (kbl_slot_t){KBL_SLOT_USED | KBL_SLOT_ON, RGB_MATRIX_CUSTOM_PER_KEY_RGB, 0, 0, 200, 128, 1, 0};
#    endif
#endif
    save_settings();
    for (uint8_t i = 0; i < KBL_SLOTS; i++) save_slot(i);
#ifdef KBL_HAS_PER_KEY
    sets_pending = true;   // keymap_key_to_keycode() is not reliable this early after a reset
#endif
    uint8_t hdr[4] = {KBL_MAGIC0, KBL_MAGIC1, KBL_EE_VERSION, 0};
    eeprom_update_block(hdr, KBL_EE, 4);
}

void eeconfig_reset_kbl(void) {
    current_set = 0;
    defaults();
}

// ---------------------------------------------------------------------------------------- slots
static void apply_slot(uint8_t i) {
    if (i >= KBL_SLOTS || !(slots[i].flags & KBL_SLOT_USED)) return;
#ifdef RGB_MATRIX_ENABLE
    kbl_slot_t *s = &slots[i];
#    ifdef KBL_HAS_PER_KEY
    load_set(s->set);
    per_key_rgb_type = s->pk_type;
#    endif
    // QMK ignores mode / colour / speed changes while the matrix is disabled: enable first, disable last
    rgb_matrix_enable();
    rgb_matrix_mode(s->mode);
    rgb_matrix_sethsv(s->h, s->s, s->v);
    rgb_matrix_set_speed(s->speed);
    if (!(s->flags & KBL_SLOT_ON)) rgb_matrix_disable();
#endif
    settings.active_slot = i;
    save_settings();
}

static void next_slot(void) {
    uint8_t start = settings.active_slot < KBL_SLOTS ? settings.active_slot : KBL_SLOTS - 1;
    for (uint8_t n = 1; n <= KBL_SLOTS; n++) {
        uint8_t i = (start + n) % KBL_SLOTS;
        if (slots[i].flags & KBL_SLOT_USED) {
            apply_slot(i);
            return;
        }
    }
}

static void capture_slot(uint8_t i) {
    if (i >= KBL_SLOTS) return;
#ifdef RGB_MATRIX_ENABLE
    hsv_t hsv  = rgb_matrix_get_hsv();
    uint8_t set = slots[i].flags & KBL_SLOT_USED ? slots[i].set : 0;
    slots[i]    = (kbl_slot_t){KBL_SLOT_USED | (rgb_matrix_is_enabled() ? KBL_SLOT_ON : 0), rgb_matrix_get_mode(), hsv.h, hsv.s, hsv.v,
                               rgb_matrix_get_speed(), set, 0};
#    ifdef KBL_HAS_PER_KEY
    slots[i].pk_type = per_key_rgb_type;
    if (slots[i].mode == RGB_MATRIX_CUSTOM_PER_KEY_RGB) {
        // the colours on the keyboard now belong to this slot's table
        if (set >= 1 && set <= KBL_EXTRA_SETS) {
            eeprom_update_block(per_key_led, set_addr(set), sizeof(HSV) * RGB_MATRIX_LED_COUNT);
        } else {
            kc_per_key_save_default_set();
        }
        current_set = set;
    }
#    endif
#endif
    save_slot(i);
    settings.active_slot = i;
    save_settings();
}

// ---------------------------------------------------------------------------------------- LEDs
static void apply_led_settings(bool restore) {
    if (restore) {
#if defined(DIP_SWITCH_ENABLE) && defined(LED_WIN_PIN)
        if (settings.flags & KBL_F_OS_LEDS) dip_switch_read(true);
#endif
        if (settings.flags & KBL_F_LOCK_LEDS) led_update_kb(host_keyboard_led_state());
    }
}

#if defined(LED_WIN_PIN) && defined(LED_MAC_PIN) && defined(LED_OS_PIN_ON_STATE)
// "Brief" Win/Mac LEDs: the board code lights them as usual (power-on test, then the LED of the switch position;
// dip_switch_update_kb when the switch moves) and we only let them stay on for KBL_OS_LED_BRIEF_MS. The switch is
// seen through the default layer it selects.
static uint32_t     os_led_timer;
static bool         os_led_shown;
static layer_state_t os_led_layer;

static void os_led_show(void) {
    os_led_timer = timer_read32();
    os_led_shown = true;
}

static bool os_led_brief_on(void) {
    if (!(settings.flags & KBL_F_OS_LEDS_BRIEF)) return false;
    if (default_layer_state != os_led_layer) {
        os_led_layer = default_layer_state;
        os_led_show();
    }
    if (!after_boot_leds) return true; // power-on LED test, then the switch position
    if (os_led_shown && timer_elapsed32(os_led_timer) < KBL_OS_LED_BRIEF_MS) return true;
    os_led_shown = false;
    return false;
}
#endif

static void force_leds_off(void) {
#if defined(LED_WIN_PIN) && defined(LED_MAC_PIN) && defined(LED_OS_PIN_ON_STATE)
    if (!(settings.flags & KBL_F_OS_LEDS) && !os_led_brief_on()) {
        gpio_write_pin(LED_WIN_PIN, !LED_OS_PIN_ON_STATE);
        gpio_write_pin(LED_MAC_PIN, !LED_OS_PIN_ON_STATE);
    }
#endif
    if (!(settings.flags & KBL_F_LOCK_LEDS)) {
#if defined(LED_CAPS_LOCK_PIN)
        gpio_write_pin(LED_CAPS_LOCK_PIN, !LED_PIN_ON_STATE);
#endif
#if defined(LED_NUM_LOCK_PIN)
        gpio_write_pin(LED_NUM_LOCK_PIN, !LED_PIN_ON_STATE);
#endif
    }
}

static void set_flags(uint8_t flags) {
    uint8_t turned_on = flags & ~settings.flags;
    settings.flags    = flags;
    save_settings();
    apply_led_settings(turned_on & (KBL_F_OS_LEDS | KBL_F_LOCK_LEDS));
#if defined(LED_WIN_PIN) && defined(LED_MAC_PIN) && defined(LED_OS_PIN_ON_STATE) && defined(DIP_SWITCH_ENABLE)
    if ((turned_on & KBL_F_OS_LEDS_BRIEF) && !(flags & KBL_F_OS_LEDS)) { // show what the new setting does
        dip_switch_read(true);
        os_led_show();
    }
#endif
#ifdef RGB_MATRIX_ENABLE
    led_update_kb(host_keyboard_led_state()); // redraw tint (also when the backlight is off)
#endif
}

#ifdef RGB_MATRIX_ENABLE
static bool tint_active(void) {
    led_t l = host_keyboard_led_state();
    return (l.caps_lock && (settings.flags & KBL_F_CAPS_TINT)) || (l.num_lock && (settings.flags & KBL_F_NUM_TINT));
}

static bool overlay_active(void) {
    return overlay_timeout != 0;
}

bool kbl_allow_shutdown(void) {
    return !tint_active() && !overlay_active();
}

#    if !defined(LK_WIRELESS_ENABLE) && !defined(KC_BLUETOOTH_ENABLE) // wireless/indicator.c has its own
bool rgb_matrix_driver_allow_shutdown(void) {
    return kbl_allow_shutdown();
}
#    endif

static void set_hsv(uint8_t led, HSV hsv) {
    RGB rgb = hsv_to_rgb(hsv);
    rgb_matrix_set_color(led, rgb.r, rgb.g, rgb.b);
}

void kbl_indicators(void) {
    led_t l    = host_keyboard_led_state();
    bool  caps = l.caps_lock && (settings.flags & KBL_F_CAPS_TINT);
    bool  num  = l.num_lock && (settings.flags & KBL_F_NUM_TINT);
    if (caps || num) {
        uint8_t layer = get_highest_layer(default_layer_state);
        for (uint8_t r = 0; r < MATRIX_ROWS; r++)
            for (uint8_t c = 0; c < MATRIX_COLS; c++) {
                uint8_t led = g_led_config.matrix_co[r][c];
                if (led >= RGB_MATRIX_LED_COUNT) continue;
                uint16_t kc = keymap_key_to_keycode(layer, (keypos_t){.row = r, .col = c});
                if (caps && ((kc >= KC_A && kc <= KC_Z) || kc == KC_CAPS))
                    set_hsv(led, (HSV){settings.caps_h, settings.caps_s, settings.caps_v});
                else if (num && ((kc >= KC_NUM && kc <= KC_PDOT) || kc == KC_PEQL || kc == KC_PCMM))
                    set_hsv(led, (HSV){settings.num_h, settings.num_s, settings.num_v});
            }
    }
    if (overlay_active()) {
        bool off_phase = (timer_elapsed32(overlay_timer) / 500) % 2;
        for (uint8_t i = 0; i < RGB_MATRIX_LED_COUNT; i++) {
            if (!(overlay[i / 8] & (1 << (i % 8)))) continue;
            if (off_phase && (overlay_blink[i / 8] & (1 << (i % 8)))) {
                rgb_matrix_set_color(i, 0, 0, 0);
            } else {
                set_hsv(i, overlay_hsv[i]);
            }
        }
    }
}

/* With the backlight off nothing redraws the LEDs – do what led_update_kb() does for lock changes. */
static void redraw_when_off(void) {
    if (rgb_matrix_is_enabled()) return;
    led_update_kb(host_keyboard_led_state());
}

/* Terminal question signalled through the host LEDs, which also reach the keyboard over Bluetooth (raw HID does
   not): Kana = a yes/no question is waiting, Compose = "yes" is A (ano) instead of Y. */
static uint8_t question_state; // bit0 Kana, bit1 Compose as last handled
static bool    question_shown;

static void overlay_add(uint8_t led, HSV hsv) {
    if (led >= RGB_MATRIX_LED_COUNT) return;
    overlay[led / 8] |= 1 << (led % 8);
    overlay_blink[led / 8] &= ~(1 << (led % 8));
    overlay_hsv[led] = hsv;
}

static void overlay_add_keycode(uint16_t keycode, HSV hsv) {
    uint8_t layer = get_highest_layer(default_layer_state);
    for (uint8_t r = 0; r < MATRIX_ROWS; r++)
        for (uint8_t c = 0; c < MATRIX_COLS; c++)
            if (keymap_key_to_keycode(layer, (keypos_t){.row = r, .col = c}) == keycode) overlay_add(g_led_config.matrix_co[r][c], hsv);
}

static void question_update(void) {
    led_t   l = host_keyboard_led_state();
    uint8_t q = (l.kana ? 1 : 0) | (l.compose ? 2 : 0);
    if (q & 1) {
        overlay_timer   = timer_read32(); // keep it alive while the question is open
        overlay_timeout = 60000;
    }
    if (q == question_state) return;
    question_state = q;
    if (q & 1) {
        const HSV green = {85, 255, 255}, red = {0, 255, 255}, white = {0, 0, 255};
        memset(overlay, 0, sizeof(overlay));
        memset(overlay_blink, 0, sizeof(overlay_blink));
        if (q & 2) {
            overlay_add_keycode(KC_A, green);
        } else if (yes_led && yes_led < RGB_MATRIX_LED_COUNT) {
            overlay_add(yes_led, green);
        } else {
            overlay_add_keycode(KC_Y, green);
        }
        overlay_add_keycode(KC_N, red);
        overlay_add_keycode(KC_ENTER, white);
        overlay_add_keycode(KC_KP_ENTER, white);
        overlay_dim(true);
        question_shown = true;
        redraw_when_off();
    } else if (question_shown) {
        question_shown  = false;
        overlay_timeout = 0;
        memset(overlay, 0, sizeof(overlay));
        overlay_dim(false);
        redraw_when_off();
    }
}
#else
void kbl_indicators(void) {}
#endif

// ---------------------------------------------------------------------------------------- init / task
void kbl_init(void) {
    uint8_t hdr[4];
    eeprom_read_block(hdr, KBL_EE, 4);
    if (hdr[0] != KBL_MAGIC0 || hdr[1] != KBL_MAGIC1 || hdr[2] != KBL_EE_VERSION) {
        defaults();
    } else {
        eeprom_read_block(&settings, KBL_EE_SETTINGS, sizeof(settings));
        eeprom_read_block(slots, KBL_EE_SLOTS, sizeof(slots));
        yes_led = hdr[3];
    }
#ifdef KBL_HAS_PER_KEY
    if (settings.active_slot < KBL_SLOTS && (slots[settings.active_slot].flags & KBL_SLOT_USED))
        load_set(slots[settings.active_slot].set);
#endif
}

void kbl_task(void) {
    if (!after_boot_leds) {
        uint32_t t = timer_read32();
        if (t > 2000) after_2s = true;
#if defined(LED_WIN_PIN) && defined(LED_MAC_PIN) && defined(LED_OS_PIN_ON_STATE)
        if (t >= KBL_POWER_ON_LED_MS + KBL_OS_LED_BRIEF_MS) after_boot_leds = true;
#else
        after_boot_leds = after_2s;
#endif
    }
    force_leds_off();
#ifdef KBL_HAS_PER_KEY
    if (sets_pending && after_2s) {
        sets_pending = false;
        for (uint8_t s = 1; s <= KBL_EXTRA_SETS; s++) reset_extra_set(s);
    }
#endif
#ifdef RGB_MATRIX_ENABLE
    question_update();
    if (overlay_active() && timer_elapsed32(overlay_timer) > overlay_timeout) {
        overlay_timeout = 0;
        memset(overlay, 0, sizeof(overlay));
        overlay_dim(false);
        redraw_when_off();
    } else if (overlay_active() && !rgb_matrix_is_enabled()) {
        static uint32_t last;
        uint32_t        phase = timer_elapsed32(overlay_timer) / 500;
        if (phase != last) {
            last = phase;
            redraw_when_off();
        }
    }
#endif
}

bool process_record_kbl(uint16_t keycode, void *rec) {
    keyrecord_t *record = (keyrecord_t *)rec;
    if (keycode != QK_UNDERGLOW_MODE_NEXT && keycode != QK_RGB_MATRIX_MODE_NEXT) return true;
    if (record->event.pressed) {
        if ((settings.flags & KBL_F_SLOT_KEY) && (get_mods() & MOD_MASK_CTRL)) {
            slot_key_down = true;
            next_slot();
            return false;
        }
    } else if (slot_key_down) {
        slot_key_down = false;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------- raw HID 0xB0
void kbl_raw_hid_rx(uint8_t *data, uint8_t length) {
    uint8_t *p  = &data[2];
    bool     ok = true;
    switch (data[1]) {
        case KBL_GET_INFO:
            p[1] = KBL_PROTOCOL_VERSION;
            p[2] = KBL_SLOTS;
            p[3] = 0
#if defined(LED_WIN_PIN) && defined(LED_MAC_PIN)
                   | KBL_C_OS_LEDS | KBL_C_OS_LEDS_BRIEF
#endif
#if defined(LED_CAPS_LOCK_PIN) || defined(LED_NUM_LOCK_PIN)
                   | KBL_C_LOCK_LEDS
#endif
#ifdef RGB_MATRIX_ENABLE
                   | KBL_C_RGB
#endif
#ifdef KBL_HAS_PER_KEY
                   | KBL_C_PER_KEY
#endif
#ifdef ANANLOG_MATRIX
                   | KBL_C_TRAVEL
#endif
#ifdef LK_WIRELESS_ENABLE
                   | KBL_C_BATTERY
#endif
#ifdef RGB_MATRIX_ENABLE
                   | KBL_C_LED_QUESTION
#endif
                ;
#ifdef KBL_HAS_PER_KEY
            p[4] = KBL_EXTRA_SETS;
            p[5] = current_set;
#endif
            break;
        case KBL_GET_SETTINGS:
            memcpy(&p[1], &settings, sizeof(settings));
            break;
        case KBL_SET_SETTINGS: {
            kbl_settings_t n;
            memcpy(&n, &p[1], sizeof(n));
            uint8_t flags = n.flags;
            n.flags       = settings.flags;
            n.active_slot = settings.active_slot;
            settings      = n;
            set_flags(flags);
        } break;
        case KBL_GET_SLOT:
            if ((ok = p[0] < KBL_SLOTS)) memcpy(&p[1], &slots[p[0]], sizeof(kbl_slot_t));
            break;
        case KBL_SET_SLOT:
            if ((ok = p[0] < KBL_SLOTS)) {
                memcpy(&slots[p[0]], &p[1], sizeof(kbl_slot_t));
                save_slot(p[0]);
            }
            break;
        case KBL_CAPTURE_SLOT:
            if ((ok = p[0] < KBL_SLOTS)) capture_slot(p[0]);
            break;
        case KBL_ACTIVATE_SLOT:
            if ((ok = p[0] < KBL_SLOTS && (slots[p[0]].flags & KBL_SLOT_USED))) apply_slot(p[0]);
            break;
        case KBL_GET_ACTIVE_SLOT:
            p[1] = settings.active_slot;
            p[2] = current_set;
            break;
#ifdef RGB_MATRIX_ENABLE
        case KBL_OVERLAY_SET: {
            // p[0] = flags (bit0 append, bit1 blink), p[1..3] = h s v, p[4] = timeout x100 ms, p[5] = n, p[6..] = LEDs
            // keys added by one call share its colour / blink; with "append" earlier keys keep theirs
            uint8_t n = p[5];
            if ((ok = n <= length - 8)) {
                if (!(p[0] & 1)) {
                    memset(overlay, 0, sizeof(overlay));
                    memset(overlay_blink, 0, sizeof(overlay_blink));
                }
                for (uint8_t i = 0; i < n; i++) {
                    uint8_t led = p[6 + i];
                    if (led >= RGB_MATRIX_LED_COUNT) continue;
                    overlay[led / 8] |= 1 << (led % 8);
                    if (p[0] & 2) {
                        overlay_blink[led / 8] |= 1 << (led % 8);
                    } else {
                        overlay_blink[led / 8] &= ~(1 << (led % 8));
                    }
                    overlay_hsv[led] = (HSV){p[1], p[2], p[3]};
                }
                uint8_t t       = p[4] ? MIN(p[4], KBL_OVERLAY_MAX_TIMEOUT) : 50;
                overlay_timeout = t * 100;
                overlay_timer   = timer_read32();
                if (p[0] & 4) overlay_dim(true);   // bit2: dim the rest of the keyboard to 20 %
                redraw_when_off();
            }
        } break;
        case KBL_OVERLAY_CLEAR:
            overlay_timeout = 0;
            memset(overlay, 0, sizeof(overlay));
            overlay_dim(false);
            redraw_when_off();
            break;
#endif
#ifdef KBL_HAS_PER_KEY
        case KBL_DEFAULT_SET:
            if ((ok = p[0] >= 1 && p[0] <= KBL_EXTRA_SETS)) reset_extra_set(p[0]);
            break;
#endif
#ifdef ANANLOG_MATRIX
        case KBL_GET_TRAVEL_ROW: {
            extern uint8_t analog_matrix_get_travel(uint8_t row, uint8_t col);
            uint8_t        row = p[0];
            if ((ok = row < MATRIX_ROWS && MATRIX_COLS <= length - 3))
                for (uint8_t c = 0; c < MATRIX_COLS; c++) p[1 + c] = analog_matrix_get_travel(row, c);
        } break;
#endif
        case KBL_SET_YES_KEY:
            yes_led = p[0];
            eeprom_update_byte(KBL_EE + 3, yes_led);
            break;
        case KBL_GET_YES_KEY:
            p[1] = yes_led;
            break;
#ifdef KBL_HAS_PER_KEY
        case KBL_GET_SET_COLORS:
        case KBL_SET_SET_COLORS: {
            extern uint8_t *kc_per_key_default_addr(void);
            uint8_t set = p[0], start = p[1], n = p[2];
            if ((ok = set <= KBL_EXTRA_SETS && n <= 9 && start + n <= RGB_MATRIX_LED_COUNT)) {
                uint8_t *addr = (set ? set_addr(set) : kc_per_key_default_addr()) + start * sizeof(HSV);
                if (data[1] == KBL_GET_SET_COLORS) {
                    eeprom_read_block(&p[1], addr, n * sizeof(HSV));
                } else {
                    eeprom_update_block(&p[3], addr, n * sizeof(HSV));
                    if (set == current_set) memcpy(&per_key_led[start], &p[3], n * sizeof(HSV));
                }
            }
        } break;
#endif
#ifdef LK_WIRELESS_ENABLE
        case KBL_GET_BATTERY: {
            uint16_t mv = battery_get_voltage();
            p[1]        = battery_get_percentage();
            p[2]        = mv & 0xFF;
            p[3]        = mv >> 8;
#    ifdef BAT_CHARGING_PIN
            p[4] = usb_power_connected() && gpio_read_pin(BAT_CHARGING_PIN) == BAT_CHARGING_LEVEL;
#    endif
            p[5] = get_transport();
        } break;
#endif
        case KBL_BOOTLOADER:
            if ((ok = memcmp(&p[0], "KBL-DFU", 7) == 0)) {
                p[0] = 0;
                raw_hid_send(data, length); // answer first, the USB device disappears
                wait_ms(50);
                bootloader_jump();
            }
            break;
        default:
            data[0] = 0xFF;
            return;
    }
    p[0] = ok ? 0 : 1;
}

void kbl_tunnel_rx(uint8_t *data, uint8_t length) {
    memmove(data, data + 1, length - 1); // [0xA7, 0xB0, cmd, …] -> [0xB0, cmd, …]
    data[length - 1] = 0;
    kbl_raw_hid_rx(data, length - 1);
    memmove(data + 1, data, length - 1); // answer as [0xA7, 0xB0 (or 0xFF), cmd, status, …]
    data[0] = 0xA7;
}

// ---------------------------------------------------------------------------------------- VIA custom channel 0
#ifdef VIA_ENABLE
static uint8_t flag_bit(uint8_t id) {
    switch (id) {
        case KBL_V_OS_LEDS: return KBL_F_OS_LEDS;
        case KBL_V_LOCK_LEDS: return KBL_F_LOCK_LEDS;
        case KBL_V_CAPS_TINT: return KBL_F_CAPS_TINT;
        case KBL_V_NUM_TINT: return KBL_F_NUM_TINT;
        case KBL_V_SLOT_KEY: return KBL_F_SLOT_KEY;
        case KBL_V_OS_LEDS_BRIEF: return KBL_F_OS_LEDS_BRIEF;
        default: return 0;
    }
}

void via_custom_value_command_kb(uint8_t *data, uint8_t length) {
    uint8_t *cmd = &data[0], id = data[2], *val = &data[3];
    switch (*cmd) {
        case id_custom_set_value:
            if (flag_bit(id)) {
                set_flags(val[0] ? (settings.flags | flag_bit(id)) : (settings.flags & ~flag_bit(id)));
            } else if (id == KBL_V_CAPS_COLOR) {
                settings.caps_h = val[0];
                settings.caps_s = val[1];
                set_flags(settings.flags);
            } else if (id == KBL_V_NUM_COLOR) {
                settings.num_h = val[0];
                settings.num_s = val[1];
                set_flags(settings.flags);
            } else if (id == KBL_V_SLOT) {
                apply_slot(val[0]);
            } else {
                *cmd = id_unhandled;
            }
            break;
        case id_custom_get_value:
            if (flag_bit(id)) {
                val[0] = (settings.flags & flag_bit(id)) ? 1 : 0;
            } else if (id == KBL_V_CAPS_COLOR) {
                val[0] = settings.caps_h;
                val[1] = settings.caps_s;
            } else if (id == KBL_V_NUM_COLOR) {
                val[0] = settings.num_h;
                val[1] = settings.num_s;
            } else if (id == KBL_V_SLOT) {
                val[0] = settings.active_slot < KBL_SLOTS ? settings.active_slot : 0;
            } else {
                *cmd = id_unhandled;
            }
            break;
        case id_custom_save:
            save_settings(); // values are saved immediately anyway
            break;
        default:
            *cmd = id_unhandled;
    }
}
#endif
