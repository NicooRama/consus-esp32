#include "ui_popup.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ha.h"
#include "ui_cards.h"
#include "ui_entity.h"
#include "ui_home.h"
#include "ui_style.h"

#define SHEET_W 600

typedef enum { CH_NONE, CH_HVAC, CH_FAN, CH_OPTIONS } chips_kind_t;

static struct {
    lv_obj_t *overlay;
    lv_obj_t *sheet;
    int entity;  // -1 = closed
    lv_obj_t *badge, *icon, *name, *state;
    lv_obj_t *slider;        // brightness / position / volume / number / fan speed
    const char *slider_kind; // "brightness", "position", "volume", "value", "percentage"
    lv_obj_t *sw;
    lv_obj_t *target, *info; // climate
    lv_obj_t *chips[2];
    chips_kind_t chips_kind[2];
    int nchips[2];
    lv_obj_t *play_icon;
    lv_obj_t *value, *unit, *chart;
    lv_chart_series_t *ser;
    lv_obj_t *media;
} P = {.entity = -1};

static bool is(const ha_entity_t *e, const char *d)
{
    return e && !strcmp(e->domain, d);
}

static void entity_id(char out[HA_ID_LEN])
{
    ha_lock();
    const ha_entity_t *e = ha_entity(P.entity);
    snprintf(out, HA_ID_LEN, "%s", e ? e->id : "");
    ha_unlock();
}

static void call(const char *service, cJSON *data)
{
    char id[HA_ID_LEN];
    entity_id(id);
    if (id[0]) {
        ha_call(id, service, data);
    } else {
        cJSON_Delete(data);
    }
}

/* ----------------------------------------------------------------------------------------
 * Events
 * ------------------------------------------------------------------------------------- */

static void close_clicked(lv_event_t *ev)
{
    ui_popup_close();
}

static void overlay_clicked(lv_event_t *ev)
{
    if (lv_event_get_target(ev) == P.overlay) {
        ui_popup_close();
    }
}

static void service_clicked(lv_event_t *ev)
{
    call(lv_event_get_user_data(ev), NULL);
}

static void switch_changed(lv_event_t *ev)
{
    call(lv_obj_has_state(P.sw, LV_STATE_CHECKED) ? "turn_on" : "turn_off", NULL);
}

static void slider_released(lv_event_t *ev)
{
    int v = lv_slider_get_value(P.slider);
    cJSON *d = cJSON_CreateObject();
    const char *k = P.slider_kind;
    if (!strcmp(k, "brightness")) {
        if (v == 0) {
            cJSON_Delete(d);
            call("turn_off", NULL);
            return;
        }
        cJSON_AddNumberToObject(d, "brightness_pct", v);
        call("turn_on", d);
    } else if (!strcmp(k, "position")) {
        cJSON_AddNumberToObject(d, "position", v);
        call("set_cover_position", d);
    } else if (!strcmp(k, "volume")) {
        cJSON_AddNumberToObject(d, "volume_level", v / 100.0);
        call("volume_set", d);
    } else if (!strcmp(k, "percentage")) {
        cJSON_AddNumberToObject(d, "percentage", v);
        call("set_percentage", d);
    } else {
        ha_lock();
        const ha_entity_t *e = ha_entity(P.entity);
        float step = e && !isnan(e->step) && e->step > 0 ? e->step : 1;
        float value = (e && !isnan(e->min) ? e->min : 0) + v * step;
        ha_unlock();
        cJSON_AddNumberToObject(d, "value", value);
        call("set_value", d);
    }
}

static void temp_clicked(lv_event_t *ev)
{
    int dir = (int)(intptr_t)lv_event_get_user_data(ev);
    ha_lock();
    const ha_entity_t *e = ha_entity(P.entity);
    float t = e ? e->temp_target : NAN, step = e && !isnan(e->step) && e->step > 0 ? e->step : 0.5f;
    float lo = e && !isnan(e->min) ? e->min : 7, hi = e && !isnan(e->max) ? e->max : 35;
    ha_unlock();
    if (isnan(t)) {
        return;
    }
    t += dir * step;
    t = t < lo ? lo : t > hi ? hi : t;
    cJSON *d = cJSON_CreateObject();
    cJSON_AddNumberToObject(d, "temperature", t);
    call("set_temperature", d);
}

static int chip_options(int which, const ha_entity_t *e, const char **out)
{
    int n = 0;
    if (!e) {
        return 0;
    }
    if (P.chips_kind[which] == CH_FAN) {
        for (int i = 0; i < e->n_fan_modes; i++) {
            out[n++] = e->fan_modes[i];
        }
    } else {
        for (int i = 0; i < e->n_options; i++) {
            out[n++] = e->options[i];
        }
    }
    return n;
}

