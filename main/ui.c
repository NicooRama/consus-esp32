#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "lvgl_port.h"
#include "io_extension.h"
#include "audio.h"
#include "settings.h"
#include "health.h"

#include "ui_blocks.h"
#include "ui_home.h"
#include "ui_style.h"

#define ORB_SIZE   180
#define MAX_APS    20

static const char *TAG = "ui";

// Main screen
static lv_obj_t *s_main;
static lv_obj_t *s_home;  // Home Assistant tiles (ui_home.c)
static lv_obj_t *s_orb;
static lv_obj_t *s_orb_icon;
static lv_obj_t *s_spinner;
static lv_obj_t *s_status;
static lv_obj_t *s_hint;
static lv_obj_t *s_talk_btn;
static lv_obj_t *s_talk_label;
static lv_obj_t *s_reply;
static lv_obj_t *s_blocks;      // UI blocks of the latest answer, under its text
static char *s_reply_buf;       // answer text streamed so far (markdown)
static size_t s_reply_len, s_reply_cap;
static lv_obj_t *s_net_label;
static lv_obj_t *s_health_dot;    // consus-ai /health, next to the title
static char s_health_detail[160];
static backend_health_t s_health = BACKEND_HEALTH_UNKNOWN;
static lv_obj_t *s_vol_slider;
static lv_obj_t *s_vol_icon;

// WiFi screen
static lv_obj_t *s_wifi;
static lv_obj_t *s_ap_list;
static lv_obj_t *s_scan_btn_label;
static lv_obj_t *s_ssid_ta;
static lv_obj_t *s_pass_ta;
static lv_obj_t *s_wifi_status;
static lv_obj_t *s_kb;

static wifi_ap_record_t s_aps[MAX_APS];
static volatile bool s_scanning;
static voice_state_t s_voice_state = VOICE_IDLE;

/* ----------------------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------------------- */

static lv_obj_t *card(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_set_style_bg_color(c, COLOR_CARD, 0);
    lv_obj_set_style_border_color(c, COLOR_BORDER, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_radius(c, 16, 0);
    lv_obj_set_style_pad_all(c, 18, 0);
    return c;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_color_t color, lv_obj_t **out_label)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, color, 0);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_pad_hor(b, 20, 0);
    lv_obj_set_style_pad_ver(b, 12, 0);
    lv_obj_t *l = label(b, &font_es_20, lv_color_white(), text);
    lv_obj_center(l);
    if (out_label) {
        *out_label = l;
    }
    return b;
}

// The agent answers in markdown for a phone screen; make it readable as plain text.
char *ui_markdown_to_plain(const char *md)
{
    size_t len = strlen(md);
    char *out = malloc(len * 3 + 1);  // "- " can grow to the 3-byte bullet
    if (!out) {
        return NULL;
    }
    char *o = out;
    bool line_start = true;
    for (const char *p = md; *p;) {
        if (line_start) {
            const char *h = p;
            while (*p == '#') {
                p++;
            }
            if (p != h && *p == ' ') {
                p++;
            }
            if ((p[0] == '-' || p[0] == '*') && p[1] == ' ') {
                memcpy(o, "\xE2\x80\xA2 ", 4);  // "• "
                o += 4;
                p += 2;
            }
            line_start = false;
            continue;
        }
        if ((p[0] == '*' && p[1] == '*') || (p[0] == '_' && p[1] == '_')) {
            p += 2;
            continue;
        }
        if (*p == '`') {
            p++;
            continue;
        }
        if (*p == '\n') {
            line_start = true;
        }
        *o++ = *p++;
    }
    *o = '\0';
    return out;
}

/* ----------------------------------------------------------------------------------------
 * Main screen
 * ------------------------------------------------------------------------------------- */

static void talk_clicked(lv_event_t *e)
{
    if (s_voice_state == VOICE_IDLE) {
        voice_start_listening();
    } else {
        voice_cancel();
    }
}

static void open_wifi(lv_event_t *e);

static void open_home(lv_event_t *e)
{
    lv_screen_load_anim(s_home, LV_SCR_LOAD_ANIM_MOVE_LEFT, 200, 0, false);
}

// Tapping the health pill re-checks now and, while idle, explains what's wrong in the hint.
static void health_clicked(lv_event_t *e)
{
    health_check_now();
    if (s_voice_state != VOICE_IDLE) {
        return;
    }
    if (s_health == BACKEND_HEALTH_OK && !s_health_detail[0]) {
        lv_label_set_text(s_hint, "consus-ai funciona bien");
        lv_obj_set_style_text_color(s_hint, COLOR_OK, 0);
    } else if (s_health == BACKEND_HEALTH_UNKNOWN) {
        lv_label_set_text(s_hint, "Verificando consus-ai…");
        lv_obj_set_style_text_color(s_hint, COLOR_MUTED, 0);
    } else {
        lv_label_set_text_fmt(s_hint, "consus-ai: %s", s_health_detail);
        lv_obj_set_style_text_color(s_hint, s_health == BACKEND_HEALTH_DOWN ? COLOR_ERROR : COLOR_THINK, 0);
    }
}

