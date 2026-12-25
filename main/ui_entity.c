#include "ui_entity.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_home.h"

static void (*s_more_info)(int entity);
static void (*s_navigate)(const char *path);

void ui_entity_set_handlers(void (*more_info)(int entity), void (*navigate)(const char *path))
{
    s_more_info = more_info;
    s_navigate = navigate;
}

static bool is(const ha_entity_t *e, const char *domain)
{
    return !strcmp(e->domain, domain);
}

static bool st(const ha_entity_t *e, const char *state)
{
    return !strcmp(e->state, state);
}

bool ui_ent_unavailable(const ha_entity_t *e)
{
    return !e || !e->exists || st(e, "unavailable") ||
           (st(e, "unknown") && !is(e, "scene") && !is(e, "button") && !is(e, "input_button"));
}

bool ui_ent_active(const ha_entity_t *e)
{
    if (!e || !e->has_state || ui_ent_unavailable(e)) {
        return false;
    }
    if (is(e, "climate")) {
        return !st(e, "off");
    }
    if (is(e, "cover")) {
        return st(e, "open") || st(e, "opening") || st(e, "closing");
    }
    if (is(e, "media_player")) {
        return st(e, "playing") || st(e, "paused") || st(e, "on");
    }
    if (is(e, "lock")) {
        return st(e, "unlocked") || st(e, "open");
    }
    if (is(e, "timer")) {
        return st(e, "active");
    }
    if (is(e, "vacuum")) {
        return st(e, "cleaning");
    }
    return st(e, "on");
}

bool ui_ent_toggleable(const ha_entity_t *e)
{
    return e && (is(e, "light") || is(e, "switch") || is(e, "fan") || is(e, "input_boolean") ||
                 is(e, "automation"));
}

bool ui_ent_runnable(const ha_entity_t *e)
{
    return e && (is(e, "scene") || is(e, "script") || is(e, "button") || is(e, "input_button"));
}

lv_color_t ui_ent_color(const ha_entity_t *e)
{
    static const struct {
        const char *domain;
        uint32_t rgb;
    } map[] = {
        {"light", 0xF5B544},   {"switch", 0x4CC2FF},       {"climate", 0xFF8A4C},       {"cover", 0xA78BFA},
        {"fan", 0x2DD4BF},     {"media_player", 0xF472B6}, {"lock", 0x34D399},          {"vacuum", 0x2DD4BF},
        {"sensor", 0x38BDF8},  {"binary_sensor", 0xFB7185}, {"scene", 0xC084FC},        {"script", 0x818CF8},
        {"automation", 0x60A5FA}, {"input_boolean", 0x4CC2FF}, {"button", 0x818CF8}, {"input_button", 0x818CF8},
        {"timer", 0xFBBF24},
    };
    if (!e) {
        return lv_color_hex(0x94A3B8);
    }
    if (is(e, "climate") && st(e, "cool")) {
        return lv_color_hex(0x4CA8FF);
    }
    if (is(e, "lock") && !st(e, "locked")) {
        return lv_color_hex(0xFBBF24);
    }
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (is(e, map[i].domain)) {
            return lv_color_hex(map[i].rgb);
        }
    }
    return lv_color_hex(0x94A3B8);
}

const char *ui_ent_name(const ha_entity_t *e, const char *override)
{
    if (override && override[0]) {
        return override;
    }
    if (!e) {
        return "";
    }
    return e->reg_name[0] ? e->reg_name : e->name[0] ? e->name : e->id;
}

const char *ui_hvac_label(const char *mode)
{
    static const char *const map[][2] = {
        {"off", "Apagado"}, {"heat", "Calor"}, {"cool", "Frío"},     {"auto", "Auto"},
        {"heat_cool", "Calor/frío"}, {"dry", "Seco"}, {"fan_only", "Ventilación"}, {"fan", "Ventilación"},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (!strcmp(mode, map[i][0])) {
            return map[i][1];
        }
    }
    return mode;
}

const char *ui_hvac_icon(const char *mode)
{
    if (!strcmp(mode, "off")) {
        return "power";
    }
    if (!strcmp(mode, "heat")) {
        return "fire";
    }
    if (!strcmp(mode, "cool")) {
        return "snowflake";
    }
    if (!strcmp(mode, "dry")) {
        return "water-percent";
    }
    if (!strcmp(mode, "fan_only") || !strcmp(mode, "fan")) {
        return "fan";
    }
    if (!strcmp(mode, "heat_cool")) {
        return "sun-snowflake";
    }
    return "thermostat-auto";
}