static void chip_clicked(lv_event_t *ev)
{
    intptr_t code = (intptr_t)lv_obj_get_user_data(lv_event_get_current_target(ev));
    int which = code / 100, i = code % 100;
    const char *list[HA_MAX_OPTIONS];
    char option[HA_OPTION_LEN] = "";
    ha_lock();
    int n = chip_options(which, ha_entity(P.entity), list);
    if (i < n) {
        snprintf(option, sizeof(option), "%s", list[i]);
    }
    ha_unlock();
    if (!option[0]) {
        return;
    }
    cJSON *d = cJSON_CreateObject();
    switch (P.chips_kind[which]) {
    case CH_HVAC:
        cJSON_AddStringToObject(d, "hvac_mode", option);
        call("set_hvac_mode", d);
        break;
    case CH_FAN:
        cJSON_AddStringToObject(d, "fan_mode", option);
        call("set_fan_mode", d);
        break;
    default:
        cJSON_AddStringToObject(d, "option", option);
        call("select_option", d);
        break;
    }
}

/* ----------------------------------------------------------------------------------------
 * Building blocks
 * ------------------------------------------------------------------------------------- */

static lv_obj_t *row(lv_obj_t *parent, lv_flex_align_t main, int gap)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(r, main, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, gap, 0);
    lv_obj_set_style_pad_row(r, gap, 0);
    return r;
}

static lv_obj_t *section_label(lv_obj_t *parent, const char *text)
{
    return ui_kit_label(parent, &font_es_16, COLOR_MUTED, text);
}

static lv_obj_t *action_chip(lv_obj_t *parent, const char *icon, const char *text, const char *service)
{
    lv_obj_t *c = ui_kit_chip(parent, icon, text, service_clicked, (void *)service);
    lv_obj_set_height(c, 52);
    lv_obj_set_flex_grow(c, 1);
    lv_obj_set_style_radius(c, 14, 0);
    lv_obj_set_style_bg_color(c, COLOR_BORDER, LV_STATE_PRESSED);
    return c;
}

static void add_slider(lv_obj_t *parent, const char *kind, int max, lv_color_t color)
{
    P.slider_kind = kind;
    P.slider = ui_kit_slider(parent, 0, max, color, slider_released, NULL);
    lv_obj_set_width(P.slider, LV_PCT(100));
    lv_obj_set_height(P.slider, 48);
}

static void add_chips(lv_obj_t *parent, int which, chips_kind_t kind, const char *title)
{
    if (title) {
        section_label(parent, title);
    }
    P.chips_kind[which] = kind;
    P.chips[which] = row(parent, LV_FLEX_ALIGN_START, 8);
    P.nchips[which] = -1;
}

static void refresh_chips(int which, const ha_entity_t *e)
{
    if (!P.chips[which]) {
        return;
    }
    const char *list[HA_MAX_OPTIONS];
    int n = chip_options(which, e, list);
    bool hvac = P.chips_kind[which] == CH_HVAC;
    if (n != P.nchips[which]) {
        lv_obj_clean(P.chips[which]);
        for (int i = 0; i < n; i++) {
            lv_obj_t *c = ui_kit_chip(P.chips[which], hvac ? ui_hvac_icon(list[i]) : NULL,
                                      hvac ? ui_hvac_label(list[i]) : list[i], chip_clicked, NULL);
            lv_obj_set_height(c, 48);
            lv_obj_set_user_data(c, (void *)(intptr_t)(which * 100 + i));
        }
        P.nchips[which] = n;
    }
    const char *cur = P.chips_kind[which] == CH_FAN ? e->fan_mode : e->state;
    for (int i = 0; i < n; i++) {
        lv_color_t color = COLOR_SWITCH_ON;
        if (hvac) {
            ha_entity_t tmp = *e;
            snprintf(tmp.state, sizeof(tmp.state), "%s", list[i]);
            color = ui_ent_color(&tmp);
        }
        ui_kit_chip_set(lv_obj_get_child(P.chips[which], i), !strcmp(list[i], cur), color);
    }
}

/* ----------------------------------------------------------------------------------------
 * Bodies per domain
 * ------------------------------------------------------------------------------------- */

