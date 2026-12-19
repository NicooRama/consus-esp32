#include "ui_home.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl_port.h"
#include "mdi_icons.h"
#include "ui_style.h"

#define TILE_W     182
#define TILE_H     104
#define GRID_PAD   16
#define GRID_GAP   12

static lv_obj_t *s_screen;
static lv_obj_t *s_grid;
static lv_obj_t *s_status;
static void (*s_on_back)(void);

// Per item widgets (NULL for headings / items not shown).
static lv_obj_t *s_tile[HA_MAX_ITEMS];
static lv_obj_t *s_tile_icon[HA_MAX_ITEMS];
static lv_obj_t *s_tile_state[HA_MAX_ITEMS];
static lv_obj_t *s_tile_name[HA_MAX_ITEMS];

// Detail popup (light brightness / vacuum commands)
static lv_obj_t *s_overlay;
static int s_popup_item = -1;
static lv_obj_t *s_popup_state;
static lv_obj_t *s_popup_slider;
static lv_obj_t *s_popup_power_label;

/* ----------------------------------------------------------------------------------------
 * Icons and texts
 * ------------------------------------------------------------------------------------- */

static void utf8(uint32_t cp, char out[5])
{
    if (cp < 0x80) {
        out[0] = cp;
        out[1] = 0;
    } else if (cp < 0x800) {
        out[0] = 0xC0 | (cp >> 6);
        out[1] = 0x80 | (cp & 0x3F);
        out[2] = 0;
    } else if (cp < 0x10000) {
        out[0] = 0xE0 | (cp >> 12);
        out[1] = 0x80 | ((cp >> 6) & 0x3F);
        out[2] = 0x80 | (cp & 0x3F);
        out[3] = 0;
    } else {
        out[0] = 0xF0 | (cp >> 18);
        out[1] = 0x80 | ((cp >> 12) & 0x3F);
        out[2] = 0x80 | ((cp >> 6) & 0x3F);
        out[3] = 0x80 | (cp & 0x3F);
        out[4] = 0;
    }
}

bool ui_mdi_glyph(const char *name, char out[5])
{
    if (!name || !*name) {
        return false;
    }
    if (!strncmp(name, "mdi:", 4)) {
        name += 4;
    }
    for (size_t i = 0; i < sizeof(MDI_ICONS) / sizeof(MDI_ICONS[0]); i++) {
        if (!strcmp(MDI_ICONS[i].name, name)) {
            utf8(MDI_ICONS[i].cp, out);
            return true;
        }
    }
    return false;
}

static bool is_on(const ha_item_t *it)
{
    return !strcmp(it->state, "on") || !strcmp(it->state, "cleaning") || !strcmp(it->state, "returning");
}

static bool unavailable(const ha_item_t *it)
{
    return it->has_state && (!strcmp(it->state, "unavailable") || !strcmp(it->state, "unknown"));
}

static const char *default_icon(const ha_item_t *it)
{
    const char *id = it->entity_id;
    bool on = is_on(it);
    switch (it->kind) {
    case HA_KIND_LIGHT: return on ? "lightbulb" : "lightbulb-outline";
    case HA_KIND_SWITCH:
        if (!strncmp(id, "fan.", 4)) {
            return on ? "fan" : "fan-off";
        }
        return on ? "power-plug" : "power-plug-off";
    case HA_KIND_SCENE:
        if (!strncmp(id, "script.", 7)) {
            return "script-text-play";
        }
        return !strncmp(id, "button.", 7) ? "play" : "palette";
    case HA_KIND_VACUUM: return "robot-vacuum";
    case HA_KIND_SENSOR: break;
    }
    const char *dc = it->device_class;
    if (!strcmp(dc, "battery")) {
        return "battery";
    }
    if (!strcmp(dc, "battery_charging")) {
        return "battery-charging";
    }
    if (!strcmp(dc, "temperature")) {
        return "thermometer";
    }
    if (!strcmp(dc, "humidity")) {
        return "water-percent";
    }
    if (!strcmp(dc, "moisture")) {
        return "water";
    }
    if (!strcmp(dc, "problem")) {
        return on ? "alert-circle" : "check-circle";
    }
    if (!strcmp(dc, "door")) {
        return on ? "door-open" : "door";
    }
    if (!strcmp(dc, "window")) {
        return on ? "window-open" : "window-closed";
    }
    if (!strcmp(dc, "motion") || !strcmp(dc, "occupancy")) {
        return "motion-sensor";
    }
    if (!strcmp(dc, "power") || !strcmp(dc, "energy")) {
        return "flash";
    }
    return !strncmp(id, "binary_sensor.", 14) ? "eye" : "gauge";
}