static void home_back(void)
{
    lv_screen_load_anim(s_main, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 200, 0, false);
}

#define VOLUME_STEP 10

static lv_obj_t *s_vol_btn_icon;   // header speaker icon
static lv_obj_t *s_vol_overlay;    // full-screen catcher + popup, hidden until the icon is tapped
static lv_obj_t *s_vol_value;

static const char *volume_symbol(int v)
{
    return v == 0 ? LV_SYMBOL_MUTE : v < 50 ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_VOLUME_MAX;
}

static void volume_apply(int v, bool save)
{
    audio_set_volume(v);
    lv_label_set_text(s_vol_icon, volume_symbol(v));
    lv_label_set_text(s_vol_btn_icon, volume_symbol(v));
    lv_label_set_text_fmt(s_vol_value, "%d%%", v);
    if (save) {
        settings_set_volume(v);  // only on release / tap, not on every drag step
    }
}

static void volume_changed(lv_event_t *e)
{
    volume_apply(lv_slider_get_value(s_vol_slider), lv_event_get_code(e) == LV_EVENT_RELEASED);
}

static void volume_step(lv_event_t *e)
{
    int v = lv_slider_get_value(s_vol_slider) + (int)(intptr_t)lv_event_get_user_data(e);
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    lv_slider_set_value(s_vol_slider, v, LV_ANIM_ON);
    volume_apply(v, true);
}

static void volume_open(lv_event_t *e)
{
    lv_obj_remove_flag(s_vol_overlay, LV_OBJ_FLAG_HIDDEN);
}

static void volume_close(lv_event_t *e)
{
    // Only taps on the dimmed background close it, not taps inside the popup.
    if (lv_event_get_target(e) == s_vol_overlay) {
        lv_obj_add_flag(s_vol_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

#define WAKE_STEP 5
#define BRIGHT_STEP 10

static lv_obj_t *s_bright_slider;
static lv_obj_t *s_bright_value;

void ui_apply_brightness(int b)
{
    b = b < SETTINGS_BRIGHT_MIN ? SETTINGS_BRIGHT_MIN : b > 100 ? 100 : b;
    IO_EXTENSION_Pwm_Output((uint8_t)(100 - b));
}

static void bright_apply(int b, bool save)
{
    ui_apply_brightness(b);
    lv_label_set_text_fmt(s_bright_value, "%d%%", b);
    if (save) {
        settings_set_brightness(b);
    }
}

static void bright_changed(lv_event_t *e)
{
    bright_apply(lv_slider_get_value(s_bright_slider), lv_event_get_code(e) == LV_EVENT_RELEASED);
}

static void bright_step(lv_event_t *e)
{
    int b = lv_slider_get_value(s_bright_slider) + (int)(intptr_t)lv_event_get_user_data(e);
    b = b < SETTINGS_BRIGHT_MIN ? SETTINGS_BRIGHT_MIN : b > 100 ? 100 : b;
    lv_slider_set_value(s_bright_slider, b, LV_ANIM_ON);
    bright_apply(b, true);
}

static lv_obj_t *s_wake_slider;
static lv_obj_t *s_wake_value;

static void wake_apply(int t, bool save)
{
    voice_set_wake_threshold(t);
    lv_label_set_text_fmt(s_wake_value, "%d.%02d", t / 100, t % 100);
    if (save) {
        settings_set_wake_threshold(t);
    }
}

static void wake_changed(lv_event_t *e)
{
    wake_apply(lv_slider_get_value(s_wake_slider), lv_event_get_code(e) == LV_EVENT_RELEASED);
}

static void wake_step(lv_event_t *e)
{
    int t = lv_slider_get_value(s_wake_slider) + (int)(intptr_t)lv_event_get_user_data(e);
    t = t < SETTINGS_WAKE_MIN ? SETTINGS_WAKE_MIN : t > SETTINGS_WAKE_MAX ? SETTINGS_WAKE_MAX : t;
    lv_slider_set_value(s_wake_slider, t, LV_ANIM_ON);
    wake_apply(t, true);
}

static lv_obj_t *icon_button(lv_obj_t *parent, const char *symbol, lv_event_cb_t cb, int step)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 64, 56);
    lv_obj_set_style_bg_color(b, COLOR_BG, 0);
    lv_obj_set_style_border_color(b, COLOR_BORDER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_t *l = label(b, &font_es_28, COLOR_TEXT, symbol);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)(intptr_t)step);
    return b;
}