static void body_climate(lv_obj_t *s, const ha_entity_t *e)
{
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_CENTER, 28);
    ui_kit_round_button(r, "minus", 64, temp_clicked, (void *)(intptr_t)-1);
    P.target = ui_kit_label(r, &font_es_40, COLOR_TEXT, "–");
    lv_obj_set_width(P.target, 150);
    lv_obj_set_style_text_align(P.target, LV_TEXT_ALIGN_CENTER, 0);
    ui_kit_round_button(r, "plus", 64, temp_clicked, (void *)(intptr_t)1);
    P.info = ui_kit_label(s, &font_es_16, COLOR_MUTED, "");
    lv_obj_set_width(P.info, LV_PCT(100));
    lv_obj_set_style_text_align(P.info, LV_TEXT_ALIGN_CENTER, 0);
    add_chips(s, 0, CH_HVAC, "Modo");
    if (e->n_fan_modes > 0) {
        add_chips(s, 1, CH_FAN, "Ventilador");
    }
}

static void body_light(lv_obj_t *s, const ha_entity_t *e)
{
    if (e->dimmable || e->brightness >= 0) {
        section_label(s, "Brillo");
        add_slider(s, "brightness", 100, COLOR_LIGHT_ON);
    }
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_START, 12);
    action_chip(r, "power", "Encender / apagar", "toggle");
}

static void body_toggle(lv_obj_t *s, const ha_entity_t *e)
{
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_SPACE_BETWEEN, 12);
    ui_kit_label(r, &font_es_20, COLOR_TEXT, "Encendido");
    P.sw = ui_kit_switch(r, switch_changed, NULL);
    lv_obj_set_size(P.sw, 64, 36);
    if (is(e, "fan") && e->percentage >= 0) {
        section_label(s, "Velocidad");
        add_slider(s, "percentage", 100, ui_ent_color(e));
    }
}

static void body_cover(lv_obj_t *s, const ha_entity_t *e)
{
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_START, 12);
    action_chip(r, "arrow-up", "Abrir", "open_cover");
    action_chip(r, "stop", "Detener", "stop_cover");
    action_chip(r, "arrow-down", "Cerrar", "close_cover");
    if (e->position >= 0) {
        section_label(s, "Posición");
        add_slider(s, "position", 100, ui_ent_color(e));
    }
}

static void body_media(lv_obj_t *s, const ha_entity_t *e)
{
    P.media = ui_kit_label(s, &font_es_20, COLOR_TEXT, "");
    lv_obj_set_width(P.media, LV_PCT(100));
    ui_kit_one_line(P.media);
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_CENTER, 24);
    lv_obj_t *prev = ui_kit_round_button(r, "skip-previous", 56, service_clicked, "media_previous_track");
    (void)prev;
    lv_obj_t *pp = ui_kit_round_button(r, "play", 72, service_clicked, "media_play_pause");
    P.play_icon = lv_obj_get_child(pp, 0);
    ui_kit_round_button(r, "skip-next", 56, service_clicked, "media_next_track");
    if (e->volume >= 0) {
        section_label(s, "Volumen");
        add_slider(s, "volume", 100, ui_ent_color(e));
    }
    lv_obj_t *r2 = row(s, LV_FLEX_ALIGN_START, 12);
    action_chip(r2, "power", "Encender / apagar", "toggle");
}

static void body_vacuum(lv_obj_t *s)
{
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_START, 12);
    action_chip(r, "play", "Limpiar", "start");
    action_chip(r, "pause", "Pausar", "pause");
    action_chip(r, "home-import-outline", "A la base", "return_to_base");
}

static void body_lock(lv_obj_t *s)
{
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_START, 12);
    action_chip(r, "lock", "Cerrar", "lock");
    action_chip(r, "lock-open-variant", "Abrir", "unlock");
}

static void body_run(lv_obj_t *s, const ha_entity_t *e)
{
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_START, 12);
    bool button = is(e, "button") || is(e, "input_button");
    action_chip(r, button ? "gesture-tap-button" : "play", button ? "Presionar" : "Activar",
                button ? "press" : "turn_on");
}