static void icon_for(const ha_item_t *it, char out[5])
{
    if (ui_mdi_glyph(it->card_icon, out) || ui_mdi_glyph(it->entity_icon, out) ||
        ui_mdi_glyph(default_icon(it), out)) {
        return;
    }
    ui_mdi_glyph("help-circle", out);
}

static const char *display_name(const ha_item_t *it)
{
    return it->name[0] ? it->name : it->friendly[0] ? it->friendly : it->entity_id;
}

static void state_text(const ha_item_t *it, char *out, size_t size)
{
    const char *s = it->state;
    if (!it->has_state) {
        snprintf(out, size, "…");
        return;
    }
    if (unavailable(it)) {
        snprintf(out, size, "No disponible");
        return;
    }
    switch (it->kind) {
    case HA_KIND_LIGHT:
        if (!strcmp(s, "on") && it->brightness > 0) {
            snprintf(out, size, "%d%%", (it->brightness * 100 + 127) / 255);
        } else {
            snprintf(out, size, "%s", strcmp(s, "on") ? "Apagada" : "Encendida");
        }
        return;
    case HA_KIND_SWITCH:
        snprintf(out, size, "%s", strcmp(s, "on") ? "Apagado" : "Encendido");
        return;
    case HA_KIND_SCENE:
        out[0] = '\0';
        return;
    case HA_KIND_VACUUM: {
        static const char *const map[][2] = {
            {"cleaning", "Limpiando"}, {"docked", "En la base"}, {"returning", "Volviendo"},
            {"paused", "En pausa"},    {"idle", "Inactiva"},     {"error", "Error"},
            {"charging", "Cargando"},
        };
        for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
            if (!strcmp(s, map[i][0])) {
                snprintf(out, size, "%s", map[i][1]);
                return;
            }
        }
        break;
    }
    case HA_KIND_SENSOR:
        if (!strncmp(it->entity_id, "binary_sensor.", 14)) {
            bool on = !strcmp(s, "on");
            const char *dc = it->device_class;
            if (!strcmp(dc, "battery_charging")) {
                snprintf(out, size, "%s", on ? "Cargando" : "No carga");
            } else if (!strcmp(dc, "problem")) {
                snprintf(out, size, "%s", on ? "Problema" : "OK");
            } else if (!strcmp(dc, "door") || !strcmp(dc, "window") || !strcmp(dc, "opening")) {
                snprintf(out, size, "%s", on ? "Abierta" : "Cerrada");
            } else {
                snprintf(out, size, "%s", on ? "Sí" : "No");
            }
            return;
        }
        if (it->unit[0]) {
            snprintf(out, size, "%s %s", s, it->unit);
            return;
        }
        break;
    }
    snprintf(out, size, "%s", s);
}

static lv_color_t accent(const ha_item_t *it)
{
    switch (it->kind) {
    case HA_KIND_LIGHT: return COLOR_LIGHT_ON;
    case HA_KIND_VACUUM: return COLOR_VACUUM_ON;
    default: return COLOR_SWITCH_ON;
    }
}

/* ----------------------------------------------------------------------------------------
 * Popup: light brightness, vacuum commands
 * ------------------------------------------------------------------------------------- */

static void popup_close(void)
{
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clean(s_overlay);
    s_popup_item = -1;
    s_popup_state = s_popup_slider = s_popup_power_label = NULL;
}