// consus-ha stateIcon()
static const char *state_icon(const ha_entity_t *e)
{
    bool on = ui_ent_active(e);
    const char *dc = e->device_class;
    if (is(e, "light")) {
        return on ? "lightbulb-on" : "lightbulb-outline";
    }
    if (is(e, "switch")) {
        if (!strcmp(dc, "switch")) {
            return on ? "toggle-switch" : "toggle-switch-off";
        }
        return on ? "power-plug" : "power-plug-off";
    }
    if (is(e, "input_boolean")) {
        return on ? "toggle-switch" : "toggle-switch-off";
    }
    if (is(e, "cover")) {
        if (!strcmp(dc, "garage")) return on ? "garage-open" : "garage";
        if (!strcmp(dc, "curtain")) return on ? "curtains" : "curtains-closed";
        if (!strcmp(dc, "blind")) return on ? "blinds-horizontal" : "blinds-horizontal-closed";
        if (!strcmp(dc, "shade")) return on ? "roller-shade" : "roller-shade-closed";
        if (!strcmp(dc, "window")) return on ? "window-open" : "window-closed";
        if (!strcmp(dc, "door")) return on ? "door-open" : "door-closed";
        if (!strcmp(dc, "gate")) return on ? "gate-open" : "gate";
        return on ? "window-shutter-open" : "window-shutter";
    }
    if (is(e, "lock")) {
        return st(e, "locked") ? "lock" : "lock-open-variant";
    }
    if (is(e, "fan")) {
        return on ? "fan" : "fan-off";
    }
    if (is(e, "media_player")) {
        if (!strcmp(dc, "speaker")) return on ? "speaker" : "speaker-off";
        return on ? "television" : "television-off";
    }
    if (is(e, "climate")) {
        if (st(e, "heat")) return "fire";
        if (st(e, "cool")) return "snowflake";
        if (st(e, "auto") || st(e, "heat_cool")) return "thermostat-auto";
        return "thermostat";
    }
    if (is(e, "timer")) {
        return on ? "timer" : "timer-outline";
    }
    if (is(e, "binary_sensor")) {
        bool b = st(e, "on");
        if (!strcmp(dc, "door") || !strcmp(dc, "garage_door")) return b ? "door-open" : "door-closed";
        if (!strcmp(dc, "window") || !strcmp(dc, "opening")) return b ? "window-open-variant" : "window-closed-variant";
        if (!strcmp(dc, "motion") || !strcmp(dc, "occupancy") || !strcmp(dc, "presence"))
            return b ? "motion-sensor" : "motion-sensor-off";
        if (!strcmp(dc, "moisture")) return b ? "water-alert" : "water-off";
        if (!strcmp(dc, "smoke")) return b ? "smoke-detector-variant-alert" : "smoke-detector-variant";
        if (!strcmp(dc, "battery")) return b ? "battery-alert" : "battery";
        if (!strcmp(dc, "connectivity")) return b ? "lan-connect" : "lan-disconnect";
        return b ? "checkbox-marked-circle" : "checkbox-blank-circle-outline";
    }
    if (is(e, "sensor")) {
        if (!strcmp(dc, "temperature")) return "thermometer";
        if (!strcmp(dc, "humidity")) return "water-percent";
        if (!strcmp(dc, "power")) return "flash";
        if (!strcmp(dc, "energy")) return "lightning-bolt";
        if (!strcmp(dc, "battery")) return "battery";
        if (!strcmp(dc, "illuminance")) return "brightness-5";
        if (!strcmp(dc, "pressure")) return "gauge";
        if (!strcmp(dc, "carbon_dioxide")) return "molecule-co2";
        if (!strcmp(dc, "voltage")) return "sine-wave";
        if (!strcmp(dc, "current")) return "current-ac";
        if (!strcmp(dc, "timestamp")) return "clock-outline";
        return "eye";
    }
    static const char *const domain_icons[][2] = {
        {"vacuum", "robot-vacuum"},  {"scene", "palette"},          {"script", "script-text"},
        {"automation", "robot"},     {"input_number", "ray-vertex"}, {"number", "ray-vertex"},
        {"input_select", "format-list-bulleted"}, {"select", "format-list-bulleted"},
        {"input_button", "gesture-tap-button"}, {"button", "gesture-tap-button"}, {"counter", "counter"},
        {"person", "account"},       {"sun", "white-balance-sunny"}, {"weather", "weather-partly-cloudy"},
        {"remote", "remote"},        {"input_text", "form-textbox"}, {"input_datetime", "calendar-clock"},
    };
    for (size_t i = 0; i < sizeof(domain_icons) / sizeof(domain_icons[0]); i++) {
        if (is(e, domain_icons[i][0])) {
            return domain_icons[i][1];
        }
    }
    return "shape";
}

