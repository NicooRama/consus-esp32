#include "ui_home.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl_port.h"
#include "mdi_icons.h"
#include "ui_cards.h"
#include "ui_entity.h"
#include "ui_popup.h"
#include "ui_style.h"

#define SCREEN_W      800
#define SCREEN_H      480
#define HEADER_H      64
#define PAD           12
#define COLUMN_MIN    320  // a section column is 320-500 px, like Home Assistant
#define COLUMN_GAP    16
#define SECTION_GAP   20
#define GRID_COLUMNS  12   // per view column
#define MAX_ROWS      64
#define MAX_CARDS     64
#define MAX_VIEWS     8

static lv_obj_t *s_screen;
static lv_obj_t *s_tabs;
static lv_obj_t *s_content;
static lv_obj_t *s_status_dot;
static lv_obj_t *s_status;
static void (*s_on_back)(void);
static int s_view;
static char s_view_path[48];

/* ----------------------------------------------------------------------------------------
 * Icons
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
    // MDI_ICONS is sorted by name.
    int lo = 0, hi = (int)(sizeof(MDI_ICONS) / sizeof(MDI_ICONS[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = strcmp(MDI_ICONS[mid].name, name);
        if (c == 0) {
            utf8(MDI_ICONS[mid].cp, out);
            return true;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return false;
}

/* ----------------------------------------------------------------------------------------
 * Grid helpers
 * ------------------------------------------------------------------------------------- */