// [-] ====slider==== [+] row at y inside the popup.
static lv_obj_t *slider_row(lv_obj_t *pop, int y, lv_event_cb_t step_cb, int step, lv_event_cb_t changed_cb,
                            int min, int max, lv_color_t color)
{
    lv_obj_t *minus = icon_button(pop, LV_SYMBOL_MINUS, step_cb, -step);
    lv_obj_align(minus, LV_ALIGN_TOP_LEFT, 0, y);
    lv_obj_t *plus = icon_button(pop, LV_SYMBOL_PLUS, step_cb, step);
    lv_obj_align(plus, LV_ALIGN_TOP_RIGHT, 0, y);

    lv_obj_t *sl = lv_slider_create(pop);
    lv_obj_set_size(sl, 230, 14);
    lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, y + 21);
    lv_obj_set_ext_click_area(sl, 24);  // easier to grab with a finger
    lv_slider_set_range(sl, min, max);
    lv_obj_set_style_bg_color(sl, COLOR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, color, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(sl, changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl, changed_cb, LV_EVENT_RELEASED, NULL);
    return sl;
}

static void separator(lv_obj_t *pop, int y)
{
    lv_obj_t *sep = lv_obj_create(pop);
    lv_obj_remove_style_all(sep);
    lv_obj_set_size(sep, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep, COLOR_BORDER, 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
    lv_obj_align(sep, LV_ALIGN_TOP_LEFT, 0, y);
}

// Popup under the header: volume, screen brightness and the "Jarvis" wake-word threshold.
static void build_volume_popup(void)
{
    s_vol_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_vol_overlay);
    lv_obj_set_size(s_vol_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_vol_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_vol_overlay, LV_OPA_40, 0);
    lv_obj_add_flag(s_vol_overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_vol_overlay, volume_close, LV_EVENT_CLICKED, NULL);

    lv_obj_t *pop = card(s_vol_overlay, 0, 0, 440, 410);
    lv_obj_align(pop, LV_ALIGN_TOP_RIGHT, -12, 62);
    lv_obj_remove_flag(pop, LV_OBJ_FLAG_SCROLLABLE);

    // Volume
    s_vol_icon = label(pop, &font_es_20, COLOR_MUTED, "");
    lv_obj_align(s_vol_icon, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t *title = label(pop, &font_es_20, COLOR_MUTED, "Volumen");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 34, 0);
    s_vol_value = label(pop, &font_es_20, COLOR_TEXT, "");
    lv_obj_align(s_vol_value, LV_ALIGN_TOP_RIGHT, 0, 0);
    s_vol_slider = slider_row(pop, 34, volume_step, VOLUME_STEP, volume_changed, 0, 100, COLOR_SPEAK);

    separator(pop, 106);

    // Screen brightness
    char sun[5] = "";
    ui_mdi_glyph("brightness-6", sun);
    lv_obj_t *bicon = label(pop, &font_mdi_24, COLOR_MUTED, sun);
    lv_obj_align(bicon, LV_ALIGN_TOP_LEFT, 0, 120);
    lv_obj_t *btitle = label(pop, &font_es_20, COLOR_MUTED, "Brillo");
    lv_obj_align(btitle, LV_ALIGN_TOP_LEFT, 34, 122);
    s_bright_value = label(pop, &font_es_20, COLOR_TEXT, "");
    lv_obj_align(s_bright_value, LV_ALIGN_TOP_RIGHT, 0, 122);
    s_bright_slider = slider_row(pop, 156, bright_step, BRIGHT_STEP, bright_changed, SETTINGS_BRIGHT_MIN, 100,
                                 COLOR_LIGHT_ON);

    separator(pop, 228);

    // Wake-word threshold
    lv_obj_t *wtitle = label(pop, &font_es_20, COLOR_MUTED, "Umbral \"Jarvis\"");
    lv_obj_align(wtitle, LV_ALIGN_TOP_LEFT, 0, 244);
    s_wake_value = label(pop, &font_es_20, COLOR_TEXT, "");
    lv_obj_align(s_wake_value, LV_ALIGN_TOP_RIGHT, 0, 244);
    s_wake_slider = slider_row(pop, 278, wake_step, WAKE_STEP, wake_changed, SETTINGS_WAKE_MIN,
                               SETTINGS_WAKE_MAX, COLOR_LISTEN);
    lv_obj_t *hint = label(pop, &font_es_16, COLOR_MUTED, "Más alto: menos activaciones falsas");
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 344);

    int v = settings_get_volume();
    lv_slider_set_value(s_vol_slider, v, LV_ANIM_OFF);
    lv_label_set_text(s_vol_icon, volume_symbol(v));
    lv_label_set_text(s_vol_btn_icon, volume_symbol(v));
    lv_label_set_text_fmt(s_vol_value, "%d%%", v);

    int b = settings_get_brightness();
    lv_slider_set_value(s_bright_slider, b, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_bright_value, "%d%%", b);

    int t = settings_get_wake_threshold();
    lv_slider_set_value(s_wake_slider, t, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_wake_value, "%d.%02d", t / 100, t % 100);
}

