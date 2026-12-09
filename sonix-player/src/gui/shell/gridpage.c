#include "gridpage.h"

#include <stdlib.h>

#include "lvgl/lvgl.h"

#include "src/gui/nowplaying/coverflow.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/library/stats_icon.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/pulldown.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/sx_card.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/sx_styles.h"
#include "src/gui/shell/sx_tokens.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/device/usb.h"

// 2.0 tiles (sx_tokens.h): 12 px apart, 20 px corners, and a height worked
// out from the room there is, the mini player's slot included, kept between
// SX_TILE_H_MIN and the page's maximum.
#define GRID_GAP SX_TILE_GAP
#define TILE_RADIUS SX_TILE_R
#define SIMPLE_DARK_TILE_RADIUS 24

static const struct {
	const lv_image_dsc_t *original;
	const lv_image_dsc_t *simple;
} simple_icons[] = {
	{&icon_menu_music, &icon_home_music},
	{&icon_menu_stats, &icon_home_stats},
	{&icon_menu_wireless, &icon_home_wireless},
	{&icon_menu_audiobooks, &icon_home_audiobooks},
	{&icon_menu_more, &icon_home_more},
	{&icon_menu_settings, &icon_home_settings},
	{&icon_menu_all, &icon_simpledark_all_tracks},
	{&icon_menu_album, &icon_simpledark_albums},
	{&icon_menu_artist, &icon_simpledark_artists},
	{&icon_menu_album_artist, &icon_simpledark_album_artists},
	{&icon_menu_genre, &icon_simpledark_genres},
	{&icon_menu_year, &icon_simpledark_years},
	{&icon_menu_favourites, &icon_simpledark_favourites},
	{&icon_menu_most_played, &icon_simpledark_most_played},
	{&icon_menu_playlist, &icon_simpledark_playlists},
	{&icon_menu_explorer, &icon_simpledark_browse},
	{&icon_menu_wifi_settings, &icon_simpledark_wi_fi},
	{&icon_menu_bluetooth, &icon_simpledark_bluetooth},
	{&icon_menu_airplay, &icon_simpledark_airplay},
	{&icon_menu_wifi_transfer, &icon_simpledark_transfer},
	{&icon_menu_sonixlink, &icon_simpledark_sonixlink},
	{&icon_menu_dlna, &icon_simpledark_dlna},
	{&icon_menu_audiobook_library, &icon_simpledark_library},
	{&icon_menu_audiobook_series, &icon_simpledark_series},
	{&icon_menu_audiobook_author, &icon_simpledark_authors},
	{&icon_menu_audiobook_continue, &icon_simpledark_continue},
	{&icon_menu_streaming, &icon_simpledark_streaming},
	{&icon_menu_dac, &icon_simpledark_dac},
	{&icon_menu_books, &icon_simpledark_books},
	{&icon_menu_gearboy, &icon_simpledark_gearboy},
	{&icon_menu_file_explorer, &icon_simpledark_file_manager},
	{&icon_menu_flappy_bird, &icon_simpledark_flappy_bird},
	{&icon_menu_metronome, &icon_simpledark_metronome},
	{&icon_menu_tidal, &icon_simpledark_tidal},
	{&icon_menu_qobuz, &icon_simpledark_qobuz},
	{&icon_menu_radio, &icon_simpledark_radio},
	{&icon_menu_podcast, &icon_simpledark_podcasts},
};

static bool simple_dark_enabled(void) { return config_get_bool("ui", "simple_dark_icons", true); }

int gridpage_card_radius(void) { return simple_dark_enabled() ? SIMPLE_DARK_TILE_RADIUS : TILE_RADIUS; }

const lv_image_dsc_t *gridpage_tile_icon(const lv_image_dsc_t *icon, bool simple) {
	if (!simple || !icon) {
		return icon;
	}
	for (size_t i = 0; i < sizeof(simple_icons) / sizeof(simple_icons[0]); i++) {
		if (simple_icons[i].original == icon) {
			return simple_icons[i].simple;
		}
	}
	return icon;
}

static void unavailable_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active() || coverflow_drag_active() || pulldown_active()) {
		return; // this was a swipe across the tile, not a tap on it
	}

	const char *label = lv_event_get_user_data(e);
	char message[160];

	// tr() on the way in as well: what is stored on the tile is the tag, and
	// the message has to name the tile the way the tile does.
	lv_snprintf(message, sizeof(message), tr("grid_not_yet_available"), tr(label));
	gui_notify_popup(message);
}

