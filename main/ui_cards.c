#include "ui_cards.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "ha.h"
#include "ui.h"
#include "ui_entity.h"
#include "ui_home.h"
#include "ui_style.h"

#define SURFACE     lv_color_hex(0x232B36)  // inactive icon badge, chip, slider track
#define MAX_BINDS   384
#define MAX_SERIES  4
#define COLOR_GREEN  lv_color_hex(0x34D399)
#define COLOR_YELLOW lv_color_hex(0xFBBF24)
#define COLOR_RED    lv_color_hex(0xF87171)

static const uint32_t SERIES_COLORS[MAX_SERIES] = {0x38BDF8, 0xF5B544, 0xA78BFA, 0x34D399};

typedef enum {
    B_TILE,      // icon badge + name + state
    B_BUTTON,    // big icon + name (+ state)
    B_ENTITY,    // name + big value (+ sparkline)
    B_ROW,       // entities card row: badge, name, switch / button / state
    B_GLANCE,    // glance item / heading badge: icon + state
    B_GAUGE,
    B_F_BRIGHT,  // tile features
    B_F_TEMP,
    B_F_MODES,   // hvac modes / fan modes / select options: chips
    B_F_FAN,
    B_F_TOGGLE,
    B_F_NUMBER,
    B_F_COVERPOS,
    B_F_MEDIA,
    B_MARKDOWN,
    B_HISTORY,
    B_COND,
    B_STATIC,    // holds the entity for plain buttons; nothing to refresh
} bind_kind_t;

typedef enum { CHIPS_HVAC, CHIPS_FAN, CHIPS_OPTIONS } chips_t;

typedef struct {
    bind_kind_t kind;
    int entity;                       // -1 = none
    lv_obj_t *obj, *badge, *icon, *name, *state, *ctrl, *extra;
    cJSON *tap, *icon_tap, *hold;     // copies of the card's actions (the dashboard may be replaced)
    char name_ov[HA_NAME_LEN];
    char icon_ov[40];
    bool hide_state;
    bool with_state;
    // gauge
    float gmin, gmax;
    cJSON *severity;
    // chips
    chips_t chips;
    cJSON *only;                      // feature's own list of modes, may be NULL
    int nchips;
    // markdown
    char *text;
    // history / sparkline
    lv_chart_series_t *ser[MAX_SERIES];
    char ids[MAX_SERIES][HA_ID_LEN];
    lv_obj_t *legend[MAX_SERIES];
    int nser;
    // conditional
    cJSON *conditions;
} bind_t;

static bind_t **s_binds;
static int s_nbinds;

/* ----------------------------------------------------------------------------------------
 * Kit
 * ------------------------------------------------------------------------------------- */

lv_obj_t *ui_kit_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text ? text : "");
    return l;
}

void ui_kit_one_line(lv_obj_t *label)
{
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_height(label, lv_font_get_line_height(lv_obj_get_style_text_font(label, LV_PART_MAIN)));
}

lv_obj_t *ui_kit_icon(lv_obj_t *parent, const lv_font_t *font, const char *mdi_name, lv_color_t color)
{
    char glyph[5] = "";
    ui_mdi_glyph(mdi_name, glyph);
    return ui_kit_label(parent, font, color, glyph);
}

