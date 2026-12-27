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
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/events/wpm_state_changed.h>
#include <zmk/hid.h>
#include <zmk/keymap.h>
#include <zmk/usb.h>
#include <zmk/wpm.h>

#include "fonts.h"

#define SCR_W 128
#define SCR_H 64

/* Same colour convention as the nice_oled module: black draws a lit pixel. */
#define COL_BG lv_color_white()
#define COL_FG lv_color_black()

LV_IMG_DECLARE(bt);
LV_IMG_DECLARE(bt_no_signal);
LV_IMG_DECLARE(bt_unbonded);
LV_IMG_DECLARE(usb);
LV_IMG_DECLARE(bolt);
LV_IMG_DECLARE(static_image);

static const char mod_letter[4] = {'C', 'S', 'A', 'G'};

struct f40_state {
    enum zmk_transport transport;
    uint8_t profile;
    bool connected;
    bool bonded;
    uint8_t battery;
    bool usb_power;
    char layer[12];
    int wpm;
    uint8_t mods;
};

static struct f40_state st;
static lv_color_t cbuf[SCR_W * SCR_H];
static lv_obj_t *canvas;

/* Draw text twice, 1px apart, to get 2px strokes (reads better on the OLED). */
static void draw_bold(int x, int y, int max_w, lv_draw_label_dsc_t *dsc, const char *txt) {
    lv_canvas_draw_text(canvas, x, y, max_w, dsc, txt);
    lv_canvas_draw_text(canvas, x + 1, y, max_w, dsc, txt);
}

static void draw_mod_box(int x, int y, char letter, bool on) {
    lv_draw_rect_dsc_t fg, bg;
    lv_draw_rect_dsc_init(&fg);
    fg.bg_color = COL_FG;
    lv_draw_rect_dsc_init(&bg);
    bg.bg_color = COL_BG;

    lv_canvas_draw_rect(canvas, x, y, 13, 14, &fg);
    if (!on) {
        lv_canvas_draw_rect(canvas, x + 1, y + 1, 11, 12, &bg);
    }

    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.color = on ? COL_BG : COL_FG;
    l.font = &pixel_operator_mono_16;
    l.align = LV_TEXT_ALIGN_LEFT;
    char t[2] = {letter, '\0'};
    draw_bold(x + 3, y + 1, 10, &l, t);
}

static void draw_battery(int x, int y) {
    lv_draw_rect_dsc_t fg, bg;
    lv_draw_rect_dsc_init(&fg);
    fg.bg_color = COL_FG;
    lv_draw_rect_dsc_init(&bg);
    bg.bg_color = COL_BG;

    lv_canvas_draw_rect(canvas, x, y, 22, 10, &fg);
    lv_canvas_draw_rect(canvas, x + 1, y + 1, 20, 8, &bg);
    lv_canvas_draw_rect(canvas, x + 22, y + 3, 2, 4, &fg);

    int bars = (st.battery + 12) / 25;
    if (bars > 4) {
        bars = 4;
    }
    for (int i = 0; i < bars; i++) {
        lv_canvas_draw_rect(canvas, x + 3 + i * 4, y + 2, 3, 6, &fg);
    }
}

static void test_pattern(void) {
    lv_canvas_fill_bg(canvas, COL_BG, LV_OPA_COVER);
    for (int y = 0; y < SCR_H; y++) {
        for (int x = 0; x < 64; x++) {
            bool on = false;
            switch ((y / 8) % 4) {
            case 0:
                on = true;
                break;
            case 1:
                on = ((x + y) % 2) == 0;
                break;
            case 2:
                on = (x % 2) == 0;
                break;
            case 3:
                on = (y % 2) == 0;
                break;
            }
            if (on) {
                cbuf[y * SCR_W + x] = COL_FG;
            }
        }
    }
    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.color = COL_FG;
    l.font = &pixel_operator_mono_16;
    l.align = LV_TEXT_ALIGN_LEFT;
    lv_canvas_draw_text(canvas, 68, 0, 60, &l, "BASE 0");
    lv_canvas_draw_text(canvas, 68, 24, 60, &l, "BASE 24");
    lv_canvas_draw_text(canvas, 68, 48, 60, &l, "BASE 48");
    lv_obj_invalidate(canvas);
}