void ui_ent_glyph(const ha_entity_t *e, const char *override, char out[5])
{
    if (ui_mdi_glyph(override, out)) {
        return;
    }
    if (e && (ui_mdi_glyph(e->icon, out) || ui_mdi_glyph(state_icon(e), out))) {
        return;
    }
    ui_mdi_glyph(e ? "shape" : "alert-circle-outline", out);
}

void ui_fmt_num(float v, int decimals, char *out, size_t size)
{
    if (isnan(v)) {
        snprintf(out, size, "–");
        return;
    }
    snprintf(out, size, "%.*f", decimals, v);
    char *dot = strchr(out, '.');
    if (dot) {
        char *end = out + strlen(out) - 1;
        while (end > dot && *end == '0') {
            *end-- = '\0';
        }
        if (end == dot) {
            *dot = '\0';
        } else {
            *dot = ',';
        }
    }
    if (!strcmp(out, "-0")) {
        snprintf(out, size, "0");
    }
}

static bool tight_unit(const char *unit)
{
    return unit[0] == '\0' || !strcmp(unit, "%") || !strncmp(unit, "°", strlen("°"));
}

void ui_ent_value(const ha_entity_t *e, char *value, size_t vsize, char *unit, size_t usize)
{
    unit[0] = '\0';
    if (!e || !e->exists) {
        snprintf(value, vsize, "–");
        return;
    }
    float v = isnan(e->temp_target) || !is(e, "climate") ? NAN : e->temp_target;
    if (is(e, "climate")) {
        v = !isnan(e->temp_current) ? e->temp_current : e->temp_target;
        ui_fmt_num(v, 1, value, vsize);
        snprintf(unit, usize, "°C");
        return;
    }
    char *end;
    v = strtof(e->state, &end);
    if (e->state[0] && *end == '\0') {
        ui_fmt_num(v, fabsf(v) >= 100 ? 0 : 1, value, vsize);
        snprintf(unit, usize, "%s", e->unit);
        return;
    }
    ui_ent_state_text(e, value, vsize);
}

static const char *lookup(const char *s, const char *const map[][2], size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(s, map[i][0])) {
            return map[i][1];
        }
    }
    return s;
}
#define LOOKUP(s, map) lookup((s), (map), sizeof(map) / sizeof((map)[0]))