static void free_dsc(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

// Grid with n equal columns and the given rows. The descriptors live as long as the object.
static void set_grid(lv_obj_t *obj, int ncols, const int32_t *rows, int nrows, int col_gap, int row_gap)
{
    int32_t *dsc = lv_malloc(sizeof(int32_t) * (ncols + 1 + nrows + 1));
    for (int i = 0; i < ncols; i++) {
        dsc[i] = LV_GRID_FR(1);
    }
    dsc[ncols] = LV_GRID_TEMPLATE_LAST;
    int32_t *rdsc = dsc + ncols + 1;
    memcpy(rdsc, rows, sizeof(int32_t) * nrows);
    rdsc[nrows] = LV_GRID_TEMPLATE_LAST;
    lv_obj_set_grid_dsc_array(obj, dsc, rdsc);
    lv_obj_set_style_pad_column(obj, col_gap, 0);
    lv_obj_set_style_pad_row(obj, row_gap, 0);
    lv_obj_add_event_cb(obj, free_dsc, LV_EVENT_DELETE, dsc);
}

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* ----------------------------------------------------------------------------------------
 * Sections (consus-ha SectionsView: 12 columns per view column, 56 px rows, dense)
 * ------------------------------------------------------------------------------------- */

typedef struct {
    const cJSON *card;
    int row, col, w, h;
    bool autoh;
} placed_t;

static bool fits(const uint32_t *occ, int r, int c, int w, int h)
{
    uint32_t mask = ((w >= 32 ? 0xFFFFFFFFu : ((1u << w) - 1)) << c);
    for (int i = r; i < r + h; i++) {
        if (i >= MAX_ROWS || (occ[i] & mask)) {
            return false;
        }
    }
    return true;
}

static void render_section(lv_obj_t *parent, const cJSON *section, int span)
{
    const int total = GRID_COLUMNS * span;
    static uint32_t occ[MAX_ROWS];
    static placed_t placed[MAX_CARDS];
    memset(occ, 0, sizeof(occ));
    int n = 0, nrows = 0;

    // Optional section title (older sections), full width on top.
    const char *title = str_of(section, "title");

    const cJSON *card;
    cJSON_ArrayForEach(card, cJSON_GetObjectItem(section, "cards"))
    {
        if (n == MAX_CARDS) {
            break;
        }
        int cols, rows, start;
        ui_card_size(card, &cols, &rows, &start);
        int w = cols <= 0 || cols > total ? total : cols;
        int h = rows > 0 ? rows : 1;
        int r0 = title ? 1 : 0;
        bool done = false;
        for (int r = r0; r < MAX_ROWS && !done; r++) {
            if (start > 0) {
                int c = start - 1 > total - w ? total - w : start - 1;
                if (fits(occ, r, c, w, h)) {
                    placed[n] = (placed_t){card, r, c, w, h, rows <= 0};
                    done = true;
                }
            } else {
                for (int c = 0; c + w <= total && !done; c++) {
                    if (fits(occ, r, c, w, h)) {
                        placed[n] = (placed_t){card, r, c, w, h, rows <= 0};
                        done = true;
                    }
                }
            }
        }
        if (!done) {
            continue;
        }
        placed_t *p = &placed[n++];
        uint32_t mask = ((p->w >= 32 ? 0xFFFFFFFFu : ((1u << p->w) - 1)) << p->col);
        for (int i = p->row; i < p->row + p->h; i++) {
            occ[i] |= mask;
        }
        nrows = p->row + p->h > nrows ? p->row + p->h : nrows;
    }
    if (title) {
        nrows = nrows < 1 ? 1 : nrows;
    }

    int32_t rows[MAX_ROWS];
    for (int i = 0; i < nrows; i++) {
        rows[i] = UI_ROW_H;
    }
    for (int i = 0; i < n; i++) {
        if (placed[i].autoh) {
            rows[placed[i].row] = LV_GRID_CONTENT;
        }
    }
    if (title) {
        rows[0] = LV_GRID_CONTENT;
    }

    lv_obj_t *grid = box(parent);
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_layout(grid, LV_LAYOUT_GRID);
    set_grid(grid, total, rows, nrows, UI_ROW_GAP, UI_ROW_GAP);

    if (title) {
        lv_obj_t *t = lv_label_create(grid);
        lv_obj_set_style_text_font(t, &font_es_20, 0);
        lv_obj_set_style_text_color(t, COLOR_TEXT, 0);
        lv_obj_set_style_pad_top(t, 6, 0);
        lv_label_set_text(t, title);
        lv_obj_set_grid_cell(t, LV_GRID_ALIGN_STRETCH, 0, total, LV_GRID_ALIGN_START, 0, 1);
    }
    for (int i = 0; i < n; i++) {
        const placed_t *p = &placed[i];
        int height = p->autoh ? 0 : p->h * UI_ROW_H + (p->h - 1) * UI_ROW_GAP;
        lv_obj_t *o = ui_card_create(grid, p->card, height);
        lv_obj_set_grid_cell(o, LV_GRID_ALIGN_STRETCH, p->col, p->w, LV_GRID_ALIGN_START, p->row, p->h);
    }
}

static void render_sections(const cJSON *view, const cJSON *sections)
{
    const cJSON *jmax = cJSON_GetObjectItem(view, "max_columns");
    int max = cJSON_IsNumber(jmax) && jmax->valueint > 0 ? jmax->valueint : 4;
    int width = SCREEN_W - 2 * PAD;
    int fit = (width + COLUMN_GAP) / (COLUMN_MIN + COLUMN_GAP);
    int ncols = fit < 1 ? 1 : fit > max ? max : fit;

    // Row-major placement of the sections (dense only if the view asks for it).
    bool dense = cJSON_IsTrue(cJSON_GetObjectItem(view, "dense_section_placement"));
    static uint32_t occ[MAX_ROWS];
    memset(occ, 0, sizeof(occ));
    int nrows = 0, cur_r = 0, cur_c = 0;
    typedef struct {
        const cJSON *s;
        int r, c, span;
    } sp_t;
    static sp_t sp[32];
    int n = 0;
    const cJSON *s;
    cJSON_ArrayForEach(s, sections)
    {
        if (n == 32) {
            break;
        }
        const cJSON *js = cJSON_GetObjectItem(s, "column_span");
        int span = cJSON_IsNumber(js) && js->valueint > 1 ? js->valueint : 1;
        span = span > ncols ? ncols : span;
        int r = dense ? 0 : cur_r, c = dense ? 0 : cur_c;
        for (;; c++) {
            if (c + span > ncols) {
                c = 0;
                r++;
            }
            if (r >= MAX_ROWS) {
                break;
            }
            if (fits(occ, r, c, span, 1)) {
                break;
            }
        }
        if (r >= MAX_ROWS) {
            break;
        }
        occ[r] |= ((1u << span) - 1) << c;
        sp[n++] = (sp_t){s, r, c, span};
        cur_r = r;
        cur_c = c + span;
        nrows = r + 1 > nrows ? r + 1 : nrows;
    }

    int32_t rows[MAX_ROWS];
    for (int i = 0; i < nrows; i++) {
        rows[i] = LV_GRID_CONTENT;
    }
    lv_obj_t *grid = box(s_content);
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_layout(grid, LV_LAYOUT_GRID);
    set_grid(grid, ncols, rows, nrows, COLUMN_GAP, SECTION_GAP);
    for (int i = 0; i < n; i++) {
        lv_obj_t *cell = box(grid);
        lv_obj_set_grid_cell(cell, LV_GRID_ALIGN_STRETCH, sp[i].c, sp[i].span, LV_GRID_ALIGN_START, sp[i].r, 1);
        lv_obj_set_height(cell, LV_SIZE_CONTENT);
        render_section(cell, sp[i].s, sp[i].span);
    }
}

/* ----------------------------------------------------------------------------------------
 * Views and tabs
 * ------------------------------------------------------------------------------------- */

static void message(const char *icon, const char *text)
{
    lv_obj_t *m = box(s_content);
    lv_obj_set_size(m, LV_PCT(100), 300);
    lv_obj_set_flex_flow(m, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(m, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(m, 12, 0);
    ui_kit_icon(m, &font_mdi_36, icon, COLOR_MUTED);
    lv_obj_t *l = ui_kit_label(m, &font_es_20, COLOR_MUTED, text);
    lv_obj_set_width(l, 560);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
}

static void render_view(void)
{
    ui_cards_clear();
    lv_obj_clean(s_content);
    lv_obj_scroll_to_y(s_content, 0, LV_ANIM_OFF);

    const cJSON *config = ha_dashboard();
    if (!config) {
        message("home", "Conectando con consus-ha…");
        return;
    }
    const cJSON *views = cJSON_GetObjectItem(config, "views");
    const cJSON *view = cJSON_GetArrayItem(views, s_view);
    if (!view) {
        message("view-dashboard-outline",
                "El panel «" HA_DASHBOARD "» está vacío. Armalo en consus-ha → Paneles.");
        return;
    }
    const cJSON *sections = cJSON_GetObjectItem(view, "sections");
    const char *type = str_of(view, "type");
    if (cJSON_IsArray(sections)) {
        if (cJSON_GetArraySize(sections) == 0) {
            message("view-dashboard-outline", "Esta vista no tiene tarjetas todavía.");
            return;
        }
        render_sections(view, sections);
        return;
    }
    const cJSON *cards = cJSON_GetObjectItem(view, "cards");
    if (type && !strcmp(type, "panel")) {
        // Panel view: its first card, full size.
        const cJSON *first = cJSON_GetArrayItem(cards, 0);
        if (first) {
            ui_card_create(s_content, first, SCREEN_H - HEADER_H - 2 * PAD);
        }
        return;
    }
    // Classic (masonry) view: like consus-ha, one implicit section with all the cards.
    cJSON *implicit = cJSON_CreateObject();
    cJSON_AddItemReferenceToObject(implicit, "cards", (cJSON *)cards);
    cJSON *list = cJSON_CreateArray();
    cJSON_AddItemToArray(list, implicit);
    cJSON *v = cJSON_CreateObject();
    cJSON_AddNumberToObject(v, "max_columns", 1);
    render_sections(v, list);
    cJSON_Delete(v);
    cJSON_Delete(list);
}

static void tab_clicked(lv_event_t *e);

static void render_tabs(void)
{
    lv_obj_clean(s_tabs);
    const cJSON *config = ha_dashboard();
    const cJSON *views = cJSON_GetObjectItem(config, "views");
    int n = cJSON_GetArraySize(views);
    if (n <= 1) {
        const char *title = str_of(config, "title");
        const cJSON *v0 = cJSON_GetArrayItem(views, 0);
        const char *vt = str_of(v0, "title");
        lv_obj_t *l = ui_kit_label(s_tabs, &font_es_28, COLOR_TEXT, vt && n == 1 ? vt : title ? title : "Casa");
        ui_kit_one_line(l);
        return;
    }
    for (int i = 0; i < n && i < MAX_VIEWS; i++) {
        const cJSON *v = cJSON_GetArrayItem(views, i);
        const char *title = str_of(v, "title");
        const char *icon = str_of(v, "icon");
        lv_obj_t *t = lv_button_create(s_tabs);
        lv_obj_set_height(t, 44);
        lv_obj_set_width(t, LV_SIZE_CONTENT);
        lv_obj_set_style_radius(t, 22, 0);
        lv_obj_set_style_shadow_width(t, 0, 0);
        lv_obj_set_style_pad_hor(t, 16, 0);
        lv_obj_set_style_pad_ver(t, 0, 0);
        lv_obj_set_flex_flow(t, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(t, 8, 0);
        bool sel = i == s_view;
        lv_obj_set_style_bg_color(t, sel ? lv_color_hex(0x2B3442) : COLOR_BG, 0);
        lv_color_t fg = sel ? COLOR_TEXT : COLOR_MUTED;
        if (icon) {
            ui_kit_icon(t, &font_mdi_24, icon, fg);
        }
        if (title || !icon) {
            char fallback[16];
            snprintf(fallback, sizeof(fallback), "Vista %d", i + 1);
            ui_kit_label(t, &font_es_20, fg, title ? title : fallback);
        }
        lv_obj_add_event_cb(t, tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

static void select_view(int i)
{
    const cJSON *views = cJSON_GetObjectItem(ha_dashboard(), "views");
    const cJSON *v = cJSON_GetArrayItem(views, i);
    s_view = v ? i : 0;
    snprintf(s_view_path, sizeof(s_view_path), "%s", str_of(v, "path") ? str_of(v, "path") : "");
    ui_popup_close();
    render_tabs();
    render_view();
}

static void tab_clicked(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    ha_lock();
    select_view(i);
    ha_unlock();
}

// Lovelace "navigate" actions: "/panel-esp32/<view path or index>" (or just the last part).
static void navigate(const char *path)
{
    const char *last = strrchr(path, '/');
    last = last ? last + 1 : path;
    if (*last == '#') {
        last++;
    }
    ha_lock();
    const cJSON *views = cJSON_GetObjectItem(ha_dashboard(), "views");
    int n = cJSON_GetArraySize(views), target = -1;
    for (int i = 0; i < n && target < 0; i++) {
        const char *p = str_of(cJSON_GetArrayItem(views, i), "path");
        if (p && !strcmp(p, last)) {
            target = i;
        }
    }
    if (target < 0 && *last >= '0' && *last <= '9') {
        target = atoi(last);
    }
    if (target >= 0 && target < n) {
        select_view(target);
    }
    ha_unlock();
}

/* ----------------------------------------------------------------------------------------
 * Screen
 * ------------------------------------------------------------------------------------- */

static void back_clicked(lv_event_t *e)
{
    ui_popup_close();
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

    // Header: [<] [tabs / title …] [status]
    lv_obj_t *back = ui_kit_round_button(s_screen, "chevron-left", 44, back_clicked, NULL);
    lv_obj_set_style_bg_opa(back, LV_OPA_TRANSP, 0);
    lv_obj_set_pos(back, 8, (HEADER_H - 44) / 2);

    s_tabs = box(s_screen);
    lv_obj_set_pos(s_tabs, 60, 0);
    lv_obj_set_size(s_tabs, SCREEN_W - 60 - 200, HEADER_H);
    lv_obj_set_flex_flow(s_tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_tabs, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_tabs, 6, 0);
    lv_obj_add_flag(s_tabs, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_tabs, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(s_tabs, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *st = box(s_screen);
    lv_obj_set_size(st, 190, HEADER_H);
    lv_obj_align(st, LV_ALIGN_TOP_RIGHT, -PAD, 0);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st, 8, 0);
    s_status = ui_kit_label(st, &font_es_16, COLOR_MUTED, "");
    ui_kit_one_line(s_status);
    lv_obj_set_style_max_width(s_status, 166, 0);
    s_status_dot = box(st);
    lv_obj_set_size(s_status_dot, 10, 10);
    lv_obj_set_style_radius(s_status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_status_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_status_dot, COLOR_MUTED, 0);

    s_content = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_content);
    lv_obj_set_pos(s_content, 0, HEADER_H);
    lv_obj_set_size(s_content, SCREEN_W, SCREEN_H - HEADER_H);
    lv_obj_set_style_pad_hor(s_content, PAD, 0);
    lv_obj_set_style_pad_bottom(s_content, 16, 0);
    lv_obj_set_flex_flow(s_content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_content, LV_DIR_VER);
    lv_obj_add_flag(s_content, LV_OBJ_FLAG_SCROLLABLE);

    ui_popup_init();
    ui_entity_set_handlers(ui_popup_open, navigate);

    ha_lock();
    render_tabs();
    render_view();
    ha_unlock();
    return s_screen;
}

void ui_home_on_layout(void)
{
    if (lvgl_port_lock(-1)) {
        ha_lock();
        // Stay on the same view (by path) if it still exists.
        const cJSON *views = cJSON_GetObjectItem(ha_dashboard(), "views");
        int keep = 0;
        for (int i = 0; i < cJSON_GetArraySize(views); i++) {
            const char *p = str_of(cJSON_GetArrayItem(views, i), "path");
            if (p && s_view_path[0] && !strcmp(p, s_view_path)) {
                keep = i;
            }
        }
        select_view(keep);
        ha_unlock();
        lvgl_port_unlock();
    }
}

void ui_home_on_entity(int index)
{
    if (lvgl_port_lock(-1)) {
        ui_cards_refresh_entity(index);
        ui_popup_refresh(index);
        lvgl_port_unlock();
    }
}

void ui_home_on_data(void)
{
    if (lvgl_port_lock(-1)) {
        ui_cards_refresh_data();
        ui_popup_refresh_data();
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
    case HA_CONNECTED: color = COLOR_OK; break;
    case HA_ERROR: text = detail ? detail : "Error"; color = COLOR_ERROR; break;
    }
    if (lvgl_port_lock(-1)) {
        lv_label_set_text(s_status, text);
        lv_obj_set_style_text_color(s_status, status == HA_ERROR ? COLOR_ERROR : COLOR_MUTED, 0);
        lv_obj_set_style_bg_color(s_status_dot, color, 0);
        lvgl_port_unlock();
    }
}