static void action_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active() || coverflow_drag_active() || pulldown_active()) {
		return; // a swipe, not a tap
	}

	void (*action)(void) = (void (*)(void))lv_event_get_user_data(e);
	action();
}

static void target_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active() || coverflow_drag_active())
		return;
	// Provider pages are created lazily, after Home has already been drawn.
	// Resolve the screen after construction rather than capturing a null root.
	gui_init_rest();
	lv_obj_t **target = lv_event_get_user_data(e);
	if (target && *target)
		switch_screen(*target);
}

// The two children add_tile() puts on every tile, in the order it makes them.
#define TILE_ICON_CHILD 0
#define TILE_LABEL_CHILD 1
#define TILE_SUBTITLE_CHILD 2

static void refresh_subtitles(lv_obj_t *grid) {
	for (uint32_t i = 0; i < lv_obj_get_child_count(grid); i++) {
		lv_obj_t *tile = lv_obj_get_child(grid, i);
		if (lv_obj_get_child_count(tile) <= TILE_SUBTITLE_CHILD)
			continue;
		lv_obj_t *sub = lv_obj_get_child(tile, TILE_SUBTITLE_CHILD);
		void (*fill)(char *, size_t) = (void (*)(char *, size_t))lv_obj_get_user_data(sub);
		char text[96] = "";
		if (fill)
			fill(text, sizeof(text));
		sx_set_text(sub, text);
	}
}

static void grid_load_cb(lv_event_t *e) { refresh_subtitles(lv_event_get_user_data(e)); }

void gridpage_set_tile(lv_obj_t *grid, int index, const lv_image_dsc_t *icon, const char *label) {
	if (!grid || index < 0 || index >= (int)lv_obj_get_child_count(grid)) {
		return;
	}
	lv_obj_t *tile = lv_obj_get_child(grid, index);
	if (!tile) {
		return;
	}
	if (icon) {
		bool simple = simple_dark_enabled();
		const lv_image_dsc_t *resolved = gridpage_tile_icon(icon, simple);
		lv_obj_t *img = lv_obj_get_child(tile, TILE_ICON_CHILD);
		lv_image_set_src(img, resolved);
		if (simple && resolved != icon) {
			lv_obj_remove_style(img, &sx_style_panel_icon_action, 0);
			lv_obj_set_style_image_recolor_opa(img, LV_OPA_TRANSP, 0);
		}
	}
	if (label) {
		lv_label_set_text(lv_obj_get_child(tile, TILE_LABEL_CHILD), tr(label));
	}
}