static void plain(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

// Layout container: not clickable, so a touch on it (or its labels) goes to the card below.
static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    plain(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *frame(lv_obj_t *parent)
{
    lv_obj_t *f = lv_obj_create(parent);
    lv_obj_set_style_bg_color(f, COLOR_CARD, 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(f, COLOR_BORDER, 0);
    lv_obj_set_style_border_width(f, 1, 0);
    lv_obj_set_style_radius(f, 14, 0);
    lv_obj_set_style_pad_all(f, 0, 0);
    lv_obj_set_style_shadow_width(f, 0, 0);
    lv_obj_remove_flag(f, LV_OBJ_FLAG_SCROLLABLE);
    return f;
}

static void flex(lv_obj_t *o, lv_flex_flow_t flow, lv_flex_align_t main, lv_flex_align_t cross, int gap)
{
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_flex_align(o, main, cross, cross);
    lv_obj_set_style_pad_row(o, gap, 0);
    lv_obj_set_style_pad_column(o, gap, 0);
}

static lv_obj_t *badge(lv_obj_t *parent, int size, lv_obj_t **icon)
{
    lv_obj_t *b = box(parent);
    lv_obj_set_size(b, size, size);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, SURFACE, 0);
    *icon = ui_kit_label(b, &font_mdi_24, COLOR_MUTED, "");
    lv_obj_center(*icon);
    return b;
}

lv_obj_t *ui_kit_round_button(lv_obj_t *parent, const char *mdi_name, int size, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, size, size);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, SURFACE, 0);
    lv_obj_set_style_bg_color(b, COLOR_BORDER, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_t *i = ui_kit_icon(b, size >= 56 ? &font_mdi_36 : &font_mdi_24, mdi_name, COLOR_TEXT);
    lv_obj_center(i);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    return b;
}

lv_obj_t *ui_kit_chip(lv_obj_t *parent, const char *mdi_name, const char *text, lv_event_cb_t cb, void *user)
{
    lv_obj_t *c = lv_button_create(parent);
    lv_obj_set_height(c, 40);
    lv_obj_set_width(c, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(c, 20, 0);
    lv_obj_set_style_pad_hor(c, text && text[0] ? 14 : 10, 0);
    lv_obj_set_style_pad_ver(c, 0, 0);
    lv_obj_set_style_shadow_width(c, 0, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    flex(c, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, 6);
    if (mdi_name) {
        ui_kit_icon(c, &font_mdi_24, mdi_name, COLOR_TEXT);
    }
    if (text && text[0]) {
        ui_kit_label(c, &font_es_16, COLOR_TEXT, text);
    }
    lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, user);
    ui_kit_chip_set(c, false, COLOR_MUTED);
    return c;
}

void ui_kit_chip_set(lv_obj_t *chip, bool selected, lv_color_t color)
{
    lv_obj_set_style_bg_color(chip, selected ? lv_color_mix(color, COLOR_CARD, LV_OPA_40) : SURFACE, 0);
    lv_obj_set_style_border_color(chip, selected ? color : SURFACE, 0);
}

lv_obj_t *ui_kit_slider(lv_obj_t *parent, int min, int max, lv_color_t color, lv_event_cb_t released, void *user)
{
    // A thick bar you drag anywhere, like consus-ha's sliders (no knob).
    lv_obj_t *s = lv_slider_create(parent);
    lv_slider_set_range(s, min, max);
    lv_obj_set_height(s, 40);
    lv_obj_set_style_radius(s, 12, LV_PART_MAIN);
    lv_obj_set_style_radius(s, 12, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, SURFACE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, color, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(s, 0, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s, 10);
    lv_obj_add_event_cb(s, released, LV_EVENT_RELEASED, user);
    return s;
}

lv_obj_t *ui_kit_switch(lv_obj_t *parent, lv_event_cb_t changed, void *user)
{
    lv_obj_t *sw = lv_switch_create(parent);
    lv_obj_set_size(sw, 52, 30);
    lv_obj_set_style_bg_color(sw, SURFACE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_ext_click_area(sw, 12);
    lv_obj_add_event_cb(sw, changed, LV_EVENT_VALUE_CHANGED, user);
    return sw;
}

void ui_kit_switch_set(lv_obj_t *sw, bool on, lv_color_t color)
{
    lv_obj_set_style_bg_color(sw, color, LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(sw, LV_STATE_CHECKED);
    }
}

static lv_obj_t *chart(lv_obj_t *parent, int height)
{
    lv_obj_t *c = lv_chart_create(parent);
    lv_obj_set_size(c, LV_PCT(100), height);
    lv_chart_set_type(c, LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(c, 3, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_pad_all(c, 2, 0);
    lv_obj_set_style_line_color(c, COLOR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_line_width(c, 3, LV_PART_ITEMS);
    lv_obj_set_style_width(c, 0, LV_PART_INDICATOR);  // no point markers
    lv_obj_set_style_height(c, 0, LV_PART_INDICATOR);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
    return c;
}

// Fills the series with pts (x10 fixed point), resampled to the chart's point count.
static void chart_fill(lv_obj_t *c, lv_chart_series_t *ser, const float *pts, int n)
{
    int count = lv_chart_get_point_count(c);
    for (int i = 0; i < count; i++) {
        int32_t v = LV_CHART_POINT_NONE;
        if (n > 0) {
            int src = n == 1 ? 0 : i * (n - 1) / (count > 1 ? count - 1 : 1);
            v = (int32_t)lroundf(pts[src] * 10);
        }
        lv_chart_set_value_by_id(c, ser, i, v);
    }
}

static void chart_range(lv_obj_t *c, float lo, float hi)
{
    if (!(hi > lo)) {
        hi = lo + 1;
    }
    float pad = (hi - lo) * 0.1f;
    lv_chart_set_range(c, LV_CHART_AXIS_PRIMARY_Y, (int32_t)floorf((lo - pad) * 10), (int32_t)ceilf((hi + pad) * 10));
}

void ui_kit_chart_set(lv_obj_t *c, lv_chart_series_t *ser, const float *pts, int n)
{
    float lo = INFINITY, hi = -INFINITY;
    for (int i = 0; i < n; i++) {
        lo = fminf(lo, pts[i]);
        hi = fmaxf(hi, pts[i]);
    }
    if (n) {
        chart_range(c, lo, hi);
    }
    chart_fill(c, ser, pts, n);
    lv_chart_refresh(c);
}

/* ----------------------------------------------------------------------------------------
 * Bindings
 * ------------------------------------------------------------------------------------- */

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static bool flag_of(const cJSON *o, const char *key, bool def)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : def;
}

static float float_of(const cJSON *o, const char *key, float def)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsNumber(v) ? (float)v->valuedouble : def;
}

static cJSON *dup(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return v ? cJSON_Duplicate(v, true) : NULL;
}

static bind_t *bind_new(bind_kind_t kind, const char *entity_id, lv_obj_t *obj)
{
    if (!s_binds) {
        s_binds = heap_caps_calloc(MAX_BINDS, sizeof(bind_t *), MALLOC_CAP_SPIRAM);
    }
    if (!s_binds || s_nbinds == MAX_BINDS) {
        return NULL;
    }
    bind_t *b = heap_caps_calloc(1, sizeof(bind_t), MALLOC_CAP_SPIRAM);
    if (!b) {
        return NULL;
    }
    b->kind = kind;
    b->entity = ha_entity_find(entity_id);
    b->obj = obj;
    s_binds[s_nbinds++] = b;
    return b;
}

void ui_cards_clear(void)
{
    for (int i = 0; i < s_nbinds; i++) {
        bind_t *b = s_binds[i];
        cJSON_Delete(b->tap);
        cJSON_Delete(b->icon_tap);
        cJSON_Delete(b->hold);
        cJSON_Delete(b->severity);
        cJSON_Delete(b->only);
        cJSON_Delete(b->conditions);
        free(b->text);
        free(b);
    }
    s_nbinds = 0;
}

static const ha_entity_t *ent(const bind_t *b)
{
    return ha_entity(b->entity);
}

static char *entity_id_copy(const bind_t *b, char out[HA_ID_LEN])
{
    ha_lock();
    const ha_entity_t *e = ent(b);
    snprintf(out, HA_ID_LEN, "%s", e ? e->id : "");
    ha_unlock();
    return out;
}

/* ----------------------------------------------------------------------------------------
 * Refresh (ha_lock held)
 * ------------------------------------------------------------------------------------- */

static void set_badge(bind_t *b, const ha_entity_t *e)
{
    char glyph[5];
    ui_ent_glyph(e, b->icon_ov, glyph);
    lv_label_set_text(b->icon, glyph);
    bool on = ui_ent_active(e);
    lv_color_t c = ui_ent_color(e);
    if (b->badge) {
        lv_obj_set_style_bg_color(b->badge, on ? lv_color_mix(c, COLOR_CARD, LV_OPA_30) : SURFACE, 0);
    }
    lv_obj_set_style_text_color(b->icon, on ? c : ui_ent_unavailable(e) ? COLOR_IDLE : COLOR_MUTED, 0);
}

static void refresh_tile(bind_t *b, const ha_entity_t *e)
{
    char text[64];
    set_badge(b, e);
    lv_label_set_text(b->name, e ? ui_ent_name(e, b->name_ov) : (b->name_ov[0] ? b->name_ov : "?"));
    lv_obj_set_style_text_color(b->name, ui_ent_unavailable(e) && e && e->has_state ? COLOR_MUTED : COLOR_TEXT, 0);
    if (b->state) {
        ui_ent_state_text(e, text, sizeof(text));
        lv_label_set_text(b->state, text);
    }
    bool on = ui_ent_active(e);
    lv_obj_set_style_border_color(b->obj, on ? lv_color_mix(ui_ent_color(e), COLOR_CARD, LV_OPA_50) : COLOR_BORDER, 0);
}

static void refresh_row(bind_t *b, const ha_entity_t *e)
{
    char text[64];
    set_badge(b, e);
    lv_label_set_text(b->name, ui_ent_name(e, b->name_ov));
    if (b->ctrl && lv_obj_check_type(b->ctrl, &lv_switch_class)) {
        ui_kit_switch_set(b->ctrl, e && !strcmp(e->state, "on"), ui_ent_color(e));
        if (ui_ent_unavailable(e)) {
            lv_obj_add_state(b->ctrl, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(b->ctrl, LV_STATE_DISABLED);
        }
    }
    if (b->state) {
        ui_ent_state_text(e, text, sizeof(text));
        lv_label_set_text(b->state, text);
    }
}

static void refresh_glance(bind_t *b, const ha_entity_t *e)
{
    char text[64];
    char glyph[5];
    ui_ent_glyph(e, b->icon_ov, glyph);
    lv_label_set_text(b->icon, glyph);
    bool on = ui_ent_active(e);
    lv_obj_set_style_text_color(b->icon, on ? ui_ent_color(e) : COLOR_MUTED, 0);
    if (b->name) {
        lv_label_set_text(b->name, ui_ent_name(e, b->name_ov));
    }
    if (b->state) {
        ui_ent_state_text(e, text, sizeof(text));
        lv_label_set_text(b->state, text);
    }
}

static void refresh_entity_card(bind_t *b, const ha_entity_t *e)
{
    char value[48], unit[16];
    char glyph[5];
    ui_ent_glyph(e, b->icon_ov, glyph);
    lv_label_set_text(b->icon, glyph);
    lv_obj_set_style_text_color(b->icon, ui_ent_active(e) ? ui_ent_color(e) : COLOR_MUTED, 0);
    lv_label_set_text(b->name, ui_ent_name(e, b->name_ov));
    ui_ent_value(e, value, sizeof(value), unit, sizeof(unit));
    lv_label_set_text(b->state, value);
    lv_label_set_text(b->extra, unit);
}

static void refresh_button(bind_t *b, const ha_entity_t *e)
{
    char text[64], glyph[5];
    ui_ent_glyph(e, b->icon_ov, glyph);
    lv_label_set_text(b->icon, glyph);
    bool on = ui_ent_active(e);
    lv_obj_set_style_text_color(b->icon, on ? ui_ent_color(e) : COLOR_MUTED, 0);
    if (b->name) {
        lv_label_set_text(b->name, ui_ent_name(e, b->name_ov));
    }
    if (b->state) {
        ui_ent_state_text(e, text, sizeof(text));
        lv_label_set_text(b->state, text);
    }
}

static lv_color_t severity_color(const bind_t *b, float v)
{
    const cJSON *sev = b->severity;
    if (cJSON_IsArray(sev)) {  // segments: [{from, color}]
        lv_color_t c = COLOR_SWITCH_ON;
        const cJSON *seg;
        cJSON_ArrayForEach(seg, sev)
        {
            const char *col = str_of(seg, "color");
            if (v >= float_of(seg, "from", -INFINITY) && col && col[0] == '#') {
                c = lv_color_hex(strtoul(col + 1, NULL, 16));
            }
        }
        return c;
    }
    if (cJSON_IsObject(sev)) {
        float g = float_of(sev, "green", NAN), y = float_of(sev, "yellow", NAN), r = float_of(sev, "red", NAN);
        // Highest threshold reached wins, whatever order they're in.
        float best = -INFINITY;
        lv_color_t c = COLOR_SWITCH_ON;
        if (!isnan(g) && v >= g && g >= best) {
            best = g;
            c = COLOR_GREEN;
        }
        if (!isnan(y) && v >= y && y >= best) {
            best = y;
            c = COLOR_YELLOW;
        }
        if (!isnan(r) && v >= r && r >= best) {
            c = COLOR_RED;
        }
        return c;
    }
    return COLOR_SWITCH_ON;
}

static void refresh_gauge(bind_t *b, const ha_entity_t *e)
{
    char value[48], unit[16];
    ui_ent_value(e, value, sizeof(value), unit, sizeof(unit));
    float v = e ? strtof(e->state, NULL) : NAN;
    if (e && !strcmp(e->domain, "climate")) {
        v = e->temp_current;
    }
    lv_label_set_text(b->state, value);
    if (b->extra && !lv_label_get_text(b->extra)[0]) {
        lv_label_set_text(b->extra, unit);
    }
    lv_label_set_text(b->name, ui_ent_name(e, b->name_ov));
    if (!isnan(v)) {
        float span = b->gmax - b->gmin;
        int pct = span > 0 ? (int)lroundf((v - b->gmin) * 1000 / span) : 0;
        lv_arc_set_value(b->ctrl, pct < 0 ? 0 : pct > 1000 ? 1000 : pct);
        lv_obj_set_style_arc_color(b->ctrl, severity_color(b, v), LV_PART_INDICATOR);
    } else {
        lv_arc_set_value(b->ctrl, 0);
    }
}

static void refresh_bright(bind_t *b, const ha_entity_t *e)
{
    if (lv_slider_is_dragged(b->ctrl)) {
        return;
    }
    int pct = e && !strcmp(e->state, "on") ? (e->brightness >= 0 ? (e->brightness * 100 + 127) / 255 : 100) : 0;
    lv_slider_set_value(b->ctrl, pct, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(b->ctrl, ui_ent_color(e), LV_PART_INDICATOR);
}

static void refresh_temp(bind_t *b, const ha_entity_t *e)
{
    char num[16], text[24];
    if (e && !isnan(e->temp_target)) {
        ui_fmt_num(e->temp_target, 1, num, sizeof(num));
        snprintf(text, sizeof(text), "%s °C", num);
    } else {
        snprintf(text, sizeof(text), "–");
    }
    lv_label_set_text(b->state, text);
}

static int chip_list(const bind_t *b, const ha_entity_t *e, const char **out, int max)
{
    int n = 0;
    if (b->only) {
        const cJSON *m;
        cJSON_ArrayForEach(m, b->only)
        {
            if (cJSON_IsString(m) && n < max) {
                out[n++] = m->valuestring;
            }
        }
        return n;
    }
    if (!e) {
        return 0;
    }
    if (b->chips == CHIPS_FAN) {
        for (int i = 0; i < e->n_fan_modes && n < max; i++) {
            out[n++] = e->fan_modes[i];
        }
    } else {
        for (int i = 0; i < e->n_options && n < max; i++) {
            out[n++] = e->options[i];
        }
    }
    return n;
}

static void chip_clicked(lv_event_t *ev);

static void refresh_chips(bind_t *b, const ha_entity_t *e)
{
    const char *list[HA_MAX_OPTIONS];
    int n = chip_list(b, e, list, HA_MAX_OPTIONS);
    if (n != b->nchips) {
        // Options arrived (or changed): rebuild the chips.
        lv_obj_clean(b->ctrl);
        for (int i = 0; i < n; i++) {
            bool hvac = b->chips == CHIPS_HVAC;
            lv_obj_t *c = ui_kit_chip(b->ctrl, hvac ? ui_hvac_icon(list[i]) : NULL, hvac ? NULL : list[i],
                                      chip_clicked, b);
            lv_obj_set_user_data(c, (void *)(intptr_t)i);
            if (hvac && n <= 3) {
                // Few modes: show their names too.
                ui_kit_label(c, &font_es_16, COLOR_TEXT, ui_hvac_label(list[i]));
            }
        }
        b->nchips = n;
    }
    const char *current = !e ? "" : b->chips == CHIPS_FAN ? e->fan_mode : e->state;
    lv_color_t color = b->chips == CHIPS_HVAC && e ? ui_ent_color(e) : COLOR_SWITCH_ON;
    for (int i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(b->ctrl, i);
        bool sel = !strcmp(list[i], current);
        if (b->chips == CHIPS_HVAC && sel && e) {
            // The mode's own color (cool = blue, heat = orange) when it's the selected one.
            ha_entity_t tmp = *e;
            snprintf(tmp.state, sizeof(tmp.state), "%s", list[i]);
            color = ui_ent_color(&tmp);
        }
        ui_kit_chip_set(c, sel, color);
    }
}

static void refresh_slider_pct(bind_t *b, int pct, lv_color_t color)
{
    if (!lv_slider_is_dragged(b->ctrl)) {
        lv_slider_set_value(b->ctrl, pct < 0 ? 0 : pct, LV_ANIM_OFF);
    }
    lv_obj_set_style_bg_color(b->ctrl, color, LV_PART_INDICATOR);
}

static void refresh_number(bind_t *b, const ha_entity_t *e)
{
    if (!e || isnan(e->min) || isnan(e->max)) {
        return;
    }
    float step = isnan(e->step) || e->step <= 0 ? 1 : e->step;
    lv_slider_set_range(b->ctrl, 0, (int32_t)lroundf((e->max - e->min) / step));
    if (!lv_slider_is_dragged(b->ctrl)) {
        lv_slider_set_value(b->ctrl, (int32_t)lroundf((strtof(e->state, NULL) - e->min) / step), LV_ANIM_OFF);
    }
    char text[32];
    ui_ent_state_text(e, text, sizeof(text));
    lv_label_set_text(b->state, text);
}

static void refresh_media(bind_t *b, const ha_entity_t *e)
{
    char glyph[5] = "";
    ui_mdi_glyph(e && !strcmp(e->state, "playing") ? "pause" : "play", glyph);
    lv_label_set_text(b->icon, glyph);
    if (b->ctrl && e && e->volume >= 0 && !lv_slider_is_dragged(b->ctrl)) {
        lv_slider_set_value(b->ctrl, (int32_t)lroundf(e->volume * 100), LV_ANIM_OFF);
    }
}

static bool cond_ok(const cJSON *conds);

static void refresh_markdown(bind_t *b)
{
    const char *src = b->text ? b->text : "";
    if (strstr(src, "{{") || strstr(src, "{%")) {
        const char *r = ha_template(src);
        src = r ? r : "…";
    }
    char *plain = ui_markdown_to_plain(src);
    lv_label_set_text(b->state, plain ? plain : src);
    free(plain);
}

static void refresh_history(bind_t *b)
{
    float pts[MAX_SERIES][HA_HISTORY_POINTS];
    int n[MAX_SERIES];
    float lo = INFINITY, hi = -INFINITY;
    bool any = false;
    for (int s = 0; s < b->nser; s++) {
        n[s] = ha_history(b->ids[s], pts[s], HA_HISTORY_POINTS);
        for (int i = 0; i < n[s]; i++) {
            lo = fminf(lo, pts[s][i]);
            hi = fmaxf(hi, pts[s][i]);
        }
        any |= n[s] > 0;
    }
    if (any) {
        chart_range(b->ctrl, lo, hi);
    }
    for (int s = 0; s < b->nser; s++) {
        chart_fill(b->ctrl, b->ser[s], pts[s], n[s]);
        if (b->legend[s]) {
            char text[64];
            const ha_entity_t *e = ha_entity(ha_entity_find(b->ids[s]));
            ui_ent_state_text(e, text, sizeof(text));
            char line[140];
            snprintf(line, sizeof(line), "%s  %s", ui_ent_name(e, NULL), text);
            lv_label_set_text(b->legend[s], line);
        }
    }
    lv_chart_refresh(b->ctrl);
    if (b->kind == B_HISTORY && b->extra) {  // "no history yet" note (on entity cards extra is the unit)
        if (any) {
            lv_obj_add_flag(b->extra, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(b->extra, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void refresh(bind_t *b)
{
    const ha_entity_t *e = ent(b);
    switch (b->kind) {
    case B_TILE: refresh_tile(b, e); break;
    case B_ROW: refresh_row(b, e); break;
    case B_GLANCE: refresh_glance(b, e); break;
    case B_ENTITY:
        refresh_entity_card(b, e);
        if (b->ctrl) {
            refresh_history(b);
        }
        break;
    case B_BUTTON: refresh_button(b, e); break;
    case B_GAUGE: refresh_gauge(b, e); break;
    case B_F_BRIGHT: refresh_bright(b, e); break;
    case B_F_TEMP: refresh_temp(b, e); break;
    case B_F_MODES: refresh_chips(b, e); break;
    case B_F_FAN: refresh_slider_pct(b, e && !strcmp(e->state, "on") ? e->percentage : 0, ui_ent_color(e)); break;
    case B_F_COVERPOS: refresh_slider_pct(b, e ? e->position : 0, ui_ent_color(e)); break;
    case B_F_TOGGLE: ui_kit_switch_set(b->ctrl, e && !strcmp(e->state, "on"), ui_ent_color(e)); break;
    case B_F_NUMBER: refresh_number(b, e); break;
    case B_F_MEDIA: refresh_media(b, e); break;
    case B_MARKDOWN: refresh_markdown(b); break;
    case B_HISTORY: refresh_history(b); break;
    case B_STATIC:
        break;
    case B_COND:
        if (cond_ok(b->conditions)) {
            lv_obj_remove_flag(b->obj, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(b->obj, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    }
}

void ui_cards_refresh_entity(int entity)
{
    ha_lock();
    const ha_entity_t *e = ha_entity(entity);
    for (int i = 0; i < s_nbinds; i++) {
        bind_t *b = s_binds[i];
        bool graphs_it = false;
        for (int s = 0; e && b->kind == B_HISTORY && s < b->nser; s++) {
            graphs_it |= !strcmp(b->ids[s], e->id);
        }
        if (b->entity == entity || b->kind == B_COND || graphs_it) {
            refresh(b);
        }
    }
    ha_unlock();
}

void ui_cards_refresh_data(void)
{
    ha_lock();
    for (int i = 0; i < s_nbinds; i++) {
        bind_t *b = s_binds[i];
        if (b->kind == B_MARKDOWN || b->kind == B_HISTORY || (b->kind == B_ENTITY && b->ctrl)) {
            refresh(b);
        }
    }
    ha_unlock();
}

/* ----------------------------------------------------------------------------------------
 * Events
 * ------------------------------------------------------------------------------------- */

static void flash_done(lv_timer_t *t)
{
    lv_obj_t *o = lv_timer_get_user_data(t);
    lv_obj_remove_state(o, LV_STATE_USER_1);
}

// Brief highlight for things with no lasting state (scenes, buttons).
static void flash(lv_obj_t *o)
{
    lv_obj_add_state(o, LV_STATE_USER_1);
    lv_timer_t *t = lv_timer_create(flash_done, 450, o);
    lv_timer_set_repeat_count(t, 1);
}

static void style_pressable(lv_obj_t *o)
{
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(o, COLOR_BORDER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, lv_color_mix(COLOR_SWITCH_ON, COLOR_CARD, LV_OPA_30), LV_STATE_USER_1);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_USER_1);
}

static void run(bind_t *b, const cJSON *action, const char *fallback, lv_obj_t *flash_obj)
{
    ha_lock();
    bool stateless = ui_ent_runnable(ent(b));
    ha_unlock();
    ui_run_action(action, b->entity, fallback);
    if (stateless && flash_obj) {
        flash(flash_obj);
    }
}

static void tap_clicked(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    const char *fallback = b->kind == B_BUTTON ? "toggle" : "more-info";
    run(b, b->tap, fallback, lv_event_get_current_target(ev));
}

static void icon_clicked(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    run(b, b->icon_tap, "primary", b->obj);
    lv_event_stop_bubbling(ev);
}

static void long_pressed(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    ui_run_action(b->hold, b->entity, "more-info");
}

static void switch_changed(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    char id[HA_ID_LEN];
    if (entity_id_copy(b, id)[0]) {
        ha_call(id, lv_obj_has_state(lv_event_get_target(ev), LV_STATE_CHECKED) ? "turn_on" : "turn_off", NULL);
    }
}

static void run_clicked(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    ui_ent_primary(b->entity);
    flash(lv_obj_get_parent(lv_event_get_current_target(ev)));
    lv_event_stop_bubbling(ev);
}

static void bright_released(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    char id[HA_ID_LEN];
    int v = lv_slider_get_value(b->ctrl);
    if (!entity_id_copy(b, id)[0]) {
        return;
    }
    if (v == 0) {
        ha_call(id, "turn_off", NULL);
    } else {
        cJSON *d = cJSON_CreateObject();
        cJSON_AddNumberToObject(d, "brightness_pct", v);
        ha_call(id, "turn_on", d);
    }
}

static void temp_step(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    int dir = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(ev));
    ha_lock();
    const ha_entity_t *e = ent(b);
    float t = e ? e->temp_target : NAN, step = e && !isnan(e->step) && e->step > 0 ? e->step : 0.5f;
    float lo = e && !isnan(e->min) ? e->min : 7, hi = e && !isnan(e->max) ? e->max : 35;
    char id[HA_ID_LEN];
    snprintf(id, sizeof(id), "%s", e ? e->id : "");
    ha_unlock();
    if (isnan(t) || !id[0]) {
        return;
    }
    t += dir * step;
    t = t < lo ? lo : t > hi ? hi : t;
    cJSON *d = cJSON_CreateObject();
    cJSON_AddNumberToObject(d, "temperature", t);
    ha_call(id, "set_temperature", d);
}

static void chip_clicked(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    int i = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(ev));
    const char *list[HA_MAX_OPTIONS];
    char id[HA_ID_LEN], option[HA_OPTION_LEN], domain[24];
    ha_lock();
    const ha_entity_t *e = ent(b);
    int n = chip_list(b, e, list, HA_MAX_OPTIONS);
    snprintf(id, sizeof(id), "%s", e ? e->id : "");
    snprintf(domain, sizeof(domain), "%s", e ? e->domain : "");
    snprintf(option, sizeof(option), "%s", i < n ? list[i] : "");
    ha_unlock();
    if (!id[0] || !option[0]) {
        return;
    }
    cJSON *d = cJSON_CreateObject();
    if (b->chips == CHIPS_HVAC) {
        cJSON_AddStringToObject(d, "hvac_mode", option);
        ha_call(id, "set_hvac_mode", d);
    } else if (b->chips == CHIPS_FAN) {
        cJSON_AddStringToObject(d, "fan_mode", option);
        ha_call(id, "set_fan_mode", d);
    } else {
        cJSON_AddStringToObject(d, "option", option);
        ha_call(id, "select_option", d);
    }
    (void)domain;
}

static void call_simple(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    const char *svc = lv_obj_get_user_data(lv_event_get_current_target(ev));
    char id[HA_ID_LEN];
    if (entity_id_copy(b, id)[0]) {
        ha_call(id, svc, NULL);
    }
}

static void slider_value_call(lv_event_t *ev)
{
    bind_t *b = lv_event_get_user_data(ev);
    char id[HA_ID_LEN];
    if (!entity_id_copy(b, id)[0]) {
        return;
    }
    int v = lv_slider_get_value(b->ctrl);
    cJSON *d = cJSON_CreateObject();
    if (b->kind == B_F_FAN) {
        cJSON_AddNumberToObject(d, "percentage", v);
        ha_call(id, "set_percentage", d);
    } else if (b->kind == B_F_COVERPOS) {
        cJSON_AddNumberToObject(d, "position", v);
        ha_call(id, "set_cover_position", d);
    } else if (b->kind == B_F_MEDIA) {
        cJSON_AddNumberToObject(d, "volume_level", v / 100.0);
        ha_call(id, "volume_set", d);
    } else if (b->kind == B_F_NUMBER) {
        ha_lock();
        const ha_entity_t *e = ent(b);
        float step = e && !isnan(e->step) && e->step > 0 ? e->step : 1;
        float value = (e && !isnan(e->min) ? e->min : 0) + v * step;
        ha_unlock();
        cJSON_AddNumberToObject(d, "value", value);
        ha_call(id, "set_value", d);
    } else {
        cJSON_Delete(d);
    }
}

static void feature_switch(lv_event_t *ev)
{
    switch_changed(ev);
}

/* ----------------------------------------------------------------------------------------
 * Sizes (consus-ha cardGridSize / defaultGridSize)
 * ------------------------------------------------------------------------------------- */

static const char *tile_title(const cJSON *card)
{
    const char *t = str_of(cJSON_GetObjectItem(card, "grid_options"), "title");
    return t && t[0] ? t : NULL;
}

static int tile_features(const cJSON *card)
{
    const cJSON *f = cJSON_GetObjectItem(card, "features");
    if (!cJSON_IsArray(f)) {
        return 0;
    }
    const char *pos = str_of(card, "features_position");
    return pos && !strcmp(pos, "inline") ? 0 : cJSON_GetArraySize(f);
}

// light/thermostat/media-control are drawn as a tile with these features (like consus-ha).
static const char *const *implied_features(const char *type)
{
    static const char *const light[] = {"light-brightness", NULL};
    static const char *const thermostat[] = {"target-temperature", "climate-hvac-modes", NULL};
    static const char *const media[] = {"media-player-volume-slider", NULL};
    if (!strcmp(type, "light")) {
        return light;
    }
    if (!strcmp(type, "thermostat")) {
        return thermostat;
    }
    if (!strcmp(type, "media-control")) {
        return media;
    }
    return NULL;
}

void ui_card_size(const cJSON *card, int *cols, int *rows, int *start)
{
    const char *type = str_of(card, "type");
    type = type ? type : "";
    *start = 0;
    if (!strcmp(type, "tile")) {
        *cols = 6;
        *rows = (flag_of(card, "vertical", false) ? 2 : 1) + tile_features(card) + (tile_title(card) ? 1 : 0);
    } else if (!strcmp(type, "button") || !strcmp(type, "entity") || !strcmp(type, "sensor")) {
        *cols = 6;
        *rows = 2;
    } else if (!strcmp(type, "gauge") || !strcmp(type, "light")) {
        *cols = 6;
        *rows = 4;
    } else {
        *cols = 0;
        *rows = 0;
    }
    const cJSON *go = cJSON_GetObjectItem(card, "grid_options");
    const cJSON *lo = cJSON_GetObjectItem(card, "layout_options");
    const cJSON *v;
    if (go) {
        v = cJSON_GetObjectItem(go, "columns");
        if (cJSON_IsString(v) && !strcmp(v->valuestring, "full")) {
            *cols = 0;
        } else if (cJSON_IsNumber(v)) {
            *cols = v->valueint;
        }
        v = cJSON_GetObjectItem(go, "rows");
        if (cJSON_IsString(v) && !strcmp(v->valuestring, "auto")) {
            *rows = 0;
        } else if (cJSON_IsNumber(v)) {
            *rows = v->valueint;
        }
        v = cJSON_GetObjectItem(go, "column_start");
        if (cJSON_IsNumber(v) && v->valueint >= 1) {
            *start = v->valueint;
        }
    } else if (lo) {
        v = cJSON_GetObjectItem(lo, "grid_columns");
        if (cJSON_IsString(v) && !strcmp(v->valuestring, "full")) {
            *cols = 0;
        } else if (cJSON_IsNumber(v)) {
            *cols = v->valueint * 3;
        }
        v = cJSON_GetObjectItem(lo, "grid_rows");
        if (cJSON_IsString(v) && !strcmp(v->valuestring, "auto")) {
            *rows = 0;
        } else if (cJSON_IsNumber(v)) {
            *rows = v->valueint;
        }
    }
}

static int rows_height(int rows)
{
    return rows * UI_ROW_H + (rows - 1) * UI_ROW_GAP;
}

/* ----------------------------------------------------------------------------------------
 * Cards
 * ------------------------------------------------------------------------------------- */

static lv_obj_t *card_root(lv_obj_t *parent, int height_px)
{
    lv_obj_t *f = frame(parent);
    lv_obj_set_width(f, LV_PCT(100));
    lv_obj_set_height(f, height_px > 0 ? height_px : LV_SIZE_CONTENT);
    return f;
}

static void card_title(lv_obj_t *parent, const char *title)
{
    if (title && title[0]) {
        lv_obj_t *t = ui_kit_label(parent, &font_es_20, COLOR_TEXT, title);
        ui_kit_one_line(t);
        lv_obj_set_width(t, LV_PCT(100));
    }
}

static lv_obj_t *placeholder(lv_obj_t *parent, int height_px, const char *icon, const char *text)
{
    lv_obj_t *f = card_root(parent, height_px);
    lv_obj_set_style_border_opa(f, LV_OPA_60, 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(f, 12, 0);
    lv_obj_set_style_min_height(f, UI_ROW_H, 0);
    flex(f, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, 10);
    ui_kit_icon(f, &font_mdi_24, icon, COLOR_MUTED);
    lv_obj_t *l = ui_kit_label(f, &font_es_16, COLOR_MUTED, text);
    lv_obj_set_flex_grow(l, 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return f;
}

static void copy_overrides(bind_t *b, const cJSON *card)
{
    snprintf(b->name_ov, sizeof(b->name_ov), "%s", str_of(card, "name") ? str_of(card, "name") : "");
    snprintf(b->icon_ov, sizeof(b->icon_ov), "%s", str_of(card, "icon") ? str_of(card, "icon") : "");
}

/* ---- tile features ---- */

static lv_obj_t *feature_row(lv_obj_t *parent)
{
    lv_obj_t *r = box(parent);
    lv_obj_set_size(r, LV_PCT(100), UI_ROW_H);
    lv_obj_set_style_pad_hor(r, 10, 0);
    lv_obj_set_style_pad_bottom(r, 8, 0);
    flex(r, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, 8);
    return r;
}

static lv_obj_t *simple_button(lv_obj_t *parent, const char *icon, const char *service, bind_t *b)
{
    lv_obj_t *btn = ui_kit_round_button(parent, icon, 40, call_simple, b);
    lv_obj_set_user_data(btn, (void *)service);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_style_radius(btn, 12, 0);
    return btn;
}

static void add_feature(lv_obj_t *parent, const char *entity_id, const cJSON *feature, const char *type)
{
    lv_obj_t *row = feature_row(parent);
    bind_t *b;
    if (!strcmp(type, "light-brightness")) {
        b = bind_new(B_F_BRIGHT, entity_id, row);
        if (b) {
            b->ctrl = ui_kit_slider(row, 0, 100, COLOR_LIGHT_ON, bright_released, b);
            lv_obj_set_flex_grow(b->ctrl, 1);
        }
    } else if (!strcmp(type, "target-temperature")) {
        b = bind_new(B_F_TEMP, entity_id, row);
        if (b) {
            lv_obj_t *minus = ui_kit_round_button(row, "minus", 40, temp_step, b);
            lv_obj_set_user_data(minus, (void *)(intptr_t)-1);
            b->state = ui_kit_label(row, &font_es_20, COLOR_TEXT, "–");
            lv_obj_t *plus = ui_kit_round_button(row, "plus", 40, temp_step, b);
            lv_obj_set_user_data(plus, (void *)(intptr_t)1);
        }
    } else if (!strcmp(type, "climate-hvac-modes") || !strcmp(type, "climate-fan-modes") ||
               !strcmp(type, "select-options") || !strcmp(type, "climate-preset-modes")) {
        b = bind_new(B_F_MODES, entity_id, row);
        if (b) {
            b->chips = !strcmp(type, "climate-hvac-modes") ? CHIPS_HVAC
                       : !strcmp(type, "climate-fan-modes") ? CHIPS_FAN
                                                           : CHIPS_OPTIONS;
            b->only = dup(feature, b->chips == CHIPS_HVAC ? "hvac_modes" : b->chips == CHIPS_FAN ? "fan_modes" : "options");
            b->ctrl = row;
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_scroll_dir(row, LV_DIR_HOR);
            lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);
        }
    } else if (!strcmp(type, "fan-speed") || !strcmp(type, "cover-position") ||
               !strcmp(type, "media-player-volume-slider") || !strcmp(type, "numeric-input")) {
        bind_kind_t k = !strcmp(type, "fan-speed")        ? B_F_FAN
                        : !strcmp(type, "cover-position") ? B_F_COVERPOS
                        : !strcmp(type, "numeric-input")  ? B_F_NUMBER
                                                          : B_F_MEDIA;
        b = bind_new(k, entity_id, row);
        if (b) {
            if (k == B_F_MEDIA) {
                lv_obj_t *prev = simple_button(row, "skip-previous", "media_previous_track", b);
                lv_obj_set_flex_grow(prev, 0);
                lv_obj_set_width(prev, 40);
                lv_obj_t *pp = simple_button(row, "play", "media_play_pause", b);
                lv_obj_set_flex_grow(pp, 0);
                lv_obj_set_width(pp, 40);
                b->icon = lv_obj_get_child(pp, 0);
            }
            b->ctrl = ui_kit_slider(row, 0, 100, COLOR_SWITCH_ON, slider_value_call, b);
            lv_obj_set_flex_grow(b->ctrl, 1);
            if (k == B_F_NUMBER) {
                b->state = ui_kit_label(row, &font_es_16, COLOR_MUTED, "");
            }
        }
    } else if (!strcmp(type, "cover-open-close")) {
        b = bind_new(B_STATIC, entity_id, row);
        if (b) {
            simple_button(row, "arrow-up", "open_cover", b);
            simple_button(row, "stop", "stop_cover", b);
            simple_button(row, "arrow-down", "close_cover", b);
        }
    } else if (!strcmp(type, "vacuum-commands")) {
        b = bind_new(B_STATIC, entity_id, row);
        if (b) {
            simple_button(row, "play", "start", b);
            simple_button(row, "pause", "pause", b);
            simple_button(row, "home-import-outline", "return_to_base", b);
        }
    } else if (!strcmp(type, "toggle")) {
        b = bind_new(B_F_TOGGLE, entity_id, row);
        if (b) {
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            b->ctrl = ui_kit_switch(row, feature_switch, b);
        }
    }
    // Unknown features keep their (empty) row so the card height matches consus-ha.
}

static lv_obj_t *card_tile(lv_obj_t *parent, const cJSON *card, const char *const *features, int height_px)
{
    const char *entity = str_of(card, "entity");
    lv_obj_t *root = card_root(parent, height_px);
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, 0);
    const char *title = tile_title(card);
    if (title) {
        // Its own row (consus-ha adds one to the tile's height for it).
        lv_obj_t *hdr = box(root);
        lv_obj_set_size(hdr, LV_PCT(100), UI_ROW_H + UI_ROW_GAP);
        lv_obj_set_style_pad_hor(hdr, 12, 0);
        lv_obj_t *t = ui_kit_label(hdr, &font_es_20, COLOR_TEXT, title);
        lv_obj_set_width(t, LV_PCT(100));
        ui_kit_one_line(t);
        lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);
    }
    bool vertical = flag_of(card, "vertical", false);
    lv_obj_t *body = box(root);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_style_radius(body, 14, 0);
    lv_obj_set_style_pad_hor(body, 10, 0);
    if (vertical) {
        lv_obj_set_flex_grow(body, 1);
        lv_obj_set_style_min_height(body, 2 * UI_ROW_H, 0);
        flex(body, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, 4);
    } else {
        lv_obj_set_height(body, UI_ROW_H);
        flex(body, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, 10);
    }
    style_pressable(body);

    bind_t *b = bind_new(B_TILE, entity, root);
    if (!b) {
        return root;
    }
    copy_overrides(b, card);
    if (!b->name_ov[0] && !entity) {
        snprintf(b->name_ov, sizeof(b->name_ov), "?");
    }
    b->tap = dup(card, "tap_action");
    b->icon_tap = dup(card, "icon_tap_action");
    b->hold = dup(card, "hold_action");
    b->badge = badge(body, 36, &b->icon);
    lv_obj_add_flag(b->badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b->badge, 8);
    lv_obj_add_event_cb(b->badge, icon_clicked, LV_EVENT_CLICKED, b);

    lv_obj_t *texts = box(body);
    flex(texts, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_CENTER, vertical ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START, 0);
    if (vertical) {
        lv_obj_set_size(texts, LV_PCT(100), LV_SIZE_CONTENT);
    } else {
        lv_obj_set_height(texts, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(texts, 1);
    }
    b->name = ui_kit_label(texts, &font_es_16, COLOR_TEXT, "");
    lv_obj_set_width(b->name, LV_PCT(100));
    ui_kit_one_line(b->name);
    if (vertical) {
        lv_obj_set_style_text_align(b->name, LV_TEXT_ALIGN_CENTER, 0);
    }
    if (!flag_of(card, "hide_state", false)) {
        b->state = ui_kit_label(texts, &font_es_16, COLOR_MUTED, "");
        lv_obj_set_width(b->state, LV_PCT(100));
        ui_kit_one_line(b->state);
        if (vertical) {
            lv_obj_set_style_text_align(b->state, LV_TEXT_ALIGN_CENTER, 0);
        }
    }
    lv_obj_add_event_cb(body, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
    lv_obj_add_event_cb(body, long_pressed, LV_EVENT_LONG_PRESSED, b);
    // The rest of the card too (title row, space around the features): its controls keep their touches.
    lv_obj_add_event_cb(root, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
    lv_obj_add_event_cb(root, long_pressed, LV_EVENT_LONG_PRESSED, b);
    refresh(b);

    if (entity) {
        const cJSON *f;
        cJSON_ArrayForEach(f, cJSON_GetObjectItem(card, "features"))
        {
            const char *ft = str_of(f, "type");
            add_feature(root, entity, f, ft ? ft : "");
        }
        for (int i = 0; features && features[i]; i++) {
            add_feature(root, entity, NULL, features[i]);
        }
    }
    for (int i = 0; i < s_nbinds; i++) {
        if (s_binds[i]->obj && lv_obj_get_parent(s_binds[i]->obj) == root) {
            refresh(s_binds[i]);
        }
    }
    return root;
}

/* ---- entities ---- */

static void add_row(lv_obj_t *list, const cJSON *row)
{
    const char *id = cJSON_IsString(row) ? row->valuestring : str_of(row, "entity");
    const char *type = str_of(row, "type");
    if (!id) {
        if (type && !strcmp(type, "divider")) {
            lv_obj_t *d = box(list);
            lv_obj_set_size(d, LV_PCT(100), 1);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(d, COLOR_BORDER, 0);
        } else if (type && !strcmp(type, "section") && str_of(row, "label")) {
            lv_obj_t *l = ui_kit_label(list, &font_es_16, COLOR_MUTED, str_of(row, "label"));
            lv_obj_set_style_pad_top(l, 6, 0);
        }
        return;
    }
    lv_obj_t *r = box(list);
    lv_obj_set_size(r, LV_PCT(100), 48);
    lv_obj_set_style_radius(r, 12, 0);
    lv_obj_set_style_pad_hor(r, 4, 0);
    flex(r, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, 12);
    style_pressable(r);
    bind_t *b = bind_new(B_ROW, id, r);
    if (!b) {
        return;
    }
    if (!cJSON_IsString(row)) {
        copy_overrides(b, row);
        b->tap = dup(row, "tap_action");
    }
    b->badge = badge(r, 36, &b->icon);
    b->name = ui_kit_label(r, &font_es_16, COLOR_TEXT, "");
    lv_obj_set_flex_grow(b->name, 1);
    ui_kit_one_line(b->name);
    const ha_entity_t *e = ha_entity(b->entity);
    char domain[24] = "";
    const char *dot = strchr(id, '.');
    snprintf(domain, sizeof(domain), "%.*s", (int)(dot ? dot - id : 0), id);
    ha_entity_t probe = {0};
    snprintf(probe.domain, sizeof(probe.domain), "%s", domain);
    if (ui_ent_toggleable(&probe)) {
        b->ctrl = ui_kit_switch(r, switch_changed, b);
    } else if (ui_ent_runnable(&probe)) {
        lv_obj_t *btn = lv_button_create(r);
        lv_obj_set_height(btn, 36);
        lv_obj_set_style_radius(btn, 18, 0);
        lv_obj_set_style_bg_color(btn, SURFACE, 0);
        lv_obj_set_style_bg_color(btn, COLOR_SWITCH_ON, LV_STATE_PRESSED);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_hor(btn, 14, 0);
        lv_obj_set_style_pad_ver(btn, 0, 0);
        lv_obj_t *l = ui_kit_label(btn, &font_es_16, COLOR_SWITCH_ON,
                                   strstr(domain, "button") ? "Presionar" : "Activar");
        lv_obj_center(l);
        lv_obj_add_event_cb(btn, run_clicked, LV_EVENT_CLICKED, b);
        b->ctrl = btn;
    } else {
        b->state = ui_kit_label(r, &font_es_16, COLOR_MUTED, "");
        ui_kit_one_line(b->state);
        lv_obj_set_style_max_width(b->state, 160, 0);
    }
    (void)e;
    lv_obj_add_event_cb(r, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
    lv_obj_add_event_cb(r, long_pressed, LV_EVENT_LONG_PRESSED, b);
    refresh(b);
}

static lv_obj_t *card_entities(lv_obj_t *parent, const cJSON *card, int height_px)
{
    lv_obj_t *root = card_root(parent, height_px);
    lv_obj_set_style_pad_all(root, 12, 0);
    lv_obj_set_style_pad_bottom(root, 8, 0);
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, 2);
    if (height_px > 0) {
        lv_obj_add_flag(root, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(root, LV_DIR_VER);
    }
    card_title(root, str_of(card, "title"));
    const cJSON *row;
    cJSON_ArrayForEach(row, cJSON_GetObjectItem(card, "entities"))
    {
        add_row(root, row);
    }
    return root;
}

/* ---- glance ---- */

static lv_obj_t *card_glance(lv_obj_t *parent, const cJSON *card, int height_px)
{
    lv_obj_t *root = card_root(parent, height_px);
    lv_obj_set_style_pad_all(root, 12, 0);
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, 8);
    card_title(root, str_of(card, "title"));
    const cJSON *ents = cJSON_GetObjectItem(card, "entities");
    int n = cJSON_GetArraySize(ents);
    const cJSON *jc = cJSON_GetObjectItem(card, "columns");
    int cols = cJSON_IsNumber(jc) && jc->valueint > 0 ? jc->valueint : n < 5 ? (n ? n : 1) : 5;
    bool show_name = flag_of(card, "show_name", true), show_state = flag_of(card, "show_state", true);
    bool show_icon = flag_of(card, "show_icon", true);

    lv_obj_t *grid = box(root);
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    flex(grid, LV_FLEX_FLOW_ROW_WRAP, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, 0);
    const cJSON *item;
    cJSON_ArrayForEach(item, ents)
    {
        const char *id = cJSON_IsString(item) ? item->valuestring : str_of(item, "entity");
        if (!id) {
            continue;
        }
        lv_obj_t *cell = box(grid);
        lv_obj_set_size(cell, LV_PCT(100 / cols), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_ver(cell, 6, 0);
        lv_obj_set_style_radius(cell, 12, 0);
        flex(cell, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, 2);
        style_pressable(cell);
        bind_t *b = bind_new(B_GLANCE, id, cell);
        if (!b) {
            continue;
        }
        if (!cJSON_IsString(item)) {
            copy_overrides(b, item);
            b->tap = dup(item, "tap_action");
        }
        if (!b->tap) {
            b->tap = dup(card, "tap_action");
        }
        if (show_name) {
            b->name = ui_kit_label(cell, &font_es_16, COLOR_MUTED, "");
            lv_obj_set_width(b->name, LV_PCT(100));
            lv_obj_set_style_text_align(b->name, LV_TEXT_ALIGN_CENTER, 0);
            ui_kit_one_line(b->name);
        }
        b->icon = ui_kit_label(cell, &font_mdi_24, COLOR_MUTED, "");
        if (!show_icon) {
            lv_obj_add_flag(b->icon, LV_OBJ_FLAG_HIDDEN);
        }
        if (show_state) {
            b->state = ui_kit_label(cell, &font_es_16, COLOR_TEXT, "");
            lv_obj_set_width(b->state, LV_PCT(100));
            lv_obj_set_style_text_align(b->state, LV_TEXT_ALIGN_CENTER, 0);
            ui_kit_one_line(b->state);
        }
        lv_obj_add_event_cb(cell, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
        lv_obj_add_event_cb(cell, long_pressed, LV_EVENT_LONG_PRESSED, b);
        refresh(b);
    }
    return root;
}

/* ---- heading ---- */

static lv_obj_t *card_heading(lv_obj_t *parent, const cJSON *card, int height_px)
{
    lv_obj_t *root = box(parent);
    lv_obj_set_size(root, LV_PCT(100), height_px > 0 ? height_px : LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(root, 4, 0);
    lv_obj_set_style_pad_top(root, 8, 0);
    flex(root, LV_FLEX_FLOW_ROW_WRAP, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, 8);
    const char *style = str_of(card, "heading_style");
    bool subtitle = style && !strcmp(style, "subtitle");
    const char *icon = str_of(card, "icon");
    if (icon) {
        ui_kit_icon(root, &font_mdi_24, icon, subtitle ? COLOR_MUTED : COLOR_TEXT);
    }
    const char *text = str_of(card, "heading");
    if (text && text[0]) {
        ui_kit_label(root, subtitle ? &font_es_16 : &font_es_20, subtitle ? COLOR_MUTED : COLOR_TEXT, text);
    }
    // Badges: small "icon state" pills after the text.
    const cJSON *bd;
    cJSON_ArrayForEach(bd, cJSON_GetObjectItem(card, "badges"))
    {
        const char *id = cJSON_IsString(bd) ? bd->valuestring : str_of(bd, "entity");
        if (!id) {
            continue;
        }
        lv_obj_t *pill = box(root);
        lv_obj_set_size(pill, LV_SIZE_CONTENT, 32);
        lv_obj_set_style_radius(pill, 16, 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(pill, SURFACE, 0);
        lv_obj_set_style_pad_hor(pill, 10, 0);
        flex(pill, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, 6);
        bind_t *b = bind_new(B_GLANCE, id, pill);
        if (!b) {
            continue;
        }
        if (!cJSON_IsString(bd)) {
            copy_overrides(b, bd);
        }
        b->icon = ui_kit_label(pill, &font_mdi_24, COLOR_MUTED, "");
        b->state = ui_kit_label(pill, &font_es_16, COLOR_TEXT, "");
        lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(pill, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
        refresh(b);
    }
    return root;
}

/* ---- button / entity / sensor ---- */

static lv_obj_t *card_button(lv_obj_t *parent, const cJSON *card, int height_px)
{
    const char *entity = str_of(card, "entity");
    lv_obj_t *root = card_root(parent, height_px);
    lv_obj_set_style_pad_all(root, 10, 0);
    if (height_px <= 0) {
        lv_obj_set_height(root, rows_height(2));
    }
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, 4);
    style_pressable(root);
    bind_t *b = bind_new(B_BUTTON, entity, root);
    if (!b) {
        return root;
    }
    copy_overrides(b, card);
    b->tap = dup(card, "tap_action");
    b->hold = dup(card, "hold_action");
    b->icon = ui_kit_label(root, &font_mdi_36, COLOR_MUTED, "");
    if (!flag_of(card, "show_icon", true)) {
        lv_obj_add_flag(b->icon, LV_OBJ_FLAG_HIDDEN);
    }
    if (flag_of(card, "show_name", true)) {
        b->name = ui_kit_label(root, &font_es_16, COLOR_TEXT, "");
        lv_obj_set_width(b->name, LV_PCT(100));
        lv_obj_set_style_text_align(b->name, LV_TEXT_ALIGN_CENTER, 0);
        ui_kit_one_line(b->name);
    }
    if (flag_of(card, "show_state", false)) {
        b->state = ui_kit_label(root, &font_es_16, COLOR_MUTED, "");
    }
    lv_obj_add_event_cb(root, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
    lv_obj_add_event_cb(root, long_pressed, LV_EVENT_LONG_PRESSED, b);
    if (!entity) {
        // A button with only an action (e.g. a script call) and its own name/icon.
        lv_label_set_text(b->name ? b->name : b->icon, b->name_ov);
        char glyph[5] = "";
        ui_mdi_glyph(b->icon_ov, glyph);
        lv_label_set_text(b->icon, glyph);
        b->entity = -2;  // never refreshed
        return root;
    }
    refresh(b);
    return root;
}

static lv_obj_t *card_entity(lv_obj_t *parent, const cJSON *card, int height_px, bool sensor)
{
    const char *entity = str_of(card, "entity");
    lv_obj_t *root = card_root(parent, height_px);
    lv_obj_set_style_pad_all(root, 12, 0);
    if (height_px <= 0) {
        lv_obj_set_height(root, rows_height(2));
    }
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, 2);
    style_pressable(root);
    bind_t *b = bind_new(B_ENTITY, entity, root);
    if (!b) {
        return root;
    }
    copy_overrides(b, card);
    b->tap = dup(card, "tap_action");
    lv_obj_t *top = box(root);
    lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
    flex(top, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, 8);
    b->name = ui_kit_label(top, &font_es_16, COLOR_MUTED, "");
    lv_obj_set_flex_grow(b->name, 1);
    ui_kit_one_line(b->name);
    b->icon = ui_kit_label(top, &font_mdi_24, COLOR_MUTED, "");

    const char *graph = str_of(card, "graph");
    if (sensor && graph && !strcmp(graph, "line") && entity) {
        b->ctrl = chart(root, 40);
        lv_chart_set_point_count(b->ctrl, 24);
        b->ser[0] = lv_chart_add_series(b->ctrl, lv_color_hex(SERIES_COLORS[0]), LV_CHART_AXIS_PRIMARY_Y);
        snprintf(b->ids[0], sizeof(b->ids[0]), "%s", entity);
        b->nser = 1;
    }
    lv_obj_t *bottom = box(root);
    lv_obj_set_size(bottom, LV_PCT(100), LV_SIZE_CONTENT);
    flex(bottom, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, 4);
    b->state = ui_kit_label(bottom, &font_es_28, COLOR_TEXT, "");
    b->extra = ui_kit_label(bottom, &font_es_16, COLOR_MUTED, "");
    lv_obj_set_style_pad_bottom(b->extra, 4, 0);
    lv_obj_add_event_cb(root, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
    refresh(b);
    return root;
}

/* ---- gauge ---- */

// The arc fits the card once its real size is known (the grid decides the width).
static void gauge_fit(lv_obj_t *arc)
{
    lv_obj_t *arcbox = lv_obj_get_parent(arc);
    lv_obj_t *root = lv_obj_get_parent(arcbox);
    int w = lv_obj_get_content_width(root), h = lv_obj_get_content_height(root) - 24;
    int size = w < h * 5 / 4 ? w : h * 5 / 4;
    size = size > 220 ? 220 : size < 60 ? 60 : size;
    if (lv_obj_get_width(arc) == size) {
        return;
    }
    lv_obj_set_size(arcbox, size, size * 4 / 5);
    lv_obj_set_size(arc, size, size);
    lv_obj_set_style_arc_width(arc, size / 9, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, size / 9, LV_PART_INDICATOR);
    lv_obj_t *vrow = lv_obj_get_child(arcbox, 1);
    lv_obj_align(vrow, LV_ALIGN_CENTER, 0, size / 20);
    lv_obj_set_style_text_font(lv_obj_get_child(vrow, 0), size >= 140 ? &font_es_28 : &font_es_20, 0);
}

static void gauge_resized(lv_event_t *e)
{
    gauge_fit(lv_event_get_user_data(e));
}

static lv_obj_t *card_gauge(lv_obj_t *parent, const cJSON *card, int height_px)
{
    const char *entity = str_of(card, "entity");
    lv_obj_t *root = card_root(parent, height_px > 0 ? height_px : rows_height(4));
    lv_obj_set_style_pad_all(root, 10, 0);
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, 0);
    style_pressable(root);
    bind_t *b = bind_new(B_GAUGE, entity, root);
    if (!b) {
        return root;
    }
    copy_overrides(b, card);
    b->tap = dup(card, "tap_action");
    b->gmin = float_of(card, "min", 0);
    b->gmax = float_of(card, "max", 100);
    b->severity = cJSON_GetObjectItem(card, "segments") ? dup(card, "segments") : dup(card, "severity");

    int h = height_px > 0 ? height_px : rows_height(4);
    int size = h - 20 - 24;
    size = size > 200 ? 200 : size < 80 ? 80 : size;
    lv_obj_t *arcbox = box(root);
    lv_obj_set_size(arcbox, size, size * 4 / 5);
    b->ctrl = lv_arc_create(arcbox);
    lv_obj_set_size(b->ctrl, size, size);
    lv_obj_align(b->ctrl, LV_ALIGN_TOP_MID, 0, 0);
    lv_arc_set_bg_angles(b->ctrl, 135, 45);
    lv_arc_set_range(b->ctrl, 0, 1000);
    lv_obj_remove_style(b->ctrl, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(b->ctrl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(b->ctrl, size / 9, LV_PART_MAIN);
    lv_obj_set_style_arc_width(b->ctrl, size / 9, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(b->ctrl, SURFACE, LV_PART_MAIN);
    lv_obj_t *vrow = box(arcbox);
    lv_obj_set_size(vrow, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    flex(vrow, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, 2);
    lv_obj_align(vrow, LV_ALIGN_CENTER, 0, size / 20);
    b->state = ui_kit_label(vrow, size >= 140 ? &font_es_28 : &font_es_20, COLOR_TEXT, "");
    b->extra = ui_kit_label(vrow, &font_es_16, COLOR_MUTED, str_of(card, "unit") ? str_of(card, "unit") : "");
    b->name = ui_kit_label(root, &font_es_16, COLOR_MUTED, "");
    ui_kit_one_line(b->name);
    lv_obj_set_width(b->name, LV_PCT(100));
    lv_obj_set_style_text_align(b->name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_event_cb(root, tap_clicked, LV_EVENT_SHORT_CLICKED, b);
    lv_obj_add_event_cb(root, gauge_resized, LV_EVENT_SIZE_CHANGED, b->ctrl);
    refresh(b);
    return root;
}

/* ---- markdown / history ---- */

static lv_obj_t *card_markdown(lv_obj_t *parent, const cJSON *card, int height_px)
{
    lv_obj_t *root = card_root(parent, height_px);
    lv_obj_set_style_pad_all(root, 14, 0);
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, 6);
    card_title(root, str_of(card, "title"));
    bind_t *b = bind_new(B_MARKDOWN, NULL, root);
    if (!b) {
        return root;
    }
    const char *content = str_of(card, "content");
    b->text = content ? strdup(content) : NULL;
    b->state = ui_kit_label(root, &font_es_16, COLOR_TEXT, "");
    lv_obj_set_width(b->state, LV_PCT(100));
    lv_label_set_long_mode(b->state, LV_LABEL_LONG_WRAP);
    refresh(b);
    return root;
}

static lv_obj_t *card_history(lv_obj_t *parent, const cJSON *card, int height_px)
{
    lv_obj_t *root = card_root(parent, height_px);
    lv_obj_set_style_pad_all(root, 12, 0);
    flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, 6);
    card_title(root, str_of(card, "title"));
    bind_t *b = bind_new(B_HISTORY, NULL, root);
    if (!b) {
        return root;
    }
    const cJSON *jh = cJSON_GetObjectItem(card, "hours_to_show");
    int hours = cJSON_IsNumber(jh) ? jh->valueint : 24;
    b->ctrl = chart(root, 120);
    lv_chart_set_point_count(b->ctrl, hours < 2 ? 2 : hours > HA_HISTORY_POINTS ? HA_HISTORY_POINTS : hours);
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(card, "entities"))
    {
        const char *id = cJSON_IsString(e) ? e->valuestring : str_of(e, "entity");
        if (!id || b->nser == MAX_SERIES) {
            continue;
        }
        lv_color_t c = lv_color_hex(SERIES_COLORS[b->nser]);
        snprintf(b->ids[b->nser], HA_ID_LEN, "%s", id);
        b->ser[b->nser] = lv_chart_add_series(b->ctrl, c, LV_CHART_AXIS_PRIMARY_Y);
        lv_obj_t *row = box(root);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        flex(row, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, 8);
        lv_obj_t *dot = box(row);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(dot, c, 0);
        b->legend[b->nser] = ui_kit_label(row, &font_es_16, COLOR_MUTED, "");
        lv_obj_set_flex_grow(b->legend[b->nser], 1);
        ui_kit_one_line(b->legend[b->nser]);
        b->nser++;
    }
    b->extra = ui_kit_label(root, &font_es_16, COLOR_MUTED, "Sin historial todavía");
    refresh(b);
    return root;
}

/* ---- stacks / conditional ---- */

static int natural_height(const cJSON *card)
{
    int cols, rows, start;
    ui_card_size(card, &cols, &rows, &start);
    return rows > 0 ? rows_height(rows) : 0;
}

static lv_obj_t *card_stack(lv_obj_t *parent, const cJSON *card, int height_px, const char *type)
{
    lv_obj_t *root = box(parent);
    lv_obj_set_size(root, LV_PCT(100), height_px > 0 ? height_px : LV_SIZE_CONTENT);
    const cJSON *cards = cJSON_GetObjectItem(card, "cards");
    if (!strcmp(type, "horizontal-stack")) {
        flex(root, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, UI_ROW_GAP);
    } else if (!strcmp(type, "grid")) {
        flex(root, LV_FLEX_FLOW_ROW_WRAP, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, UI_ROW_GAP);
    } else {
        flex(root, LV_FLEX_FLOW_COLUMN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, UI_ROW_GAP);
    }
    const cJSON *jc = cJSON_GetObjectItem(card, "columns");
    int cols = cJSON_IsNumber(jc) && jc->valueint > 0 ? jc->valueint : 3;
    const cJSON *c;
    cJSON_ArrayForEach(c, cards)
    {
        lv_obj_t *cell = box(root);
        if (!strcmp(type, "horizontal-stack")) {
            lv_obj_set_height(cell, LV_SIZE_CONTENT);
            lv_obj_set_flex_grow(cell, 1);
        } else if (!strcmp(type, "grid")) {
            lv_obj_set_size(cell, lv_pct((100 - 2 * (cols - 1)) / cols), LV_SIZE_CONTENT);
        } else {
            lv_obj_set_size(cell, LV_PCT(100), LV_SIZE_CONTENT);
        }
        ui_card_create(cell, c, natural_height(c));
    }
    return root;
}

static bool state_matches(const char *state, const cJSON *want)
{
    if (cJSON_IsString(want)) {
        return !strcmp(state, want->valuestring);
    }
    if (cJSON_IsArray(want)) {
        const cJSON *w;
        cJSON_ArrayForEach(w, want)
        {
            if (cJSON_IsString(w) && !strcmp(state, w->valuestring)) {
                return true;
            }
        }
    }
    if (cJSON_IsNumber(want)) {
        return strtof(state, NULL) == (float)want->valuedouble;
    }
    return false;
}

static bool cond_ok(const cJSON *conds)
{
    const cJSON *c;
    cJSON_ArrayForEach(c, conds)
    {
        const char *kind = str_of(c, "condition");
        const char *id = str_of(c, "entity");
        if (kind && strcmp(kind, "state") && strcmp(kind, "numeric_state")) {
            continue;  // screen, user, time…: always true on the panel
        }
        const ha_entity_t *e = ha_entity(ha_entity_find(id));
        const char *state = e ? e->state : "unavailable";
        const cJSON *want = cJSON_GetObjectItem(c, "state");
        const cJSON *not = cJSON_GetObjectItem(c, "state_not");
        if (want && !state_matches(state, want)) {
            return false;
        }
        if (not && state_matches(state, not)) {
            return false;
        }
        float v = strtof(state, NULL);
        const cJSON *above = cJSON_GetObjectItem(c, "above"), *below = cJSON_GetObjectItem(c, "below");
        if (cJSON_IsNumber(above) && !(v > above->valuedouble)) {
            return false;
        }
        if (cJSON_IsNumber(below) && !(v < below->valuedouble)) {
            return false;
        }
    }
    return true;
}

static lv_obj_t *card_conditional(lv_obj_t *parent, const cJSON *card, int height_px)
{
    lv_obj_t *root = box(parent);
    lv_obj_set_size(root, LV_PCT(100), height_px > 0 ? height_px : LV_SIZE_CONTENT);
    const cJSON *inner = cJSON_GetObjectItem(card, "card");
    if (inner) {
        ui_card_create(root, inner, height_px);
    }
    bind_t *b = bind_new(B_COND, NULL, root);
    if (b) {
        b->conditions = dup(card, "conditions");
        refresh(b);
    }
    return root;
}

lv_obj_t *ui_card_create(lv_obj_t *parent, const cJSON *card, int height_px)
{
    const char *type = str_of(card, "type");
    type = type ? type : "";
    if (!strcmp(type, "tile") || !strcmp(type, "humidifier") || !strcmp(type, "alarm-panel") ||
        !strcmp(type, "plant-status")) {
        return card_tile(parent, card, NULL, height_px);
    }
    const char *const *implied = implied_features(type);
    if (implied) {
        return card_tile(parent, card, implied, height_px);
    }
    if (!strcmp(type, "entities")) {
        return card_entities(parent, card, height_px);
    }
    if (!strcmp(type, "glance")) {
        return card_glance(parent, card, height_px);
    }
    if (!strcmp(type, "heading")) {
        return card_heading(parent, card, height_px);
    }
    if (!strcmp(type, "button")) {
        return card_button(parent, card, height_px);
    }
    if (!strcmp(type, "entity") || !strcmp(type, "sensor")) {
        return card_entity(parent, card, height_px, !strcmp(type, "sensor"));
    }
    if (!strcmp(type, "gauge")) {
        return card_gauge(parent, card, height_px);
    }
    if (!strcmp(type, "markdown")) {
        return card_markdown(parent, card, height_px);
    }
    if (!strcmp(type, "history-graph") || !strcmp(type, "statistics-graph")) {
        return card_history(parent, card, height_px);
    }
    if (!strcmp(type, "vertical-stack") || !strcmp(type, "horizontal-stack") || !strcmp(type, "grid")) {
        return card_stack(parent, card, height_px, type);
    }
    if (!strcmp(type, "conditional")) {
        return card_conditional(parent, card, height_px);
    }
    char text[96];
    snprintf(text, sizeof(text), "La tarjeta «%s» no está disponible en el panel",
             !strncmp(type, "custom:", 7) ? type + 7 : type);
    return placeholder(parent, height_px, "alert-circle-outline", text);
}