static void draw(void) {
    if (canvas == NULL) {
        return;
    }
    test_pattern();
}

static void __attribute__((unused)) draw_real(void) {
    if (canvas == NULL) {
        return;
    }

    lv_draw_img_dsc_t img;
    lv_draw_img_dsc_init(&img);

    lv_draw_label_dsc_t lbl;
    lv_draw_label_dsc_init(&lbl);
    lbl.color = COL_FG;
    lbl.font = &pixel_operator_mono_16;
    lbl.align = LV_TEXT_ALIGN_LEFT;

    lv_canvas_fill_bg(canvas, COL_BG, LV_OPA_COVER);

    /* Top row (y 0..15): output icon, profile number, WPM, battery. */
    int icon_w;
    if (st.transport == ZMK_TRANSPORT_USB) {
        lv_canvas_draw_img(canvas, 0, 2, &usb, &img);
        icon_w = usb.header.w;
    } else if (!st.bonded) {
        lv_canvas_draw_img(canvas, 0, 0, &bt_unbonded, &img);
        icon_w = bt_unbonded.header.w;
    } else if (st.connected) {
        lv_canvas_draw_img(canvas, 0, 0, &bt, &img);
        icon_w = bt.header.w;
    } else {
        lv_canvas_draw_img(canvas, 0, 0, &bt_no_signal, &img);
        icon_w = bt_no_signal.header.w;
    }

    char text[16];
    snprintf(text, sizeof(text), "%d", st.profile + 1);
    lv_canvas_draw_text(canvas, icon_w + 3, 1, 12, &lbl, text);

    snprintf(text, sizeof(text), "%3d WPM", st.wpm > 999 ? 999 : st.wpm);
    lv_canvas_draw_text(canvas, 40, 1, 60, &lbl, text);

    if (st.usb_power) {
        lv_canvas_draw_img(canvas, 97, 3, &bolt, &img);
    }
    draw_battery(104, 3);

    /* Middle strip (y 16..47): static 128x32 image. */
    lv_canvas_draw_img(canvas, 0, 16, &static_image, &img);

    /* Bottom row (y 48..63): layer name left, modifiers right. */
    snprintf(text, sizeof(text), "%.8s", st.layer);
    draw_bold(1, 50, 68, &lbl, text);

    for (int i = 0; i < 4; i++) {
        bool on = ((st.mods >> i) & 1) || ((st.mods >> (i + 4)) & 1);
        draw_mod_box(70 + i * 14, 49, mod_letter[i], on);
    }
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

/* ---- Layer ---- */
struct f40_layer_state {
    uint8_t index;
    const char *label;
};

static void layer_cb(struct f40_layer_state s) {
    if (s.label == NULL || s.label[0] == '\0') {
        snprintf(st.layer, sizeof(st.layer), "LAYER %d", s.index);
    } else {
        strncpy(st.layer, s.label, sizeof(st.layer) - 1);
        st.layer[sizeof(st.layer) - 1] = '\0';
        for (int i = 0; st.layer[i] != '\0'; i++) {
            st.layer[i] = toupper((unsigned char)st.layer[i]);
        }
    }
    draw();
}

static struct f40_layer_state layer_get_state(const zmk_event_t *eh) {
    uint8_t index = zmk_keymap_highest_layer_active();
    return (struct f40_layer_state){
        .index = index,
        .label = zmk_keymap_layer_name(zmk_keymap_layer_index_to_id(index)),
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(f40_layer, struct f40_layer_state, layer_cb, layer_get_state)
ZMK_SUBSCRIPTION(f40_layer, zmk_layer_state_changed);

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
    f40_layer_init();
    f40_wpm_init();
    f40_mods_init();

    return screen;
}