static void overlay_clicked(lv_event_t *e)
{
    if (lv_event_get_target(e) == s_overlay) {
        popup_close();
    }
}

static void popup_refresh(void)
{
    if (s_popup_item < 0) {
        return;
    }
    ha_lock();
    const ha_item_t *it = ha_item(s_popup_item);
    if (it) {
        char text[48];
        state_text(it, text, sizeof(text));
        if (s_popup_state) {
            lv_label_set_text(s_popup_state, text);
        }
        if (s_popup_slider && !lv_slider_is_dragged(s_popup_slider)) {
            int pct = !strcmp(it->state, "on") ? (it->brightness > 0 ? (it->brightness * 100 + 127) / 255 : 100) : 0;
            lv_slider_set_value(s_popup_slider, pct, LV_ANIM_OFF);
        }
        if (s_popup_power_label) {
            lv_label_set_text(s_popup_power_label, !strcmp(it->state, "on") ? "Apagar" : "Encender");
        }
    }
    ha_unlock();
}

static void brightness_released(lv_event_t *e)
{
    int v = lv_slider_get_value(s_popup_slider);
    ha_call(s_popup_item, v == 0 ? HA_ACT_TURN_OFF : HA_ACT_BRIGHTNESS, v);
}

static void popup_action(lv_event_t *e)
{
    ha_call(s_popup_item, (ha_action_t)(intptr_t)lv_event_get_user_data(e), 0);
}

static lv_obj_t *popup_button(lv_obj_t *parent, const char *icon, const char *text, ha_action_t action,
                              lv_obj_t **out_label)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 60);
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_style_bg_color(b, COLOR_IDLE, 0);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(b, 8, 0);
    char glyph[5];
    if (icon && ui_mdi_glyph(icon, glyph)) {
        lv_obj_t *i = lv_label_create(b);
        lv_obj_set_style_text_font(i, &font_mdi_24, 0);
        lv_label_set_text(i, glyph);
    }
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &font_es_20, 0);
    lv_label_set_text(l, text);
    if (out_label) {
        *out_label = l;
    }
    lv_obj_add_event_cb(b, popup_action, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    return b;
}

