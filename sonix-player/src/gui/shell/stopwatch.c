#include "stopwatch.h"

#include <time.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/gridpage.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/lang.h"
#include "src/system/device/power.h"

lv_obj_t *stopwatch_screen;

static lv_obj_t *readout, *toggle_button, *toggle_label, *toggle_shadow, *reset_button;
static lv_timer_t *display_timer;
static uint64_t started_at, accumulated_ms;
static uint64_t displayed = UINT64_MAX;
static bool running;

static uint64_t now_ms(void) {
	struct timespec ts = {0};
#ifdef CLOCK_BOOTTIME
	if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0)
#endif
		clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (unsigned long)ts.tv_nsec / 1000000;
}

static void update_readout(lv_timer_t *timer) {
	(void)timer;
	uint64_t centiseconds = (accumulated_ms + (running ? now_ms() - started_at : 0)) / 10;
	if (displayed == centiseconds) return;
	displayed = centiseconds;
	unsigned long long seconds = centiseconds / 100;
	unsigned fraction = centiseconds % 100;
	if (seconds >= 3600) {
		lv_label_set_text_fmt(readout, "%llu:%02u:%02u.%02u", seconds / 3600,
							 (unsigned)(seconds / 60 % 60), (unsigned)(seconds % 60), fraction);
	} else {
		lv_label_set_text_fmt(readout, "%02u:%02u.%02u", (unsigned)(seconds / 60), (unsigned)(seconds % 60), fraction);
	}
}

static void refresh(void) {
	const char *tag = running ? "stopwatch_pause" : accumulated_ms ? "stopwatch_resume" : "stopwatch_start";
	lv_label_set_text(toggle_label, tr(tag));
	lv_label_set_text(toggle_shadow, tr(tag));
	lv_obj_set_clickable(reset_button, running || accumulated_ms);
	update_readout(NULL);
	if (running && lv_screen_active() == stopwatch_screen) {
		lv_timer_resume(display_timer);
	} else {
		lv_timer_pause(display_timer);
	}
}

static void toggle_cb(lv_event_t *e) {
	(void)e;
	uint64_t now = now_ms();
	if (running) {
		accumulated_ms += now - started_at;
	} else {
		started_at = now;
	}
	running = !running;
	refresh();
}

static void reset_cb(lv_event_t *e) {
	(void)e;
	running = false;
	accumulated_ms = 0;
	refresh();
}

static void visibility_cb(lv_event_t *e) {
	if (lv_event_get_code(e) == LV_EVENT_SCREEN_LOADED) {
		refresh();
	} else {
		lv_timer_pause(display_timer);
	}
}

static lv_obj_t *control(lv_obj_t *parent, const char *tag, bool primary, int height, lv_event_cb_t cb) {
	lv_obj_t *button = lv_button_create(parent);
	lv_obj_remove_style_all(button);
	lv_obj_set_size(button, lv_pct(100), height);
	lv_obj_add_style(button, primary ? &theme_style_accent_bg : &theme_style_card, 0);
	if (primary) {
		lv_obj_set_style_bg_opa(button, LV_OPA_80, LV_STATE_PRESSED);
	} else {
		lv_obj_add_style(button, &theme_style_card_pressed, LV_STATE_PRESSED);
	}
	lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *shadow = lv_label_create(button);
	lv_obj_t *label = lv_label_create(button);
	const lv_font_t *font = primary ? &font_ui_48 : &font_ui_32;
	lv_obj_set_style_text_font(shadow, font, 0);
	lv_obj_set_style_text_color(shadow, lv_color_black(), 0);
	lv_obj_set_style_text_opa(shadow, LV_OPA_20, 0);
	lv_label_set_text(shadow, tr(tag));
	lv_obj_align(shadow, LV_ALIGN_CENTER, 1, 2);

	lv_obj_set_style_text_font(label, font, 0);
	lv_obj_add_style(label, &theme_style_text, 0);
	lv_label_set_text(label, tr(tag));
	lv_obj_center(label);
	if (primary) {
		toggle_button = button;
		toggle_label = label;
		toggle_shadow = shadow;
	}
	return button;
}

static void refresh_theme(void) {
	lv_obj_set_style_radius(reset_button, gridpage_card_radius(), 0);
	lv_obj_set_style_radius(toggle_button, gridpage_card_radius(), 0);
	bool light_accent = lv_color_brightness(theme()->accent) >= 145;
	lv_obj_set_style_text_color(toggle_label, light_accent ? lv_color_hex(0x202124) : lv_color_white(), 0);
	lv_obj_set_hidden(toggle_shadow, light_accent);
}

void stopwatch_init(gui_config_t *cfg) {
	stopwatch_screen = lv_obj_create(NULL);
	lv_obj_add_style(stopwatch_screen, &theme_style_screen, 0);
	lv_obj_set_scrollable(stopwatch_screen, false);

	readout = lv_label_create(stopwatch_screen);
	lv_obj_set_width(readout, cfg->screen_width - 2 * cfg->padding);
	lv_obj_add_style(readout, &theme_style_text, 0);
	lv_obj_set_style_text_align(readout, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_font(readout, fonts_stopwatch_readout(), 0);
	lv_obj_align(readout, LV_ALIGN_CENTER, 0, -(int)(cfg->screen_height * 22 / 100));

	lv_obj_t *buttons = lv_obj_create(stopwatch_screen);
	lv_obj_remove_style_all(buttons);
	lv_obj_set_size(buttons, cfg->screen_width - 40, LV_SIZE_CONTENT);
	lv_obj_set_style_pad_row(buttons, cfg->screen_height / 42, 0);
	lv_obj_set_flex_flow(buttons, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scrollable(buttons, false);
	lv_obj_align(buttons, LV_ALIGN_TOP_MID, 0, cfg->screen_height * 44 / 100);

	control(buttons, "stopwatch_start", true, cfg->screen_height / 4, toggle_cb);
	reset_button = control(buttons, "reset", false, cfg->screen_height * 12 / 100, reset_cb);
	refresh_theme();
	theme_register_refresh(refresh_theme);
	display_timer = lv_timer_create(update_readout, LV_DEF_REFR_PERIOD, NULL);
	power_pause_in_standby(display_timer);
	refresh();

	lv_obj_add_event_cb(stopwatch_screen, visibility_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(stopwatch_screen, visibility_cb, LV_EVENT_SCREEN_UNLOAD_START, NULL);
	switcher_attach_back_gesture(stopwatch_screen);
}