static void build_main(void)
{
    s_main = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_main, COLOR_BG, 0);
    lv_obj_remove_flag(s_main, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = label(s_main, &font_es_28, COLOR_TEXT, "Consus");
    lv_obj_set_pos(title, 24, 14);

    // Header, right side: [speaker] [wifi status]. A flex row so the speaker follows the
    // WiFi label as its text changes width.
    lv_obj_t *hdr = lv_obj_create(s_main);
    lv_obj_remove_style_all(hdr);
    // Fixed width: with LV_SIZE_CONTENT the row only measured the WiFi button and pushed the
    // speaker outside its own bounds (clipped, invisible).
    lv_obj_set_size(hdr, 520, 48);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hdr, 4, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_RIGHT, -12, 8);

    lv_obj_t *home_btn = lv_button_create(hdr);
    lv_obj_set_style_bg_opa(home_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(home_btn, 0, 0);
    char home_glyph[5] = "";
    ui_mdi_glyph("home", home_glyph);
    lv_obj_t *home_icon = label(home_btn, &font_mdi_24, COLOR_MUTED, home_glyph);
    lv_obj_center(home_icon);
    lv_obj_add_event_cb(home_btn, open_home, LV_EVENT_CLICKED, NULL);

    lv_obj_t *vol_btn = lv_button_create(hdr);
    lv_obj_set_style_bg_opa(vol_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(vol_btn, 0, 0);
    s_vol_btn_icon = label(vol_btn, &font_es_20, COLOR_MUTED, LV_SYMBOL_VOLUME_MAX);
    lv_obj_add_event_cb(vol_btn, volume_open, LV_EVENT_CLICKED, NULL);

    lv_obj_t *net_btn = lv_button_create(hdr);
    lv_obj_set_style_bg_opa(net_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(net_btn, 0, 0);
    s_net_label = label(net_btn, &font_es_20, COLOR_MUTED, LV_SYMBOL_WIFI "  Conectando…");
    lv_obj_add_event_cb(net_btn, open_wifi, LV_EVENT_CLICKED, NULL);

    // consus-ai health: a colored dot right of the title (green / amber / red). The button
    // around it is just a bigger touch target. Created after the header row so it stays on
    // top where they overlap.
    lv_obj_t *health_btn = lv_button_create(s_main);
    lv_obj_set_style_bg_opa(health_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(health_btn, 0, 0);
    lv_obj_set_style_pad_all(health_btn, 12, 0);
    lv_obj_set_pos(health_btn, 134, 12);  // dot lands ~20 px right of "Consus"
    s_health_dot = lv_obj_create(health_btn);
    lv_obj_remove_style_all(s_health_dot);
    lv_obj_set_size(s_health_dot, 10, 10);
    lv_obj_set_style_radius(s_health_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_health_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_health_dot, COLOR_MUTED, 0);
    lv_obj_remove_flag(s_health_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(health_btn, health_clicked, LV_EVENT_CLICKED, NULL);

    build_volume_popup();

    // Left column: state orb, status and the talk button.
    lv_obj_t *left = lv_obj_create(s_main);
    lv_obj_set_pos(left, 0, 60);
    lv_obj_set_size(left, 330, 420);
    lv_obj_set_style_bg_opa(left, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(left, 0, 0);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);

    s_spinner = lv_spinner_create(left);
    lv_spinner_set_anim_params(s_spinner, 1200, 90);
    lv_obj_set_size(s_spinner, ORB_SIZE + 28, ORB_SIZE + 28);
    lv_obj_align(s_spinner, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_set_style_arc_color(s_spinner, COLOR_THINK, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_spinner, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_spinner, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_add_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);

    s_orb = lv_obj_create(left);
    lv_obj_set_size(s_orb, ORB_SIZE, ORB_SIZE);
    lv_obj_align(s_orb, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_style_radius(s_orb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_orb, 0, 0);
    lv_obj_set_style_bg_color(s_orb, COLOR_IDLE, 0);
    lv_obj_set_style_shadow_width(s_orb, 40, 0);
    lv_obj_set_style_shadow_opa(s_orb, LV_OPA_50, 0);
    lv_obj_set_style_shadow_color(s_orb, COLOR_IDLE, 0);
    lv_obj_remove_flag(s_orb, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_orb_icon = label(s_orb, &font_es_40, lv_color_white(), LV_SYMBOL_AUDIO);
    lv_obj_center(s_orb_icon);

    s_status = label(left, &font_es_28, COLOR_TEXT, "");
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 232);

    s_hint = label(left, &font_es_20, COLOR_MUTED, "");
    lv_obj_set_width(s_hint, 300);
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_hint, LV_ALIGN_TOP_MID, 0, 274);

    s_talk_btn = button(left, LV_SYMBOL_AUDIO "  Hablar", COLOR_IDLE, &s_talk_label);
    lv_obj_align(s_talk_btn, LV_ALIGN_BOTTOM_MID, 0, -16);
    lv_obj_add_event_cb(s_talk_btn, talk_clicked, LV_EVENT_CLICKED, NULL);

    // Right column: the latest answer.
    lv_obj_t *reply_card = card(s_main, 340, 66, 444, 398);
    lv_obj_set_scroll_dir(reply_card, LV_DIR_VER);
    lv_obj_set_flex_flow(reply_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(reply_card, 14, 0);
    s_reply = label(reply_card, &font_es_20, COLOR_MUTED,
                    "Decí «Jarvis» o tocá Hablar, y pedí lo que necesites.\n\n"
                    "Por ejemplo: «¿qué me falta comprar?»");
    lv_obj_set_width(s_reply, lv_pct(100));
    lv_label_set_long_mode(s_reply, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(s_reply, 6, 0);

    s_blocks = lv_obj_create(reply_card);
    lv_obj_remove_style_all(s_blocks);
    lv_obj_set_size(s_blocks, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_blocks, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_blocks, 10, 0);
    lv_obj_remove_flag(s_blocks, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_to_index(s_blocks, 0);  // cards first, the answer's text under them
}

static void apply_voice_state(voice_state_t state)
{
    static const struct {
        const char *status;
        const char *hint;
        const char *icon;
    } texts[] = {
        [VOICE_IDLE] = { "Listo", "Decí «Jarvis» para empezar", LV_SYMBOL_AUDIO },
        [VOICE_LISTENING] = { "Escuchando…", "Hablá; cuando hagas silencio envío el pedido", LV_SYMBOL_AUDIO },
        [VOICE_THINKING] = { "Pensando…", "Consultando a consus-ai", LV_SYMBOL_REFRESH },
        [VOICE_SPEAKING] = { "Respondiendo", "Tocá Cancelar para cortar", LV_SYMBOL_VOLUME_MAX },
    };
    const lv_color_t colors[] = { COLOR_IDLE, COLOR_LISTEN, COLOR_THINK, COLOR_SPEAK };

    s_voice_state = state;
    // "Jarvis" from the Casa screen: come back so the listening state and the answer show.
    if (state != VOICE_IDLE && lv_screen_active() == s_home) {
        home_back();
    }
    lv_obj_set_style_bg_color(s_orb, colors[state], 0);
    lv_obj_set_style_shadow_color(s_orb, colors[state], 0);
    lv_obj_set_style_shadow_spread(s_orb, state == VOICE_IDLE ? 0 : 6, 0);
    lv_label_set_text(s_orb_icon, texts[state].icon);
    lv_label_set_text(s_status, texts[state].status);
    lv_label_set_text(s_hint, texts[state].hint);
    lv_obj_set_style_text_color(s_hint, COLOR_MUTED, 0);

    if (state == VOICE_THINKING) {
        lv_obj_remove_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);
    }

    bool idle = state == VOICE_IDLE;
    lv_label_set_text(s_talk_label, idle ? LV_SYMBOL_AUDIO "  Hablar" : LV_SYMBOL_CLOSE "  Cancelar");
    lv_obj_set_style_bg_color(s_talk_btn, idle ? COLOR_IDLE : lv_color_hex(0x7F1D1D), 0);
}

/* ----------------------------------------------------------------------------------------
 * WiFi screen
 * ------------------------------------------------------------------------------------- */

static void show_keyboard(lv_obj_t *ta)
{
    lv_keyboard_set_textarea(s_kb, ta);
    lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

static void hide_keyboard(void)
{
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_state(s_ssid_ta, LV_STATE_FOCUSED);
    lv_obj_remove_state(s_pass_ta, LV_STATE_FOCUSED);
}

static void ta_event(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target(e);
    if (lv_event_get_code(e) == LV_EVENT_FOCUSED || lv_event_get_code(e) == LV_EVENT_CLICKED) {
        show_keyboard(ta);
    }
}

static void kb_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
        hide_keyboard();
    }
}

static void ap_clicked(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    lv_textarea_set_text(s_ssid_ta, (const char *)s_aps[i].ssid);
    lv_textarea_set_text(s_pass_ta, "");
    if (s_aps[i].authmode == WIFI_AUTH_OPEN) {
        hide_keyboard();
    } else {
        lv_obj_add_state(s_pass_ta, LV_STATE_FOCUSED);
        show_keyboard(s_pass_ta);
    }
}

static void populate_list(int n)
{
    lv_obj_clean(s_ap_list);
    if (n == 0) {
        lv_obj_t *l = label(s_ap_list, &font_es_20, COLOR_MUTED, "No se encontraron redes");
        lv_obj_set_style_pad_all(l, 12, 0);
        return;
    }
    for (int i = 0; i < n; i++) {
        char text[64];
        int bars = s_aps[i].rssi > -55 ? 3 : s_aps[i].rssi > -70 ? 2 : 1;
        snprintf(text, sizeof(text), "%s%s  %s", (const char *)s_aps[i].ssid,
                 s_aps[i].authmode == WIFI_AUTH_OPEN ? "" : "  " LV_SYMBOL_EYE_CLOSE,
                 bars == 3 ? "\u2022\u2022\u2022" : bars == 2 ? "\u2022\u2022" : "\u2022");
        lv_obj_t *b = lv_list_add_button(s_ap_list, LV_SYMBOL_WIFI, text);
        lv_obj_set_style_text_font(b, &font_es_20, 0);
        lv_obj_set_style_bg_color(b, COLOR_CARD, 0);
        lv_obj_set_style_text_color(b, COLOR_TEXT, 0);
        lv_obj_add_event_cb(b, ap_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

static TaskHandle_t s_scan_task;

// Long-lived (stack in PSRAM, internal RAM is scarce); each notification runs one scan.
static void scan_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int n = net_scan(s_aps, MAX_APS);
        if (lvgl_port_lock(-1)) {
            populate_list(n);
            lv_label_set_text(s_scan_btn_label, LV_SYMBOL_REFRESH "  Buscar");
            lvgl_port_unlock();
        }
        s_scanning = false;
    }
}

static void start_scan(void)
{
    if (s_scanning || !s_scan_task) {
        return;
    }
    s_scanning = true;
    lv_label_set_text(s_scan_btn_label, "Buscando…");
    xTaskNotifyGive(s_scan_task);
}

static void scan_clicked(lv_event_t *e)
{
    start_scan();
}

static void connect_clicked(lv_event_t *e)
{
    const char *ssid = lv_textarea_get_text(s_ssid_ta);
    const char *pass = lv_textarea_get_text(s_pass_ta);
    char saved_ssid[SETTINGS_SSID_MAX];
    char saved_pass[SETTINGS_PASS_MAX];
    settings_get_wifi(saved_ssid, saved_pass);
    if (!pass[0] && strcmp(ssid, saved_ssid) == 0) {
        pass = saved_pass;  // same network, password left blank: keep the saved one
    }
    if (!ssid[0]) {
        lv_label_set_text(s_wifi_status, "Elegí una red de la lista");
        lv_obj_set_style_text_color(s_wifi_status, COLOR_ERROR, 0);
        return;
    }
    if (pass[0] && strlen(pass) < 8) {
        lv_label_set_text(s_wifi_status, "La contraseña WPA tiene al menos 8 caracteres");
        lv_obj_set_style_text_color(s_wifi_status, COLOR_ERROR, 0);
        return;
    }
    hide_keyboard();
    net_connect(ssid, pass);
}

static void show_pass_toggled(lv_event_t *e)
{
    lv_obj_t *cb = lv_event_get_target(e);
    lv_textarea_set_password_mode(s_pass_ta, !lv_obj_has_state(cb, LV_STATE_CHECKED));
}

static void back_clicked(lv_event_t *e)
{
    hide_keyboard();
    lv_screen_load_anim(s_main, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 200, 0, false);
}

static void open_wifi(lv_event_t *e)
{
    char ssid[SETTINGS_SSID_MAX];
    char pass[SETTINGS_PASS_MAX];
    settings_get_wifi(ssid, pass);
    lv_textarea_set_text(s_ssid_ta, ssid);
    lv_textarea_set_text(s_pass_ta, "");
    lv_screen_load_anim(s_wifi, LV_SCR_LOAD_ANIM_MOVE_LEFT, 200, 0, false);
    start_scan();
}

static lv_obj_t *field(lv_obj_t *parent, const char *caption, int y, lv_obj_t **out_ta)
{
    lv_obj_t *cap = label(parent, &font_es_20, COLOR_MUTED, caption);
    lv_obj_set_pos(cap, 0, y);
    lv_obj_t *ta = lv_textarea_create(parent);
    lv_textarea_set_one_line(ta, true);
    lv_obj_set_style_text_font(ta, &font_es_20, 0);
    lv_obj_set_size(ta, lv_pct(100), 48);
    lv_obj_set_pos(ta, 0, y + 28);
    lv_obj_add_event_cb(ta, ta_event, LV_EVENT_ALL, NULL);
    *out_ta = ta;
    return ta;
}

static void build_wifi(void)
{
    s_wifi = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_wifi, COLOR_BG, 0);
    lv_obj_remove_flag(s_wifi, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = button(s_wifi, LV_SYMBOL_LEFT "  Volver", COLOR_IDLE, NULL);
    lv_obj_set_pos(back, 12, 8);
    lv_obj_add_event_cb(back, back_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = label(s_wifi, &font_es_28, COLOR_TEXT, "WiFi");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 16);

    lv_obj_t *scan = button(s_wifi, LV_SYMBOL_REFRESH "  Buscar", COLOR_IDLE, &s_scan_btn_label);
    lv_obj_align(scan, LV_ALIGN_TOP_RIGHT, -12, 8);
    lv_obj_add_event_cb(scan, scan_clicked, LV_EVENT_CLICKED, NULL);

    s_ap_list = lv_list_create(s_wifi);
    lv_obj_set_pos(s_ap_list, 12, 70);
    lv_obj_set_size(s_ap_list, 380, 398);
    lv_obj_set_style_bg_color(s_ap_list, COLOR_CARD, 0);
    lv_obj_set_style_border_color(s_ap_list, COLOR_BORDER, 0);
    lv_obj_set_style_radius(s_ap_list, 16, 0);

    lv_obj_t *form = card(s_wifi, 404, 70, 384, 398);
    lv_obj_remove_flag(form, LV_OBJ_FLAG_SCROLLABLE);
    field(form, "Red", 0, &s_ssid_ta);
    field(form, "Contraseña", 86, &s_pass_ta);
    lv_textarea_set_password_mode(s_pass_ta, true);
    lv_textarea_set_placeholder_text(s_pass_ta, "(sin cambios si la dejás vacía)");

    lv_obj_t *show = lv_checkbox_create(form);
    lv_checkbox_set_text(show, "Mostrar contraseña");
    lv_obj_set_style_text_font(show, &font_es_20, 0);
    lv_obj_set_style_text_color(show, COLOR_TEXT, 0);
    lv_obj_set_pos(show, 0, 172);
    lv_obj_add_event_cb(show, show_pass_toggled, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *connect = button(form, LV_SYMBOL_OK "  Conectar", COLOR_SPEAK, NULL);
    lv_obj_set_pos(connect, 0, 214);
    lv_obj_add_event_cb(connect, connect_clicked, LV_EVENT_CLICKED, NULL);

    s_wifi_status = label(form, &font_es_20, COLOR_MUTED, "");
    lv_obj_set_width(s_wifi_status, lv_pct(100));
    lv_label_set_long_mode(s_wifi_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(s_wifi_status, 0, 284);

    s_kb = lv_keyboard_create(s_wifi);
    lv_obj_set_size(s_kb, 800, 220);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(s_kb, &font_es_20, 0);
    lv_obj_add_event_cb(s_kb, kb_event, LV_EVENT_ALL, NULL);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

/* ----------------------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------------------- */

void ui_init(void)
{
    lv_display_t *disp = lv_display_get_default();
    lv_theme_t *theme = lv_theme_default_init(disp, COLOR_SPEAK, COLOR_THINK, true, &font_es_20);
    lv_display_set_theme(disp, theme);

    build_main();
    build_wifi();
    ui_blocks_init();
    s_home = ui_home_create(home_back);
    if (xTaskCreatePinnedToCoreWithCaps(scan_task, "wifi_scan", 4096, NULL, 3, &s_scan_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "could not create the scan task");
    }
    apply_voice_state(VOICE_IDLE);
    lv_screen_load(s_main);
    ESP_LOGI(TAG, "UI ready");
}

void ui_set_voice_state(voice_state_t state)
{
    if (lvgl_port_lock(-1)) {
        apply_voice_state(state);
        lvgl_port_unlock();
    }
}

void ui_set_reply(const char *markdown)
{
    char *plain = ui_markdown_to_plain(markdown);
    if (lvgl_port_lock(-1)) {
        lv_label_set_text(s_reply, plain ? plain : markdown);
        lv_obj_set_style_text_color(s_reply, COLOR_TEXT, 0);
        lv_obj_scroll_to_y(lv_obj_get_parent(s_reply), 0, LV_ANIM_OFF);
        lvgl_port_unlock();
    }
    free(plain);
}

void ui_reply_begin(void)
{
    s_reply_len = 0;
    if (s_reply_buf) {
        s_reply_buf[0] = '\0';
    }
    if (lvgl_port_lock(-1)) {
        lv_label_set_text(s_reply, "");
        lv_obj_set_style_text_color(s_reply, COLOR_TEXT, 0);
        ui_blocks_render(s_blocks, NULL);
        lv_obj_scroll_to_y(lv_obj_get_parent(s_reply), 0, LV_ANIM_OFF);
        lvgl_port_unlock();
    }
}

void ui_reply_append(const char *token)
{
    size_t n = strlen(token);
    if (s_reply_len + n + 1 > s_reply_cap) {
        size_t cap = (s_reply_len + n + 1) * 2;
        char *b = heap_caps_realloc(s_reply_buf, cap, MALLOC_CAP_SPIRAM);
        if (!b) {
            return;
        }
        s_reply_buf = b;
        s_reply_cap = cap;
    }
    memcpy(s_reply_buf + s_reply_len, token, n + 1);
    s_reply_len += n;

    char *plain = ui_markdown_to_plain(s_reply_buf);
    if (lvgl_port_lock(-1)) {
        lv_label_set_text(s_reply, plain ? plain : s_reply_buf);
        lvgl_port_unlock();
    }
    free(plain);
}

void ui_set_blocks(const cJSON *blocks)
{
    if (lvgl_port_lock(-1)) {
        ui_blocks_render(s_blocks, blocks);
        lv_obj_scroll_to_y(lv_obj_get_parent(s_blocks), 0, LV_ANIM_OFF);
        lvgl_port_unlock();
    }
}

void ui_set_phase(const char *text)
{
    if (lvgl_port_lock(-1)) {
        if (s_voice_state == VOICE_THINKING) {
            lv_label_set_text(s_hint, text);
            lv_obj_set_style_text_color(s_hint, COLOR_MUTED, 0);
        }
        lvgl_port_unlock();
    }
}

void ui_set_error(const char *message)
{
    if (lvgl_port_lock(-1)) {
        lv_label_set_text(s_hint, message);
        lv_obj_set_style_text_color(s_hint, COLOR_ERROR, 0);
        lvgl_port_unlock();
    }
}

void ui_set_level(int level_0_100)
{
    if (lvgl_port_lock(-1)) {
        lv_obj_set_style_shadow_spread(s_orb, 4 + level_0_100 / 3, 0);
        lvgl_port_unlock();
    }
}

void ui_set_health(backend_health_t health, const char *detail)
{
    lv_color_t color;
    switch (health) {
    case BACKEND_HEALTH_OK: color = COLOR_OK; break;
    case BACKEND_HEALTH_DEGRADED: color = COLOR_THINK; break;
    case BACKEND_HEALTH_DOWN: color = COLOR_ERROR; break;
    default: color = COLOR_MUTED; break;
    }
    if (lvgl_port_lock(-1)) {
        s_health = health;
        snprintf(s_health_detail, sizeof(s_health_detail), "%s", detail ? detail : "");
        lv_obj_set_style_bg_color(s_health_dot, color, 0);
        lvgl_port_unlock();
    }
}

void ui_set_net(net_state_t state, const char *ssid, const char *detail)
{
    char top[96];
    char status[128];
    lv_color_t color;
    switch (state) {
    case NET_CONNECTED:
        snprintf(top, sizeof(top), LV_SYMBOL_WIFI "  %s", ssid);
        snprintf(status, sizeof(status), "Conectado a %s (%s)", ssid, detail);
        color = COLOR_OK;
        break;
    case NET_CONNECTING:
        snprintf(top, sizeof(top), LV_SYMBOL_WIFI "  Conectando…");
        snprintf(status, sizeof(status), "Conectando a %s…", ssid);
        color = COLOR_MUTED;
        break;
    default:
        snprintf(top, sizeof(top), LV_SYMBOL_WARNING "  Sin WiFi");
        snprintf(status, sizeof(status), "%s (%s)", detail, ssid);
        color = COLOR_ERROR;
        break;
    }
    if (lvgl_port_lock(-1)) {
        lv_label_set_text(s_net_label, top);
        lv_obj_set_style_text_color(s_net_label, state == NET_CONNECTED ? COLOR_MUTED : color, 0);
        lv_label_set_text(s_wifi_status, status);
        lv_obj_set_style_text_color(s_wifi_status, color, 0);
        lvgl_port_unlock();
    }
}
