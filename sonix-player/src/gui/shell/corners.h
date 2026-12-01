#ifndef CORNERS_H
#define CORNERS_H

#include <stdbool.h>

#include "src/gui/shell/gui.h"

// Rounded screen corners: four black quarter-circle masks, one in each corner
// of the display, on the system layer so they sit above every page, sheet,
// dialog and the screensaver alike. They take no touches.
//
// A setting on the Appearance page ("ui"/"rounded_corners", off by default).

void corners_init(gui_config_t *cfg);

bool corners_enabled(void);
void corners_set_enabled(bool enabled);
// Temporarily hide the masks for a screen that uses the full panel.
void corners_set_suppressed(bool suppressed);
// Apply the exception only while this particular screen is active.
void corners_suppress_on_screen(lv_obj_t *screen, bool suppressed);

#endif
