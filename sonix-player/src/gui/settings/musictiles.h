#ifndef MUSICTILES_H
#define MUSICTILES_H

#include "src/gui/shell/gui.h"
#include "src/gui/shell/tileorder.h"

#include "lvgl/lvgl.h"

// Shared two-list drag editor for the Music and More grids.
extern lv_obj_t *musictiles_screen;

lv_obj_t *tile_editor_create(gui_config_t *cfg, tile_order_t *order, const char *title);

void musictiles_init(gui_config_t *cfg);

#endif /* MUSICTILES_H */