static void add_tile(lv_obj_t *grid, const grid_entry_t *entry, int width, int height) {
	if (!entry->label) {
		lv_obj_t *spacer = lv_obj_create(grid);
		lv_obj_remove_style_all(spacer);
		lv_obj_set_size(spacer, width, height);
		lv_obj_set_clickable(spacer, false);
		lv_obj_set_scrollable(spacer, false);
		lv_obj_set_event_bubble(spacer, true);
		return;
	}
	bool simple = simple_dark_enabled();
	lv_obj_t *tile = lv_btn_create(grid);
	lv_obj_set_size(tile, width, height);
	lv_obj_add_style(tile, &sx_style_panel, 0);
	sx_card_frame(tile);
	lv_obj_add_style(tile, &sx_style_panel_press, LV_STATE_PRESSED);
	lv_obj_add_style(tile, &sx_style_panel_press, LV_STATE_PRESSED);
	lv_obj_set_style_radius(tile, gridpage_card_radius(), 0);
	lv_obj_set_style_shadow_width(tile, 0, 0);
	if (simple) {
		lv_obj_set_style_pad_hor(tile, SX_TILE_PAD - 2, 0);
		lv_obj_set_style_pad_ver(tile, 14, 0);
	} else {
		lv_obj_set_style_pad_all(tile, SX_TILE_PAD, 0);
	}

	// Presses bubble up to the grid so a swipe can start on a tile: the whole
	// page has to be draggable, not just the gaps between the tiles.
	lv_obj_set_event_bubble(tile, true);

	lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_style_pad_gap(tile, 8, 0);
	lv_obj_set_scrollable(tile, false);

	// The tile artwork keeps its own colours, so unlike the interface glyphs it
	// is not run through the theme's recolour.
	const lv_image_dsc_t *resolved = gridpage_tile_icon(entry->icon, simple);
	lv_obj_t *icon = lv_image_create(tile);
	lv_image_set_src(icon, resolved);

	if (!simple || resolved == entry->icon) {
		lv_obj_add_style(icon, &sx_style_panel_icon_action, 0);
	}
	if (simple && resolved != entry->icon) {
		lv_image_set_pivot(icon, 0, 0);
		lv_image_set_scale(icon, 212);
	}
	lv_obj_set_ignore_layout(icon, true);
	lv_obj_align(icon, LV_ALIGN_TOP_LEFT, 0, simple ? -2 : 1);

	lv_obj_t *label = lv_label_create(tile);
	lv_obj_add_style(label, &sx_style_panel_text, 0);
	lv_obj_set_style_text_font(label, &font_ui_24_bold, 0);
	lv_obj_set_width(label, width - 2 * (simple ? SX_TILE_PAD - 2 : SX_TILE_PAD));
	lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
	lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
	lv_obj_set_ignore_layout(label, true);
	lv_obj_set_style_max_height(label, 2 * lv_font_get_line_height(&font_ui_24_bold), 0);
	int label_y = (simple && !entry->subtitle) ? 0 : (-SX_TILE_SUB_H - (simple ? 2 : 4));
	lv_obj_align(label, LV_ALIGN_BOTTOM_LEFT, 0, label_y);
	lv_label_set_text(label, tr(entry->label));
	// Keep the approved subtitle slot, even on tiles without metadata.
	lv_obj_t *subtitle = sx_label(tile, &font_ui_20, &sx_style_panel_text2);
	lv_obj_set_size(subtitle, width - 2 * (simple ? SX_TILE_PAD - 2 : SX_TILE_PAD), SX_TILE_SUB_H);
	lv_obj_set_ignore_layout(subtitle, true);
	lv_obj_align(subtitle, LV_ALIGN_BOTTOM_LEFT, 0, 0);
	lv_label_set_long_mode(subtitle, LV_LABEL_LONG_DOT);
	lv_obj_set_user_data(subtitle, (void *)entry->subtitle);

	if (entry->target) {
		lv_obj_add_event_cb(tile, target_cb, LV_EVENT_CLICKED, entry->target);
	} else if (entry->action) {
		lv_obj_add_event_cb(tile, action_cb, LV_EVENT_CLICKED, (void *)entry->action);
	} else {
		lv_obj_add_event_cb(tile, unavailable_cb, LV_EVENT_CLICKED, (void *)entry->label);
		lv_obj_set_style_opa(icon, LV_OPA_40, 0);
		lv_obj_add_style(label, &sx_style_panel_text2, 0);
	}
}

void gridpage_set_entries(lv_obj_t *grid, gui_config_t *cfg, const grid_entry_t *entries, int count, int columns,
						  int rows, bool clear_corner_buttons) {
	if (!grid) {
		return;
	}
	lv_obj_clean(grid);

	(void)rows;
	(void)clear_corner_buttons;
	int usable_w = cfg->screen_width - SX_BODY_PAD_L - SX_BODY_PAD_R;
	int tile_w = (usable_w - (columns - 1) * GRID_GAP) / columns;
	int tile_h = cfg->screen_height >= 800 ? SX_TILE_H_R1 : SX_TILE_H_R3;

	for (int i = 0; i < count; i++) {
		add_tile(grid, &entries[i], tile_w, tile_h);
	}
	refresh_subtitles(grid);
}