static void body_value(lv_obj_t *s, const ha_entity_t *e)
{
    lv_obj_t *r = row(s, LV_FLEX_ALIGN_START, 6);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    P.value = ui_kit_label(r, &font_es_40, COLOR_TEXT, "");
    P.unit = ui_kit_label(r, &font_es_20, COLOR_MUTED, "");
    lv_obj_set_style_pad_bottom(P.unit, 6, 0);
    if (is(e, "sensor")) {
        section_label(s, "Últimas 24 horas");
        P.chart = lv_chart_create(s);
        lv_obj_set_size(P.chart, LV_PCT(100), 140);
        lv_chart_set_type(P.chart, LV_CHART_TYPE_LINE);
        lv_chart_set_point_count(P.chart, 24);
        lv_chart_set_div_line_count(P.chart, 3, 0);
        lv_obj_set_style_bg_opa(P.chart, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(P.chart, 0, 0);
        lv_obj_set_style_line_color(P.chart, COLOR_BORDER, LV_PART_MAIN);
        lv_obj_set_style_line_width(P.chart, 3, LV_PART_ITEMS);
        lv_obj_set_style_width(P.chart, 0, LV_PART_INDICATOR);
        lv_obj_set_style_height(P.chart, 0, LV_PART_INDICATOR);
        P.ser = lv_chart_add_series(P.chart, ui_ent_color(e), LV_CHART_AXIS_PRIMARY_Y);
        ha_want_history(e->id);
    }
}

/* ----------------------------------------------------------------------------------------
 * Refresh
 * ------------------------------------------------------------------------------------- */

static void refresh(void)
{
    const ha_entity_t *e = ha_entity(P.entity);
    if (!e) {
        return;
    }
    char text[96], glyph[5], num[16];
    ui_ent_glyph(e, NULL, glyph);
    lv_label_set_text(P.icon, glyph);
    bool on = ui_ent_active(e);
    lv_color_t c = ui_ent_color(e);
    lv_obj_set_style_bg_color(P.badge, on ? lv_color_mix(c, COLOR_CARD, LV_OPA_30) : lv_color_hex(0x232B36), 0);
    lv_obj_set_style_text_color(P.icon, on ? c : COLOR_MUTED, 0);
    lv_label_set_text(P.name, ui_ent_name(e, NULL));
    ui_ent_state_text(e, text, sizeof(text));
    lv_label_set_text(P.state, text);

    if (P.slider && !lv_slider_is_dragged(P.slider)) {
        int v = 0;
        const char *k = P.slider_kind;
        if (!strcmp(k, "brightness")) {
            v = !strcmp(e->state, "on") ? (e->brightness >= 0 ? (e->brightness * 100 + 127) / 255 : 100) : 0;
        } else if (!strcmp(k, "position")) {
            v = e->position;
        } else if (!strcmp(k, "volume")) {
            v = (int)lroundf(e->volume * 100);
        } else if (!strcmp(k, "percentage")) {
            v = !strcmp(e->state, "on") ? e->percentage : 0;
        } else if (!isnan(e->min) && !isnan(e->max)) {
            float step = isnan(e->step) || e->step <= 0 ? 1 : e->step;
            lv_slider_set_range(P.slider, 0, (int32_t)lroundf((e->max - e->min) / step));
            v = (int)lroundf((strtof(e->state, NULL) - e->min) / step);
        }
        lv_slider_set_value(P.slider, v < 0 ? 0 : v, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(P.slider, strcmp(k, "value") ? c : COLOR_SWITCH_ON, LV_PART_INDICATOR);
    }
    if (P.sw) {
        ui_kit_switch_set(P.sw, !strcmp(e->state, "on"), c);
    }
    if (P.target) {
        if (!isnan(e->temp_target)) {
            ui_fmt_num(e->temp_target, 1, num, sizeof(num));
            snprintf(text, sizeof(text), "%s°", num);
        } else {
            snprintf(text, sizeof(text), "–");
        }
        lv_label_set_text(P.target, text);
        lv_obj_set_style_text_color(P.target, on ? c : COLOR_TEXT, 0);
        text[0] = '\0';
        if (!isnan(e->temp_current)) {
            ui_fmt_num(e->temp_current, 1, num, sizeof(num));
            snprintf(text, sizeof(text), "Ahora %s°", num);
        }
        if (!isnan(e->humidity)) {
            ui_fmt_num(e->humidity, 0, num, sizeof(num));
            size_t len = strlen(text);
            snprintf(text + len, sizeof(text) - len, "%sHumedad %s%%", len ? " · " : "", num);
        }
        if (e->virtual_ac) {
            size_t len = strlen(text);
            snprintf(text + len, sizeof(text) - len, "%sAire por infrarrojo", len ? " · " : "");
        }
        lv_label_set_text(P.info, text);
    }
    refresh_chips(0, e);
    refresh_chips(1, e);
    if (P.play_icon) {
        ui_mdi_glyph(!strcmp(e->state, "playing") ? "pause" : "play", glyph);
        lv_label_set_text(P.play_icon, glyph);
    }
    if (P.media) {
        char media[sizeof(e->media_title) + sizeof(e->media_artist) + 8];
        snprintf(media, sizeof(media), "%s%s%s", e->media_title, e->media_artist[0] ? " · " : "", e->media_artist);
        lv_label_set_text(P.media, media);
        if (media[0]) {
            lv_obj_remove_flag(P.media, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(P.media, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (P.value) {
        char unit[16];
        ui_ent_value(e, text, sizeof(text), unit, sizeof(unit));
        lv_label_set_text(P.value, text);
        lv_label_set_text(P.unit, unit);
    }
    if (P.chart) {
        float pts[HA_HISTORY_POINTS];
        int n = ha_history(e->id, pts, 24);
        ui_kit_chart_set(P.chart, P.ser, pts, n);
    }
}

/* ----------------------------------------------------------------------------------------
 * API
 * ------------------------------------------------------------------------------------- */

void ui_popup_init(void)
{
    P.overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(P.overlay);
    lv_obj_set_size(P.overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(P.overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(P.overlay, LV_OPA_60, 0);
    lv_obj_add_flag(P.overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(P.overlay, overlay_clicked, LV_EVENT_CLICKED, NULL);
}

void ui_popup_close(void)
{
    if (!P.overlay) {
        return;
    }
    lv_obj_add_flag(P.overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clean(P.overlay);
    lv_obj_t *overlay = P.overlay;
    memset(&P, 0, sizeof(P));
    P.overlay = overlay;
    P.entity = -1;
}

void ui_popup_open(int entity)
{
    ui_popup_close();
    ha_lock();
    const ha_entity_t *e = ha_entity(entity);
    if (!e || !e->exists) {
        ha_unlock();
        return;
    }
    P.entity = entity;

    lv_obj_t *s = lv_obj_create(P.overlay);
    P.sheet = s;
    lv_obj_set_width(s, SHEET_W);
    lv_obj_set_height(s, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(s, 456, 0);
    lv_obj_center(s);
    lv_obj_set_style_bg_color(s, COLOR_CARD, 0);
    lv_obj_set_style_border_color(s, COLOR_BORDER, 0);
    lv_obj_set_style_radius(s, 20, 0);
    lv_obj_set_style_pad_all(s, 22, 0);
    lv_obj_set_style_pad_row(s, 14, 0);
    lv_obj_set_flex_flow(s, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s, LV_DIR_VER);

    // Header: badge, name + state, close.
    lv_obj_t *head = lv_obj_create(s);
    lv_obj_remove_style_all(head);
    lv_obj_set_size(head, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(head, 14, 0);
    P.badge = lv_obj_create(head);
    lv_obj_remove_style_all(P.badge);
    lv_obj_set_size(P.badge, 52, 52);
    lv_obj_set_style_radius(P.badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(P.badge, LV_OPA_COVER, 0);
    P.icon = ui_kit_label(P.badge, &font_mdi_36, COLOR_MUTED, "");
    lv_obj_center(P.icon);
    lv_obj_t *texts = lv_obj_create(head);
    lv_obj_remove_style_all(texts);
    lv_obj_set_height(texts, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(texts, 1);
    lv_obj_set_flex_flow(texts, LV_FLEX_FLOW_COLUMN);
    P.name = ui_kit_label(texts, &font_es_28, COLOR_TEXT, "");
    lv_obj_set_width(P.name, LV_PCT(100));
    ui_kit_one_line(P.name);
    P.state = ui_kit_label(texts, &font_es_16, COLOR_MUTED, "");
    ui_kit_round_button(head, "close", 44, close_clicked, NULL);

    if (is(e, "climate")) {
        body_climate(s, e);
    } else if (is(e, "light")) {
        body_light(s, e);
    } else if (is(e, "switch") || is(e, "input_boolean") || is(e, "fan") || is(e, "automation")) {
        body_toggle(s, e);
    } else if (is(e, "cover")) {
        body_cover(s, e);
    } else if (is(e, "media_player")) {
        body_media(s, e);
    } else if (is(e, "vacuum")) {
        body_vacuum(s);
    } else if (is(e, "lock")) {
        body_lock(s);
    } else if (ui_ent_runnable(e)) {
        body_run(s, e);
    } else if (is(e, "input_select") || is(e, "select")) {
        add_chips(s, 0, CH_OPTIONS, NULL);
    } else if (is(e, "input_number") || is(e, "number")) {
        body_value(s, e);
        add_slider(s, "value", 100, COLOR_SWITCH_ON);
    } else {
        body_value(s, e);
    }
    refresh();
    ha_unlock();
    lv_obj_remove_flag(P.overlay, LV_OBJ_FLAG_HIDDEN);
}

void ui_popup_refresh(int entity)
{
    if (P.entity < 0 || entity != P.entity) {
        return;
    }
    ha_lock();
    refresh();
    ha_unlock();
}

void ui_popup_refresh_data(void)
{
    if (P.entity < 0 || !P.chart) {
        return;
    }
    ha_lock();
    refresh();
    ha_unlock();
}
