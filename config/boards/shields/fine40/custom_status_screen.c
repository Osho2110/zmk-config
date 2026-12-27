/*
 * fine!40 custom status screen, 128x64 landscape OLED.
 * Icons, modifier symbols and the Pixel Operator Mono font come from
 * mctechnology17/zmk-nice-oled (MIT License, Copyright (c) 2024 Marcos Chow Castro).
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include <lvgl.h>

#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/display.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/events/wpm_state_changed.h>
#include <zmk/hid.h>
#include <zmk/usb.h>
#include <zmk/wpm.h>

#include "fonts.h"

#include "shapes.h"

#define SCR_W 128
#define SCR_H 48 /* rows 48..63 of this panel are unreliable, so stay above them */

/* Black draws a lit pixel (same convention as the nice_oled module). */
#define COL_BG lv_color_white()
#define COL_FG lv_color_black()

struct f40_state {
    enum zmk_transport transport;
    uint8_t profile;
    bool connected;
    bool bonded;
    uint8_t battery;
    bool usb_power;
    int wpm;
    uint8_t mods;
};

static struct f40_state st;
static lv_color_t cbuf[SCR_W * SCR_H];
static lv_obj_t *canvas;

static void px(int x, int y, bool on) {
    if (x < 0 || y < 0 || x >= SCR_W || y >= SCR_H) {
        return;
    }
    cbuf[y * SCR_W + x] = on ? COL_FG : COL_BG;
}

static void px_toggle(int x, int y) {
    if (x < 0 || y < 0 || x >= SCR_W || y >= SCR_H) {
        return;
    }
    lv_color_t *p = &cbuf[y * SCR_W + x];
    bool lit = (p->full == COL_FG.full);
    *p = lit ? COL_BG : COL_FG;
}

static void rect(int x, int y, int w, int h, bool on) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            px(x + i, y + j, on);
        }
    }
}

/* mode 0: draw lit pixels, 1: erase (knock out), 2: toggle.
 * scale: integer pixel multiplier. dither: only every other pixel. */
static void blit(const char *const *rows, int h, int w, int x, int y, int scale, int mode,
                 bool dither) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            if (rows[j][i] != '#') {
                continue;
            }
            for (int sy = 0; sy < scale; sy++) {
                for (int sx = 0; sx < scale; sx++) {
                    int xx = x + i * scale + sx;
                    int yy = y + j * scale + sy;
                    if (dither && ((xx + yy) & 1)) {
                        continue;
                    }
                    if (mode == 2) {
                        px_toggle(xx, yy);
                    } else {
                        px(xx, yy, mode == 0);
                    }
                }
            }
        }
    }
}

/* One modifier cell: outline with symbol, or solid box with knocked-out symbol when held. */
static void mod_cell(int x, int y, const char *const *rows, int h, int w, bool held) {
    const int cw = 22, ch = 18;
    rect(x, y, cw, ch, true);
    if (!held) {
        rect(x + 1, y + 1, cw - 2, ch - 2, false);
    }
    blit(rows, h, w, x + (cw - w) / 2, y + (ch - h) / 2, 1, held ? 1 : 0, false);
}

static void draw_battery(int x, int y) {
    rect(x, y, 26, 12, true);
    rect(x + 1, y + 1, 24, 10, false);
    rect(x + 26, y + 4, 2, 4, true);
    int fill = (22 * st.battery + 50) / 100;
    if (fill > 22) {
        fill = 22;
    }
    if (st.battery > 0 && fill < 1) {
        fill = 1;
    }
    rect(x + 2, y + 2, fill, 8, true);
    if (st.usb_power) {
        blit(sh_bolt, SH_BOLT_H, SH_BOLT_W, x + 10, y + 1, 1, 2, false);
    }
}