// consus-ha formatState()
void ui_ent_state_text(const ha_entity_t *e, char *out, size_t size)
{
    char num[16];
    if (!e || !e->exists) {
        snprintf(out, size, "%s", ha_loaded() ? "No existe" : "…");
        return;
    }
    if (!e->has_state) {
        snprintf(out, size, "…");
        return;
    }
    const char *s = e->state;
    if (st(e, "unavailable")) {
        snprintf(out, size, "No disponible");
        return;
    }
    if (st(e, "unknown")) {
        snprintf(out, size, "%s", is(e, "scene") || is(e, "button") || is(e, "input_button") ? "Sin usar todavía"
                                                                                               : "Desconocido");
        return;
    }
    if (is(e, "light")) {
        if (!st(e, "on")) {
            snprintf(out, size, "Apagada");
        } else if (e->brightness >= 0) {
            snprintf(out, size, "%d%%", (e->brightness * 100 + 127) / 255);
        } else {
            snprintf(out, size, "Encendida");
        }
    } else if (is(e, "fan")) {
        if (!st(e, "on")) {
            snprintf(out, size, "Apagado");
        } else if (e->percentage >= 0) {
            snprintf(out, size, "%d%%", e->percentage);
        } else {
            snprintf(out, size, "Encendido");
        }
    } else if (is(e, "switch") || is(e, "input_boolean") || is(e, "automation")) {
        snprintf(out, size, "%s", st(e, "on") ? "Encendido" : "Apagado");
    } else if (is(e, "climate")) {
        if (st(e, "off")) {
            if (!isnan(e->temp_current)) {
                ui_fmt_num(e->temp_current, 1, num, sizeof(num));
                snprintf(out, size, "Apagado · %s°", num);
            } else {
                snprintf(out, size, "Apagado");
            }
        } else if (!isnan(e->temp_target)) {
            ui_fmt_num(e->temp_target, 1, num, sizeof(num));
            snprintf(out, size, "%s · %s°", ui_hvac_label(s), num);
        } else {
            snprintf(out, size, "%s", ui_hvac_label(s));
        }
    } else if (is(e, "cover")) {
        static const char *const map[][2] = {
            {"open", "Abierta"}, {"closed", "Cerrada"}, {"opening", "Abriendo…"}, {"closing", "Cerrando…"}};
        if (st(e, "open") && e->position >= 0 && e->position < 100) {
            snprintf(out, size, "Abierta %d%%", e->position);
        } else {
            snprintf(out, size, "%s", LOOKUP(s, map));
        }
    } else if (is(e, "lock")) {
        static const char *const map[][2] = {{"locked", "Cerrada"},      {"unlocked", "Abierta"},
                                             {"locking", "Cerrando…"},    {"unlocking", "Abriendo…"},
                                             {"jammed", "Trabada"},       {"open", "Abierta"}};
        snprintf(out, size, "%s", LOOKUP(s, map));
    } else if (is(e, "binary_sensor")) {
        bool on = st(e, "on");
        const char *dc = e->device_class;
        if (!strcmp(dc, "door") || !strcmp(dc, "window") || !strcmp(dc, "opening") || !strcmp(dc, "garage_door")) {
            snprintf(out, size, "%s", on ? "Abierta" : "Cerrada");
        } else if (!strcmp(dc, "motion") || !strcmp(dc, "occupancy") || !strcmp(dc, "presence")) {
            snprintf(out, size, "%s", on ? "Movimiento" : "Sin movimiento");
        } else if (!strcmp(dc, "moisture")) {
            snprintf(out, size, "%s", on ? "Fuga detectada" : "Seco");
        } else if (!strcmp(dc, "smoke")) {
            snprintf(out, size, "%s", on ? "¡Humo!" : "Sin humo");
        } else if (!strcmp(dc, "connectivity")) {
            snprintf(out, size, "%s", on ? "Conectado" : "Desconectado");
        } else if (!strcmp(dc, "problem")) {
            snprintf(out, size, "%s", on ? "Problema" : "OK");
        } else if (!strcmp(dc, "battery_charging")) {
            snprintf(out, size, "%s", on ? "Cargando" : "No carga");
        } else {
            snprintf(out, size, "%s", on ? "Activo" : "Inactivo");
        }
    } else if (is(e, "sensor") || is(e, "input_number") || is(e, "number")) {
        char *end;
        float v = strtof(s, &end);
        if (s[0] && *end == '\0') {
            ui_fmt_num(v, is(e, "sensor") ? 1 : 2, num, sizeof(num));
            if (!e->unit[0]) {
                snprintf(out, size, "%s", num);
            } else {
                snprintf(out, size, "%s%s%s", num, tight_unit(e->unit) ? "" : " ", e->unit);
            }
        } else {
            snprintf(out, size, "%s", s);
        }
    } else if (is(e, "media_player")) {
        static const char *const map[][2] = {{"playing", "Reproduciendo"}, {"paused", "En pausa"},
                                             {"idle", "Inactivo"},         {"off", "Apagado"},
                                             {"on", "Encendido"},          {"standby", "En espera"},
                                             {"buffering", "Cargando…"}};
        if ((st(e, "playing") || st(e, "paused")) && e->media_title[0]) {
            snprintf(out, size, "%s", e->media_title);
        } else {
            snprintf(out, size, "%s", LOOKUP(s, map));
        }
    } else if (is(e, "scene")) {
        snprintf(out, size, "Escena");
    } else if (is(e, "script")) {
        snprintf(out, size, "%s", st(e, "on") ? "Ejecutando…" : "Script");
    } else if (is(e, "button") || is(e, "input_button")) {
        snprintf(out, size, "Botón");
    } else if (is(e, "vacuum")) {
        static const char *const map[][2] = {{"cleaning", "Limpiando"}, {"docked", "En la base"},
                                             {"returning", "Volviendo"}, {"idle", "Inactiva"},
                                             {"paused", "En pausa"},     {"error", "Error"}};
        snprintf(out, size, "%s", LOOKUP(s, map));
    } else if (is(e, "timer")) {
        static const char *const map[][2] = {{"idle", "Inactivo"}, {"active", "En marcha"}, {"paused", "En pausa"}};
        snprintf(out, size, "%s", LOOKUP(s, map));
    } else if (is(e, "person") || is(e, "device_tracker")) {
        static const char *const map[][2] = {{"home", "En casa"}, {"not_home", "Afuera"}};
        snprintf(out, size, "%s", LOOKUP(s, map));
    } else {
        snprintf(out, size, "%s", s);
    }
}