static void popup_open(int index)
{
    popup_close();
    ha_lock();
    const ha_item_t *it = ha_item(index);
    if (!it) {
        ha_unlock();
        return;
    }
    ha_kind_t kind = it->kind;
    char name[HA_ID_LEN], glyph[5];
    snprintf(name, sizeof(name), "%s", display_name(it));
    icon_for(it, glyph);
    ha_unlock();

    s_popup_item = index;
    lv_obj_t *pop = lv_obj_create(s_overlay);
    lv_obj_set_size(pop, 520, LV_SIZE_CONTENT);
    lv_obj_center(pop);
    lv_obj_set_style_bg_color(pop, COLOR_CARD, 0);
    lv_obj_set_style_border_color(pop, COLOR_BORDER, 0);
    lv_obj_set_style_radius(pop, 18, 0);
    lv_obj_set_style_pad_all(pop, 22, 0);
    lv_obj_set_style_pad_row(pop, 18, 0);
    lv_obj_set_flex_flow(pop, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(pop, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *head = lv_obj_create(pop);
    lv_obj_remove_style_all(head);
    lv_obj_set_size(head, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_t *icon = lv_label_create(head);
    lv_obj_set_style_text_font(icon, &font_mdi_36, 0);
    lv_obj_set_style_text_color(icon, accent(ha_item(index)), 0);
    lv_label_set_text(icon, glyph);
    lv_obj_t *title = lv_label_create(head);
    lv_obj_set_style_text_font(title, &font_es_28, 0);
    lv_obj_set_style_text_color(title, COLOR_TEXT, 0);
    lv_obj_set_width(title, 330);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text(title, name);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 52, 0);
    s_popup_state = lv_label_create(head);
    lv_obj_set_style_text_font(s_popup_state, &font_es_20, 0);
    lv_obj_set_style_text_color(s_popup_state, COLOR_MUTED, 0);
    lv_obj_align(s_popup_state, LV_ALIGN_RIGHT_MID, 0, 0);

    lv_obj_t *row = lv_obj_create(pop);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 12, 0);

    if (kind == HA_KIND_LIGHT) {
        lv_obj_t *srow = lv_obj_create(pop);
        lv_obj_remove_style_all(srow);
        lv_obj_set_size(srow, LV_PCT(100), 44);
        s_popup_slider = lv_slider_create(srow);
        lv_obj_set_size(s_popup_slider, LV_PCT(94), 16);
        lv_obj_center(s_popup_slider);
        lv_obj_set_ext_click_area(s_popup_slider, 24);
        lv_slider_set_range(s_popup_slider, 0, 100);
        lv_obj_set_style_bg_color(s_popup_slider, COLOR_BORDER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_popup_slider, COLOR_LIGHT_ON, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(s_popup_slider, COLOR_TEXT, LV_PART_KNOB);
        lv_obj_set_style_pad_all(s_popup_slider, 8, LV_PART_KNOB);
        lv_obj_add_event_cb(s_popup_slider, brightness_released, LV_EVENT_RELEASED, NULL);
        lv_obj_move_to_index(srow, 1);
        popup_button(row, "power", "Apagar", HA_ACT_TOGGLE, &s_popup_power_label);
    } else if (kind == HA_KIND_VACUUM) {
        popup_button(row, "play", "Limpiar", HA_ACT_VACUUM_START, NULL);
        popup_button(row, "pause", "Pausar", HA_ACT_VACUUM_PAUSE, NULL);
        popup_button(row, "home-import-outline", "A la base", HA_ACT_VACUUM_HOME, NULL);
    }

    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    popup_refresh();
}

/* ----------------------------------------------------------------------------------------
 * Tiles
 * ------------------------------------------------------------------------------------- */

static void flash_done(lv_timer_t *t)
{
    lv_obj_t *tile = lv_timer_get_user_data(t);
    lv_obj_set_style_bg_color(tile, COLOR_CARD, 0);
    lv_obj_set_style_border_color(tile, COLOR_BORDER, 0);
}

static void tile_clicked(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    ha_lock();
    const ha_item_t *it = ha_item(index);
    ha_kind_t kind = it ? it->kind : HA_KIND_SENSOR;
    ha_unlock();

    switch (kind) {
    case HA_KIND_LIGHT:
    case HA_KIND_SWITCH: ha_call(index, HA_ACT_TOGGLE, 0); break;
    case HA_KIND_SCENE: {
        ha_call(index, HA_ACT_RUN, 0);
        lv_obj_t *tile = s_tile[index];
        lv_obj_set_style_bg_color(tile, lv_color_mix(COLOR_SWITCH_ON, COLOR_CARD, LV_OPA_40), 0);
        lv_obj_set_style_border_color(tile, COLOR_SWITCH_ON, 0);
        lv_timer_t *t = lv_timer_create(flash_done, 500, tile);
        lv_timer_set_repeat_count(t, 1);
        break;
    }
    case HA_KIND_VACUUM: popup_open(index); break;
    case HA_KIND_SENSOR: break;
    }
}

static void tile_long_pressed(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    ha_lock();
    const ha_item_t *it = ha_item(index);
    bool light = it && it->kind == HA_KIND_LIGHT;
    ha_unlock();
    if (light) {
        popup_open(index);
    }
}

static void refresh_tile(int i)
{
    if (!s_tile[i]) {
        return;
    }
    const ha_item_t *it = ha_item(i);
    char glyph[5], text[48];
    icon_for(it, glyph);
    lv_label_set_text(s_tile_icon[i], glyph);
    lv_label_set_text(s_tile_name[i], display_name(it));
    if (it->hide_state) {
        text[0] = '\0';
    } else {
        state_text(it, text, sizeof(text));
    }
    lv_label_set_text(s_tile_state[i], text);

    bool on = it->kind != HA_KIND_SENSOR && it->kind != HA_KIND_SCENE && is_on(it);
    lv_color_t c = accent(it);
    lv_obj_set_style_text_color(s_tile_icon[i], on ? c : unavailable(it) ? COLOR_IDLE : COLOR_MUTED, 0);
    lv_obj_set_style_bg_color(s_tile[i], on ? lv_color_mix(c, COLOR_CARD, LV_OPA_20) : COLOR_CARD, 0);
    lv_obj_set_style_border_color(s_tile[i], on ? lv_color_mix(c, COLOR_CARD, LV_OPA_60) : COLOR_BORDER, 0);
    lv_obj_set_style_text_color(s_tile_name[i], unavailable(it) ? COLOR_MUTED : COLOR_TEXT, 0);
}

static void add_heading(const ha_item_t *it)
{
    lv_obj_t *row = lv_obj_create(s_grid);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(row, it->room ? 6 : 2, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);

    char glyph[5];
    if (ui_mdi_glyph(it->card_icon, glyph)) {
        lv_obj_t *icon = lv_label_create(row);
        lv_obj_set_style_text_font(icon, it->room ? &font_mdi_36 : &font_mdi_24, 0);
        lv_obj_set_style_text_color(icon, COLOR_MUTED, 0);
        lv_label_set_text(icon, glyph);
    }
    lv_obj_t *l = lv_label_create(row);
    lv_obj_set_style_text_font(l, it->room ? &font_es_28 : &font_es_20, 0);
    lv_obj_set_style_text_color(l, it->room ? COLOR_TEXT : COLOR_MUTED, 0);
    lv_label_set_text(l, it->name);
}

static void add_tile(int i, const ha_item_t *it)
{
    lv_obj_t *t = lv_obj_create(s_grid);
    lv_obj_set_size(t, TILE_W, TILE_H);
    lv_obj_set_style_bg_color(t, COLOR_CARD, 0);
    lv_obj_set_style_border_color(t, COLOR_BORDER, 0);
    lv_obj_set_style_border_width(t, 1, 0);
    lv_obj_set_style_radius(t, 14, 0);
    lv_obj_set_style_pad_all(t, 12, 0);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(t, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    if (it->kind != HA_KIND_SENSOR) {
        lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(t, COLOR_BORDER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(t, tile_clicked, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(t, tile_long_pressed, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);
    } else {
        lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);
    }

    s_tile_icon[i] = lv_label_create(t);
    lv_obj_set_style_text_font(s_tile_icon[i], &font_mdi_36, 0);
    lv_obj_align(s_tile_icon[i], LV_ALIGN_TOP_LEFT, 0, -4);

    s_tile_state[i] = lv_label_create(t);
    lv_obj_set_style_text_font(s_tile_state[i], &font_es_20, 0);
    lv_obj_set_style_text_color(s_tile_state[i], COLOR_MUTED, 0);
    lv_obj_set_width(s_tile_state[i], TILE_W - 24 - 46);
    lv_obj_set_style_text_align(s_tile_state[i], LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_tile_state[i], LV_LABEL_LONG_DOT);
    lv_obj_align(s_tile_state[i], LV_ALIGN_TOP_RIGHT, 0, 4);

    s_tile_name[i] = lv_label_create(t);
    lv_obj_set_style_text_font(s_tile_name[i], &font_es_20, 0);
    lv_obj_set_width(s_tile_name[i], TILE_W - 24);
    lv_label_set_long_mode(s_tile_name[i], LV_LABEL_LONG_DOT);
    lv_obj_align(s_tile_name[i], LV_ALIGN_BOTTOM_LEFT, 0, 0);

    s_tile[i] = t;
    refresh_tile(i);
}

static void rebuild(void)
{
    popup_close();
    lv_obj_clean(s_grid);
    memset(s_tile, 0, sizeof(s_tile));

    ha_lock();
    int n = ha_item_count();
    for (int i = 0; i < n; i++) {
        const ha_item_t *it = ha_item(i);
        if (it->type == HA_ITEM_HEADING) {
            add_heading(it);
        } else {
            add_tile(i, it);
        }
    }
    ha_unlock();
    if (n == 0) {
        lv_obj_t *l = lv_label_create(s_grid);
        lv_obj_set_style_text_font(l, &font_es_20, 0);
        lv_obj_set_style_text_color(l, COLOR_MUTED, 0);
        lv_label_set_text(l, "El dashboard «" HA_DASHBOARD "» no tiene entidades que pueda mostrar.");
    }
}

/* ----------------------------------------------------------------------------------------
 * Screen
 * ------------------------------------------------------------------------------------- */

static void back_clicked(lv_event_t *e)
{
    popup_close();
    if (s_on_back) {
        s_on_back();
    }
}

lv_obj_t *ui_home_create(void (*on_back)(void))
{
    s_on_back = on_back;
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, COLOR_BG, 0);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_button_create(s_screen);
    lv_obj_set_style_bg_opa(back, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_set_pos(back, 8, 8);
    lv_obj_t *bl = lv_label_create(back);
    lv_obj_set_style_text_font(bl, &font_es_28, 0);
    lv_obj_set_style_text_color(bl, COLOR_TEXT, 0);
    lv_label_set_text(bl, LV_SYMBOL_LEFT "  Casa");
    lv_obj_add_event_cb(back, back_clicked, LV_EVENT_CLICKED, NULL);

    s_status = lv_label_create(s_screen);
    lv_obj_set_style_text_font(s_status, &font_es_20, 0);
    lv_obj_set_style_text_color(s_status, COLOR_MUTED, 0);
    lv_label_set_text(s_status, "Esperando WiFi…");
    lv_obj_align(s_status, LV_ALIGN_TOP_RIGHT, -24, 22);

    s_grid = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_grid);
    lv_obj_set_pos(s_grid, 0, 64);
    lv_obj_set_size(s_grid, 800, 480 - 64);
    lv_obj_set_style_pad_hor(s_grid, GRID_PAD, 0);
    lv_obj_set_style_pad_bottom(s_grid, GRID_PAD, 0);
    lv_obj_set_style_pad_column(s_grid, GRID_GAP, 0);
    lv_obj_set_style_pad_row(s_grid, GRID_GAP, 0);
    lv_obj_set_flex_flow(s_grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_scroll_dir(s_grid, LV_DIR_VER);
    lv_obj_add_flag(s_grid, LV_OBJ_FLAG_SCROLLABLE);

    s_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_overlay);
    lv_obj_set_size(s_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_50, 0);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_overlay, overlay_clicked, LV_EVENT_CLICKED, NULL);

    rebuild();
    return s_screen;
}

void ui_home_on_layout(void)
{
    if (lvgl_port_lock(-1)) {
        rebuild();
        lvgl_port_unlock();
    }
}

void ui_home_on_item(int index)
{
    if (index < 0 || index >= HA_MAX_ITEMS) {
        return;
    }
    if (lvgl_port_lock(-1)) {
        ha_lock();
        refresh_tile(index);
        ha_unlock();
        if (index == s_popup_item) {
            popup_refresh();
        }
        lvgl_port_unlock();
    }
}

void ui_home_on_status(ha_status_t status, const char *detail)
{
    const char *text = "";
    lv_color_t color = COLOR_MUTED;
    switch (status) {
    case HA_OFFLINE: text = "Esperando WiFi…"; break;
    case HA_CONNECTING: text = "Conectando…"; break;
    case HA_CONNECTED: text = LV_SYMBOL_OK "  Conectado"; color = COLOR_OK; break;
    case HA_ERROR: text = detail ? detail : "Error"; color = COLOR_ERROR; break;
    }
    if (lvgl_port_lock(-1)) {
        lv_label_set_text(s_status, text);
        lv_obj_set_style_text_color(s_status, color, 0);
        lvgl_port_unlock();
    }
}