lv_obj_t *gridpage_build(lv_obj_t *screen, gui_config_t *cfg, const grid_entry_t *entries, int count, int columns,
						 int rows, bool clear_corner_buttons) {
	lv_obj_add_style(screen, &theme_style_screen, 0);

	int top = clear_corner_buttons ? settingsrow_content_top(cfg) : cfg->top_bar_height;

	lv_obj_t *grid = lv_obj_create(screen);
	lv_obj_set_size(grid, lv_pct(100), cfg->screen_height - top);
	lv_obj_align(grid, LV_ALIGN_TOP_LEFT, 0, top);
	lv_obj_set_style_bg_opa(grid, 0, 0);
	lv_obj_set_style_border_width(grid, 0, 0);
	lv_obj_set_style_radius(grid, 0, 0);
	lv_obj_set_style_pad_all(grid, SX_BODY_PAD_L, 0);
	// Under a 2.0 header the body starts at SX_BODY_TOP itself, with no margin
	// of its own above the first row.
	if (clear_corner_buttons) {
		lv_obj_set_style_pad_top(grid, 0, 0);
	}
	lv_obj_set_style_pad_gap(grid, GRID_GAP, 0);
	gridpage_set_scrolling(grid);

	lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
	// START on the main axis, not CENTER: the tile size is computed for a full
	// `columns` x `rows` grid, so a page with fewer entries reads as that grid
	// with empty places. Centring would drift an odd tile into the middle of
	// its row, giving that page a shape no other one has.
	lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);

	gridpage_set_entries(grid, cfg, entries, count, columns, rows, clear_corner_buttons);
	lv_obj_add_event_cb(screen, grid_load_cb, LV_EVENT_SCREEN_LOAD_START, grid);
	lv_obj_add_event_cb(screen, grid_load_cb, LV_EVENT_REFRESH, grid);

	// The player can be pulled in from any tiled page.
	player_sheet_attach_drag(grid, true);
	// Presses die here (the tiles bubble only one level up), so the grid must
	// carry the swipe-back drag itself, like the lists do.
	switcher_attach_back_gesture(grid);

	// Handed back for the same reason: a caller that wants a gesture of its own
	// on the page has to put it on this object, because nothing below it
	// bubbles any further.
	return grid;
}