bool ui_ent_primary(int index)
{
    ha_lock();
    const ha_entity_t *e = ha_entity(index);
    if (!e || !e->exists) {
        ha_unlock();
        return false;
    }
    char id[HA_ID_LEN], domain[24], state[HA_STATE_LEN];
    snprintf(id, sizeof(id), "%s", e->id);
    snprintf(domain, sizeof(domain), "%s", e->domain);
    snprintf(state, sizeof(state), "%s", e->state);
    bool unavailable = st(e, "unavailable");
    ha_unlock();

    const char *svc = NULL;
    if (unavailable && strcmp(domain, "scene") && strcmp(domain, "script")) {
        return false;
    }
    if (!strcmp(domain, "light") || !strcmp(domain, "switch") || !strcmp(domain, "fan") ||
        !strcmp(domain, "input_boolean") || !strcmp(domain, "automation")) {
        svc = "toggle";
    } else if (!strcmp(domain, "media_player")) {
        svc = !strcmp(state, "playing") || !strcmp(state, "paused") ? "media_play_pause" : "toggle";
    } else if (!strcmp(domain, "cover")) {
        svc = !strcmp(state, "opening") || !strcmp(state, "closing") ? "stop_cover"
              : !strcmp(state, "closed")                              ? "open_cover"
                                                                      : "close_cover";
    } else if (!strcmp(domain, "scene") || !strcmp(domain, "script")) {
        svc = "turn_on";
    } else if (!strcmp(domain, "button") || !strcmp(domain, "input_button")) {
        svc = "press";
    } else if (!strcmp(domain, "counter")) {
        svc = "increment";
    } else if (!strcmp(domain, "timer")) {
        svc = !strcmp(state, "active") ? "pause" : "start";
    } else if (!strcmp(domain, "vacuum")) {
        svc = !strcmp(state, "cleaning") ? "return_to_base" : "start";
    }
    if (!svc) {
        return false;
    }
    ha_call(id, svc, NULL);
    return true;
}

static void more_info(int entity)
{
    if (entity >= 0 && s_more_info) {
        s_more_info(entity);
    }
}

static void run_named(const char *what, int entity)
{
    if (!strcmp(what, "more-info")) {
        more_info(entity);
    } else if (!strcmp(what, "toggle") || !strcmp(what, "primary")) {
        // Lovelace "toggle" on a scene/button means activating it: the main action covers both.
        if (!ui_ent_primary(entity)) {
            more_info(entity);
        }
    }
}

void ui_run_action(const cJSON *action, int entity, const char *fallback)
{
    const cJSON *a = cJSON_GetObjectItem(action, "action");
    const char *kind = cJSON_IsString(a) ? a->valuestring : NULL;
    if (!kind || !strcmp(kind, "default")) {
        run_named(fallback, entity);
        return;
    }
    if (!strcmp(kind, "none")) {
        return;
    }
    if (!strcmp(kind, "more-info") || !strcmp(kind, "toggle")) {
        run_named(kind, entity);
    } else if (!strcmp(kind, "perform-action") || !strcmp(kind, "call-service")) {
        ha_lock();
        const ha_entity_t *e = ha_entity(entity);
        char id[HA_ID_LEN] = "";
        if (e) {
            snprintf(id, sizeof(id), "%s", e->id);
        }
        ha_unlock();
        ha_perform(action, id[0] ? id : NULL);
    } else if (!strcmp(kind, "navigate")) {
        const cJSON *p = cJSON_GetObjectItem(action, "navigation_path");
        if (cJSON_IsString(p) && s_navigate) {
            s_navigate(p->valuestring);
        }
    }
    // url, assist…: nothing to do on the panel.
}
