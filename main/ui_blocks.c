#include "ui_blocks.h"

#include <stdlib.h>
#include <string.h>

#include "backend.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl_port.h"
#include "ui_style.h"

static const char *TAG = "ui_blocks";

#define CARD_ICON   56
#define ROW_ICON    28
#define MAX_DEPTH   3
#define MAX_THUMBS  48   // per render; more icons than this stay blank

#define COLOR_BLOCK     lv_color_hex(0x1F2632)
#define COLOR_BLOCK_ROW lv_color_hex(0x283040)
#define COLOR_ICON_BG   lv_color_hex(0x2E3746)

typedef struct {
    uint32_t gen;
    lv_obj_t *img;
    int size;
    char *url;
} thumb_req_t;

// Bumped on every render: thumbnails of older renders are dropped (their widgets are gone).
static uint32_t s_gen;
static QueueHandle_t s_queue;
// Pixel buffers of the current render, freed on the next one.
static lv_image_dsc_t *s_dscs[MAX_THUMBS];
static int s_ndscs;
static int s_requested;

static const char *str_prop(const cJSON *props, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(props, key);
    return cJSON_IsString(v) && v->valuestring[0] ? v->valuestring : NULL;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *s)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_label_set_text(l, s);
    return l;
}

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

// Placeholder disc/square for the icon; the thumbnail lands in it when it arrives.
static void icon_slot(lv_obj_t *parent, const char *url, int size, bool round)
{
    lv_obj_t *slot = box(parent);
    lv_obj_set_size(slot, size, size);
    lv_obj_set_style_radius(slot, round ? LV_RADIUS_CIRCLE : 6, 0);
    lv_obj_set_style_bg_color(slot, COLOR_ICON_BG, 0);
    lv_obj_set_style_bg_opa(slot, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(slot, true, 0);

    lv_obj_t *img = lv_image_create(slot);
    lv_obj_center(img);

    if (s_requested >= MAX_THUMBS) {
        return;
    }
    thumb_req_t req = {.gen = s_gen, .img = img, .size = size, .url = strdup(url)};
    if (req.url && xQueueSend(s_queue, &req, 0) == pdTRUE) {
        s_requested++;
    } else {
        free(req.url);
    }
}

// Icon (optional) + a column with the two texts. `desc_first`: card-row shows the
// description as a small caption above the title.
static void header(lv_obj_t *parent, const cJSON *props, int icon_size, bool round, bool desc_first)
{
    const char *title = str_prop(props, "title");
    const char *desc = str_prop(props, "description");
    const char *icon = str_prop(props, "icon");

    lv_obj_t *row = box(parent);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 12, 0);

    if (icon) {
        icon_slot(row, icon, icon_size, round);
    }
    lv_obj_t *col = box(row);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 2, 0);

    if (desc_first && desc) {
        text(col, &font_es_16, COLOR_MUTED, desc);
    }
    if (title) {
        text(col, &font_es_20, COLOR_TEXT, title);
    }
    if (!desc_first && desc) {
        text(col, &font_es_16, COLOR_MUTED, desc);
    }
}

static void render_block(lv_obj_t *parent, const cJSON *block, int depth);

static void render_card(lv_obj_t *parent, const cJSON *props, int depth)
{
    lv_obj_t *card = box(parent);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, COLOR_BLOCK, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_set_style_pad_row(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);

    header(card, props, CARD_ICON, true, false);

    const cJSON *items = cJSON_GetObjectItem(props, "items");
    if (cJSON_GetArraySize(items) > 0) {
        lv_obj_t *sep = box(card);
        lv_obj_set_size(sep, LV_PCT(100), 1);
        lv_obj_set_style_bg_color(sep, COLOR_BORDER, 0);
        lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
        const cJSON *item;
        cJSON_ArrayForEach(item, items)
        {
            render_block(card, item, depth + 1);
        }
    }
}

static void render_row(lv_obj_t *parent, const cJSON *props)
{
    lv_obj_t *row = box(parent);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(row, COLOR_BLOCK_ROW, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 10, 0);
    lv_obj_set_style_pad_hor(row, 10, 0);
    lv_obj_set_style_pad_ver(row, 8, 0);
    header(row, props, ROW_ICON, false, true);
}

static void render_block(lv_obj_t *parent, const cJSON *block, int depth)
{
    const char *component = str_prop(block, "component");
    const cJSON *props = cJSON_GetObjectItem(block, "props");
    if (!component || !cJSON_IsObject(props) || depth > MAX_DEPTH) {
        return;
    }
    if (!strcmp(component, "card")) {
        render_card(parent, props, depth);
    } else if (!strcmp(component, "card-row")) {
        render_row(parent, props);
    } else {
        ESP_LOGD(TAG, "skipping unknown component '%s'", component);
    }
}

void ui_blocks_render(lv_obj_t *parent, const cJSON *blocks)
{
    s_gen++;
    lv_obj_clean(parent);
    // The widgets showing them are gone, so the old pixel buffers can go too.
    for (int i = 0; i < s_ndscs; i++) {
        heap_caps_free((void *)s_dscs[i]->data);
        heap_caps_free(s_dscs[i]);
    }
    s_ndscs = 0;
    s_requested = 0;

    // Pending requests of the previous render: drop them.
    thumb_req_t req;
    while (s_queue && xQueueReceive(s_queue, &req, 0) == pdTRUE) {
        free(req.url);
    }

    const cJSON *block;
    cJSON_ArrayForEach(block, blocks)
    {
        render_block(parent, block, 0);
    }
    lv_obj_set_height(parent, LV_SIZE_CONTENT);
    if (blocks) {
        ESP_LOGI(TAG, "rendered %d blocks, %d icons queued", cJSON_GetArraySize(blocks), s_requested);
    }
}

static void thumb_task(void *arg)
{
    for (;;) {
        thumb_req_t req;
        xQueueReceive(s_queue, &req, portMAX_DELAY);
        if (req.gen != s_gen) {
            free(req.url);
            continue;
        }
        const size_t bytes = (size_t)req.size * req.size * 3;
        uint8_t *px = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        lv_image_dsc_t *dsc = heap_caps_calloc(1, sizeof(*dsc), MALLOC_CAP_SPIRAM);
        backend_result_t r = px && dsc ? backend_thumb(req.url, req.size, px, bytes) : BACKEND_ERROR;
        free(req.url);
        bool used = false;
        if (r == BACKEND_OK) {
            dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
            dsc->header.cf = LV_COLOR_FORMAT_RGB565A8;
            dsc->header.w = req.size;
            dsc->header.h = req.size;
            dsc->header.stride = req.size * 2;
            dsc->data_size = bytes;
            dsc->data = px;
            if (lvgl_port_lock(-1)) {
                if (req.gen == s_gen && s_ndscs < MAX_THUMBS) {
                    s_dscs[s_ndscs++] = dsc;
                    lv_image_set_src(req.img, dsc);
                    used = true;
                }
                lvgl_port_unlock();
            }
        }
        if (!used) {
            heap_caps_free(px);
            heap_caps_free(dsc);
        }
    }
}

void ui_blocks_init(void)
{
    s_queue = xQueueCreate(MAX_THUMBS, sizeof(thumb_req_t));
    if (!s_queue || xTaskCreatePinnedToCoreWithCaps(thumb_task, "thumbs", 6144, NULL, 2, NULL, 0,
                                                    MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "could not start the thumbnail task");
    }
}