static void draw(void) {
    if (canvas == NULL) {
        return;
    }

    lv_canvas_fill_bg(canvas, COL_BG, LV_OPA_COVER);

    lv_draw_label_dsc_t lbl;
    lv_draw_label_dsc_init(&lbl);
    lbl.color = COL_FG;
    lbl.align = LV_TEXT_ALIGN_LEFT;

    /* Left column: big connection icon, slot number as superscript. */
    if (st.transport == ZMK_TRANSPORT_USB) {
        blit(sh_usb, SH_USB_H, SH_USB_W, 0, 12, 2, 0, false);
    } else {
        if (!st.bonded) {
            blit(sh_bt, SH_BT_H, SH_BT_W, 0, 10, 2, 0, true);
        } else if (st.connected) {
            blit(sh_bt, SH_BT_H, SH_BT_W, 0, 10, 2, 0, false);
        } else {
            blit(sh_bt_no_signal, SH_BT_NO_SIGNAL_H, SH_BT_NO_SIGNAL_W, 0, 10, 2, 0, false);
        }
        char d[4];
        snprintf(d, sizeof(d), "%d", st.profile + 1);
        lbl.font = &pixel_operator_mono_16;
        lv_canvas_draw_text(canvas, 28, 0, 12, &lbl, d);
    }

    /* Middle column: 2x2 modifier grid. */
    bool ctrl = (st.mods & 0x11) != 0, shift = (st.mods & 0x22) != 0;
    bool alt = (st.mods & 0x44) != 0, gui = (st.mods & 0x88) != 0;
    mod_cell(44, 4, sh_ctrl, SH_CTRL_H, SH_CTRL_W, ctrl);
    mod_cell(70, 4, sh_shift, SH_SHIFT_H, SH_SHIFT_W, shift);
    mod_cell(44, 26, sh_alt, SH_ALT_H, SH_ALT_W, alt);
    mod_cell(70, 26, sh_gui, SH_GUI_H, SH_GUI_W, gui);

    /* Right column: battery, WPM. */
    draw_battery(100, 2);

    char text[8];
    int wpm = st.wpm > 999 ? 999 : st.wpm;
    snprintf(text, sizeof(text), "%d", wpm);
    const lv_font_t *f = wpm >= 100 ? &pixel_operator_mono_16 : &pixel_operator_mono_22;
    int adv = wpm >= 100 ? 8 : 11;
    int tw = strlen(text) * adv;
    lbl.font = f;
    lv_canvas_draw_text(canvas, SCR_W - tw, wpm >= 100 ? 20 : 18, tw + 2, &lbl, text);
    lbl.font = &pixel_operator_mono_12;
    lv_canvas_draw_text(canvas, SCR_W - 18, 36, 20, &lbl, "WPM");

    lv_obj_invalidate(canvas);
}

/* ---- Output / profile ---- */
struct f40_output_state {
    enum zmk_transport transport;
    uint8_t profile;
    bool connected;
    bool bonded;
};

static void output_cb(struct f40_output_state s) {
    st.transport = s.transport;
    st.profile = s.profile;
    st.connected = s.connected;
    st.bonded = s.bonded;
    draw();
}

static struct f40_output_state output_get_state(const zmk_event_t *eh) {
    return (struct f40_output_state){
        .transport = zmk_endpoints_selected().transport,
        .profile = zmk_ble_active_profile_index(),
        .connected = zmk_ble_active_profile_is_connected(),
        .bonded = !zmk_ble_active_profile_is_open(),
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(f40_output, struct f40_output_state, output_cb, output_get_state)
ZMK_SUBSCRIPTION(f40_output, zmk_endpoint_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(f40_output, zmk_usb_conn_state_changed);
#endif
#if defined(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(f40_output, zmk_ble_active_profile_changed);
#endif

/* ---- Battery ---- */
struct f40_battery_state {
    uint8_t level;
    bool usb_power;
};

static void battery_cb(struct f40_battery_state s) {
    st.battery = s.level;
    st.usb_power = s.usb_power;
    draw();
}

static struct f40_battery_state battery_get_state(const zmk_event_t *eh) {
    const struct zmk_battery_state_changed *ev = as_zmk_battery_state_changed(eh);
    return (struct f40_battery_state){
        .level = (ev != NULL) ? ev->state_of_charge : zmk_battery_state_of_charge(),
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
        .usb_power = zmk_usb_is_powered(),
#else
        .usb_power = false,
#endif
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(f40_battery, struct f40_battery_state, battery_cb, battery_get_state)
ZMK_SUBSCRIPTION(f40_battery, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(f40_battery, zmk_usb_conn_state_changed);
#endif

/* ---- WPM ---- */
struct f40_wpm_state {
    int wpm;
};

static void wpm_cb(struct f40_wpm_state s) {
    st.wpm = s.wpm;
    draw();
}

static struct f40_wpm_state wpm_get_state(const zmk_event_t *eh) {
    return (struct f40_wpm_state){.wpm = zmk_wpm_get_state()};
}

ZMK_DISPLAY_WIDGET_LISTENER(f40_wpm, struct f40_wpm_state, wpm_cb, wpm_get_state)
ZMK_SUBSCRIPTION(f40_wpm, zmk_wpm_state_changed);

/* ---- Modifiers ---- */
struct f40_mods_state {
    uint8_t mods;
};

static void mods_cb(struct f40_mods_state s) {
    /* Read again here: the HID state may update just after the key event fires. */
    st.mods = zmk_hid_get_explicit_mods();
    draw();
}

static struct f40_mods_state mods_get_state(const zmk_event_t *eh) {
    return (struct f40_mods_state){.mods = zmk_hid_get_explicit_mods()};
}

ZMK_DISPLAY_WIDGET_LISTENER(f40_mods, struct f40_mods_state, mods_cb, mods_get_state)
ZMK_SUBSCRIPTION(f40_mods, zmk_keycode_state_changed);

/* ---- Screen ---- */
lv_obj_t *zmk_display_status_screen() {
    lv_obj_t *screen = lv_obj_create(NULL);

    canvas = lv_canvas_create(screen);
    lv_obj_align(canvas, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_canvas_set_buffer(canvas, cbuf, SCR_W, SCR_H, LV_IMG_CF_TRUE_COLOR);

    f40_output_init();
    f40_battery_init();
    f40_wpm_init();
    f40_mods_init();

    return screen;
}
