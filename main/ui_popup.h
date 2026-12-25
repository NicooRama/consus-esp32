#pragma once
// Detail sheet of an entity (consus-ha's EntitySheet): opened by a card's "more-info" action
// or a long press. Controls depend on the domain. Call with the LVGL lock held.

void ui_popup_init(void);
void ui_popup_open(int entity);
void ui_popup_close(void);
// Live updates (take ha_lock themselves).
void ui_popup_refresh(int entity);
void ui_popup_refresh_data(void);