void gridpage_set_scrolling(lv_obj_t *grid) {
	if (!grid) {
		return;
	}
	lv_obj_set_scrollable(grid, true);
	lv_obj_set_scroll_dir(grid, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(grid, LV_SCROLLBAR_MODE_ACTIVE);
	// No give past either end, so the page does not bounce under a pull from
	// the bottom edge, which belongs to the album carousel
	// (coverflow_attach_edge).
	lv_obj_set_scroll_elastic(grid, false);
}

// How long the scrollbar stays up when a page that scrolls is shown: long
// enough to be seen, short enough not to sit over the tiles.
#define SCROLL_HINT_MS 1500

static lv_timer_t *scroll_hint_timer;
static lv_obj_t *scroll_hint_grid;

static void scroll_hint_end_cb(lv_timer_t *timer) {
	(void)timer;
	scroll_hint_timer = NULL; // a repeat count of one deletes the timer after this call
	if (scroll_hint_grid) {
		lv_obj_set_scrollbar_mode(scroll_hint_grid, LV_SCROLLBAR_MODE_ACTIVE);
		scroll_hint_grid = NULL;
	}
}

void gridpage_hint_scroll(lv_obj_t *grid) {
	if (!grid || !lv_obj_is_scrollable(grid)) {
		return;
	}
	// The page's real size: on its first showing nothing has laid it out yet.
	lv_obj_update_layout(grid);
	if (lv_obj_get_scroll_top(grid) + lv_obj_get_scroll_bottom(grid) <= 0) {
		return; // everything fits, nothing to hint at
	}
	if (scroll_hint_timer) {
		lv_timer_delete(scroll_hint_timer);
		scroll_hint_timer = NULL;
		if (scroll_hint_grid && scroll_hint_grid != grid) {
			lv_obj_set_scrollbar_mode(scroll_hint_grid, LV_SCROLLBAR_MODE_ACTIVE);
		}
	}
	scroll_hint_grid = grid;
	lv_obj_set_scrollbar_mode(grid, LV_SCROLLBAR_MODE_ON);
	scroll_hint_timer = lv_timer_create(scroll_hint_end_cb, SCROLL_HINT_MS, NULL);
	lv_timer_set_repeat_count(scroll_hint_timer, 1);
}

// What the empty panel was built with, so it can go back to saying "scan"
// after it has said "no card", and the check that waits for the card.
typedef struct {
	const lv_image_dsc_t *icon;
	const char *text;
	lv_timer_t *card_timer;
	void (*card_back)(void);
} empty_panel_t;

// How often a panel saying "no card" looks for the card again.
#define CARD_CHECK_MS 1000

lv_obj_t *gridpage_empty_panel(lv_obj_t *screen, gui_config_t *cfg, const lv_image_dsc_t *icon, const char *text,
							   lv_event_cb_t scan_cb) {
	int top = settingsrow_content_top(cfg);

	lv_obj_t *panel = lv_obj_create(screen);
	lv_obj_remove_style_all(panel);
	lv_obj_set_size(panel, lv_pct(100), cfg->screen_height - top);
	lv_obj_align(panel, LV_ALIGN_TOP_LEFT, 0, top);
	lv_obj_set_style_pad_hor(panel, cfg->padding * 2, 0);
	lv_obj_set_style_pad_bottom(panel, cfg->padding * 2, 0);
	lv_obj_set_style_pad_row(panel, 22, 0);
	lv_obj_set_scrollable(panel, false);
	lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_hidden(panel, true);

	lv_obj_t *picture = lv_image_create(panel);
	lv_image_set_src(picture, icon);
	lv_obj_add_style(picture, &theme_style_icon, 0);
	lv_obj_set_style_image_recolor_opa(picture, LV_OPA_COVER, 0);

	lv_obj_t *label = lv_label_create(panel);
	lv_label_set_text(label, tr(text));
	lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(label, lv_pct(100));
	lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(label, &sx_style_panel_text2, 0);
	lv_obj_set_style_text_font(label, &font_ui_24, 0);

	lv_obj_t *button = lv_btn_create(panel);
	lv_obj_set_size(button, 240, 68);
	// The accent with its own ink (sx_style_accent): white on the 2.0 dark
	// theme's light accent was barely readable.
	lv_obj_add_style(button, &sx_style_accent, 0);
	lv_obj_add_style(button, &sx_style_panel_press, LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(button, SX_CARD_R, 0);
	lv_obj_set_style_shadow_width(button, 0, 0);
	lv_obj_add_event_cb(button, scan_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *button_label = lv_label_create(button);
	lv_label_set_text(button_label, tr("scan"));
	lv_obj_set_style_text_font(button_label, &font_ui_24, 0);
	lv_obj_center(button_label);

	empty_panel_t *state = calloc(1, sizeof(*state));
	if (state) {
		state->icon = icon;
		state->text = text;
	}
	lv_obj_set_user_data(panel, state);

	return panel;
}

// The panel's picture, line and button, in the order gridpage_empty_panel()
// creates them.
static void empty_panel_say(lv_obj_t *panel, const lv_image_dsc_t *icon, const char *text, bool button) {
	lv_image_set_src(lv_obj_get_child(panel, 0), icon);
	lv_label_set_text(lv_obj_get_child(panel, 1), tr(text));
	lv_obj_set_hidden(lv_obj_get_child(panel, 2), !button);
}

static void stop_card_check(empty_panel_t *state) {
	if (state && state->card_timer) {
		lv_timer_pause(state->card_timer);
	}
}

static void card_check_cb(lv_timer_t *timer) {
	lv_obj_t *panel = lv_timer_get_user_data(timer);
	empty_panel_t *state = lv_obj_get_user_data(panel);
	// Only while the panel is up on the page on show; a page left behind looks
	// again when it is opened.
	if (!state || lv_obj_is_hidden(panel) || lv_obj_get_screen(panel) != lv_screen_active()) {
		lv_timer_pause(timer);
		return;
	}
	if (gui_card_available()) {
		lv_timer_pause(timer);
		if (state->card_back) {
			state->card_back();
		}
	}
}

void gridpage_show_no_card(lv_obj_t *grid, lv_obj_t *panel, void (*card_back)(void)) {
	if (grid) {
		lv_obj_set_hidden(grid, true);
	}
	if (!panel) {
		return;
	}
	empty_panel_say(panel, &icon_sd_card, usb_storage_active() ? "usb_storage_shared" : "sd_card_missing", false);
	lv_obj_set_hidden(panel, false);

	empty_panel_t *state = lv_obj_get_user_data(panel);
	if (!state) {
		return;
	}
	state->card_back = card_back;
	if (!state->card_timer) {
		state->card_timer = lv_timer_create(card_check_cb, CARD_CHECK_MS, panel);
	}
	lv_timer_resume(state->card_timer);
}

void gridpage_show_empty(lv_obj_t *grid, lv_obj_t *panel, bool empty) {
	if (grid) {
		if (empty) {
			lv_obj_set_hidden(grid, true);
		} else {
			lv_obj_set_hidden(grid, false);
		}
	}
	if (panel) {
		empty_panel_t *state = lv_obj_get_user_data(panel);
		stop_card_check(state);
		if (state) {
			empty_panel_say(panel, state->icon, state->text, true);
		}
		if (empty) {
			lv_obj_set_hidden(panel, false);
		} else {
			lv_obj_set_hidden(panel, true);
		}
	}
}
