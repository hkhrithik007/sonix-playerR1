#include "musictiles.h"

#include "lvgl/lvgl.h"

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/icons.h"
#include "src/gui/library/music.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/core/lang.h"

lv_obj_t *musictiles_screen;

// ---------------------------------------------------------------------------
// Two lists on one canvas
//
// The tile editor for Music and More: the tiles on the page
// on top, in their order, the ones left out underneath, a heading each. Each
// row carries the tile's picture, at half size, and its name.
//
// A row is taken by its grip and nowhere else, wears the accent border while it
// is carried, and an accent rule shows where it would land. Both lists live on
// one canvas, so a row crossing from one to the other is one coordinate and not
// a change of parent. The page scrolls by itself while a row is held near its
// top or bottom edge.
// ---------------------------------------------------------------------------

#define ROW_HEIGHT 72
#define ROW_GAP 8
#define ROW_PITCH (ROW_HEIGHT + ROW_GAP)
#define ROW_RADIUS 12
#define ROW_PAD 20
#define ICON_BOX 56
// The tiles' own pictures are 112 px: shown at half that.
#define ICON_SCALE (LV_SCALE_NONE / 2)
#define HEADING_H 40

// The grip is only as large as its glyph and a margin round it; the room kept
// for it at the end of the row is wider.
#define GRIP_SIZE 48
#define GRIP_SPACE 64

// Either list is a drop target even when it is empty, so neither is ever
// shorter than one row.
#define LIST_MIN_ROWS 1

// How far the finger has to travel before a release counts as a drop.
#define DROP_MIN_TRAVEL 8

// How close to the top or bottom of the page a held row has to be before the
// page moves under it, and how far it moves each time the event comes round.
#define EDGE_PX 70
#define EDGE_STEP 18

typedef struct {
	lv_obj_t *row;
	lv_obj_t *icon;
	lv_obj_t *name;
	lv_obj_t *grip;
} entry_t;

typedef struct {
	tile_order_t *order;
	lv_obj_t *page, *body, *in_use_count, *drop_line;
	lv_obj_t *headings[TILE_GROUP_COUNT];
	tile_group_t groups[TILE_GROUP_COUNT];
	int group_count;
	int tops[TILE_GROUP_COUNT];
	entry_t entries[TILE_ORDER_MAX];
	int row_button[TILE_ORDER_MAX];
	tile_group_t row_group[TILE_ORDER_MAX];
	int row_position[TILE_ORDER_MAX];
	int row_count;
	int drag_row;
	bool drag_moved;
	lv_point_t drag_from;
} tile_editor_t;

static void refresh(tile_editor_t *editor) {
	editor->row_count = 0;
	int y = 0;
	for (int i = 0; i < editor->group_count; i++) {
		tile_group_t group = editor->groups[i];
		int count = tile_order_count(editor->order, group);
		lv_obj_set_y(editor->headings[group], y + 10);
		y += HEADING_H;
		editor->tops[group] = y;
		for (int position = 0; position < count; position++) {
			int row = editor->row_count++;
			editor->row_button[row] = tile_order_at(editor->order, group, position);
			editor->row_group[row] = group;
			editor->row_position[row] = position;
			lv_obj_set_y(editor->entries[row].row, y + position * ROW_PITCH);
		}
		y += LV_MAX(count, LIST_MIN_ROWS) * ROW_PITCH + 8;
	}

	bool simple = theme_get_mode() == THEME_MODE_SIMPLE_DARK;
	for (int i = 0; i < editor->row_count; i++) {
		const grid_entry_t *tile = &editor->order->choices[editor->row_button[i]].entry;
		lv_image_set_src(editor->entries[i].icon, gridpage_tile_icon(tile->icon, simple));
		lv_label_set_text(editor->entries[i].name, tr(tile->label));
	}

	bool has_home = editor->order->default_home != NULL;
	tile_group_t first = editor->groups[0];
	lv_label_set_text_fmt(editor->in_use_count, "%d/%d", tile_order_count(editor->order, first),
						  has_home ? HOME_TILE_LIMIT : editor->order->count);
	lv_obj_set_height(editor->body, y);
}

static void refresh_async(void *data) {
	refresh(data);
}

typedef struct {
	tile_group_t group;
	int at;
} target_t;

static target_t target_at(tile_editor_t *editor, int row, lv_point_t point) {
	lv_area_t area;
	lv_obj_get_coords(editor->body, &area);
	int y = point.y - area.y1;
	tile_group_t group = editor->groups[0];
	for (int i = 1; i < editor->group_count; i++) {
		tile_group_t next = editor->groups[i];
		if (y < editor->tops[next] - HEADING_H) break;
		group = next;
	}
	int count = tile_order_count(editor->order, group);
	bool replace = group == TILE_HOME && editor->row_group[row] != TILE_HOME && count == HOME_TILE_LIMIT;
	int at = (y - editor->tops[group] + (replace ? 0 : ROW_PITCH / 2)) / ROW_PITCH;
	return (target_t){group, LV_CLAMP(0, at, count - replace)};
}

static void drop_line_show(tile_editor_t *editor, target_t t) {
	int y = editor->tops[t.group] + t.at * ROW_PITCH;
	lv_obj_set_pos(editor->drop_line, 0, y - ROW_GAP / 2 - 2);
	lv_obj_set_hidden(editor->drop_line, false);
	lv_obj_move_foreground(editor->drop_line);
}

static void carried_look(tile_editor_t *editor, int index, bool on) {
	lv_obj_t *row = editor->entries[index].row;
	lv_obj_set_style_border_width(row, on ? 2 : 0, 0);
	if (on) {
		lv_obj_set_style_border_color(row, theme()->accent, 0);
		lv_obj_set_style_border_opa(row, LV_OPA_COVER, 0);
	}
}

static void drop(tile_editor_t *editor, int index, target_t t) {
	int from = editor->row_position[index];
	bool same = t.group == editor->row_group[index];
	int at = t.at - (same && from < t.at);
	if ((!same || at != from) && !tile_order_move(editor->order, editor->row_button[index], t.group, at)) {
		toast_error("musictiles_keep_one");
	}
}

// The page follows the finger when a held row reaches either end of it.
static void edge_scroll(tile_editor_t *editor, lv_point_t point) {
	lv_area_t view;
	lv_obj_get_coords(editor->page, &view);
	int step = 0;
	if (point.y < view.y1 + EDGE_PX) {
		step = -EDGE_STEP;
	} else if (point.y > view.y2 - EDGE_PX) {
		step = EDGE_STEP;
	}
	if (step == 0) {
		return;
	}
	int scroll = lv_obj_get_scroll_y(editor->page);
	int limit = scroll + lv_obj_get_scroll_bottom(editor->page);
	int wanted = scroll + step;
	wanted = wanted < 0 ? 0 : (wanted > limit ? limit : wanted);
	if (wanted != scroll) {
		lv_obj_scroll_to_y(editor->page, wanted, LV_ANIM_OFF);
	}
}

static void drag_cb(lv_event_t *e) {
	tile_editor_t *editor = lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	lv_obj_t *grip = lv_event_get_current_target(e);

	lv_indev_t *indev = lv_indev_active();
	lv_point_t point = {0, 0};
	if (indev) {
		lv_indev_get_point(indev, &point);
	}

	if (code == LV_EVENT_PRESSED) {
		editor->drag_row = -1;
		for (int i = 0; i < editor->row_count; i++) {
			if (editor->entries[i].grip == grip) {
				editor->drag_row = i;
			}
		}
		if (editor->drag_row < 0) {
			return;
		}
		editor->drag_moved = false;
		editor->drag_from = point;
		carried_look(editor, editor->drag_row, true);
		return;
	}

	if (editor->drag_row < 0) {
		return;
	}

	if (code == LV_EVENT_PRESSING) {
		edge_scroll(editor, point);
		if (LV_ABS(point.y - editor->drag_from.y) > DROP_MIN_TRAVEL || LV_ABS(point.x - editor->drag_from.x) > DROP_MIN_TRAVEL) {
			editor->drag_moved = true;
		}
		if (editor->drag_moved) {
			drop_line_show(editor, target_at(editor, editor->drag_row, point));
		}
		return;
	}

	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		int index = editor->drag_row;
		editor->drag_row = -1;
		lv_obj_set_hidden(editor->drop_line, true);
		carried_look(editor, index, false);

		if (code == LV_EVENT_RELEASED && editor->drag_moved) {
			drop(editor, index, target_at(editor, index, point));
		}
		// Not here: the repaint rebinds the very row whose release is being
		// handled. It waits for the event to unwind.
		lv_async_call(refresh_async, editor);
	}
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

static void loaded_cb(lv_event_t *e) {
	refresh(lv_event_get_user_data(e));
}

static lv_obj_t *make_heading(lv_obj_t *parent, const char *tag, int y) {
	lv_obj_t *label = lv_label_create(parent);
	lv_label_set_text(label, tr(tag));
	lv_obj_add_style(label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(label, &font_ui_22, 0);
	lv_obj_set_pos(label, 4, y + 10);
	return label;
}

static void make_row(tile_editor_t *editor, entry_t *entry, int width) {
	lv_obj_t *row = lv_obj_create(editor->body);
	lv_obj_set_size(row, width, ROW_HEIGHT);
	lv_obj_set_x(row, 0);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_set_style_radius(row, ROW_RADIUS, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, ROW_PAD, 0);
	lv_obj_set_style_pad_ver(row, 0, 0);
	lv_obj_set_scrollable(row, false);
	entry->row = row;

	lv_obj_t *box = lv_obj_create(row);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, ICON_BOX, ROW_HEIGHT);
	lv_obj_align(box, LV_ALIGN_LEFT_MID, 0, 0);
	lv_obj_set_clickable(box, false);

	// The tile's picture keeps its colours, as on the tile.
	entry->icon = lv_image_create(box);
	lv_image_set_scale(entry->icon, ICON_SCALE);
	lv_obj_center(entry->icon);

	entry->name = lv_label_create(row);
	lv_obj_add_style(entry->name, &theme_style_text, 0);
	lv_obj_set_style_text_font(entry->name, &font_ui_24, 0);
	lv_label_set_long_mode(entry->name, LV_LABEL_LONG_DOT);
	lv_obj_set_width(entry->name, width - ROW_PAD - ICON_BOX - 16 - GRIP_SPACE);
	lv_obj_align(entry->name, LV_ALIGN_LEFT_MID, ICON_BOX + 16, 0);

	// The handle, and the only part of the row that can be taken hold of. Not
	// a button: a tap on it does nothing. A drag on it must not find the page
	// and scroll it, hence no scroll chain.
	entry->grip = lv_obj_create(row);
	lv_obj_set_size(entry->grip, GRIP_SIZE, GRIP_SIZE);
	// Centred in its room, which runs into the row's right padding.
	lv_obj_align(entry->grip, LV_ALIGN_RIGHT_MID, ROW_PAD - (GRIP_SPACE - GRIP_SIZE) / 2, 0);
	lv_obj_set_style_bg_opa(entry->grip, 0, 0);
	lv_obj_set_style_border_width(entry->grip, 0, 0);
	lv_obj_set_style_pad_all(entry->grip, 0, 0);
	lv_obj_set_scrollable(entry->grip, false);
	lv_obj_set_scroll_chain_ver(entry->grip, false);
	lv_obj_set_scroll_chain_hor(entry->grip, false);
	lv_obj_set_clickable(entry->grip, true);
	lv_obj_set_press_lock(entry->grip, true);

	lv_obj_t *grip_icon = lv_image_create(entry->grip);
	lv_image_set_src(grip_icon, &icon_grip);
	lv_obj_add_style(grip_icon, &theme_style_icon, 0);
	lv_obj_set_style_image_recolor_opa(grip_icon, LV_OPA_COVER, 0);
	lv_obj_center(grip_icon);

	lv_obj_add_event_cb(entry->grip, drag_cb, LV_EVENT_PRESSED, editor);
	lv_obj_add_event_cb(entry->grip, drag_cb, LV_EVENT_PRESSING, editor);
	lv_obj_add_event_cb(entry->grip, drag_cb, LV_EVENT_RELEASED, editor);
	lv_obj_add_event_cb(entry->grip, drag_cb, LV_EVENT_PRESS_LOST, editor);
}

lv_obj_t *tile_editor_create(gui_config_t *cfg, tile_order_t *order, const char *title) {
	lv_obj_t *screen = lv_obj_create(NULL);
	tile_editor_t *editor = lv_malloc_zeroed(sizeof(*editor));
	if (!editor) {
		lv_obj_delete(screen);
		return NULL;
	}
	editor->order = order;
	editor->drag_row = -1;
	lv_obj_add_style(screen, &theme_style_screen, 0);

	editor->page = settingsrow_page(screen, cfg, title);
	// No buttons in the corner, so the heading may run to the edge: the name
	// of the page is long in every language.
	settingsrow_title_corner_slots(settingsrow_page_title(screen), cfg, 0);

	int width = cfg->screen_width - 2 * cfg->padding;

	editor->body = lv_obj_create(editor->page);
	lv_obj_set_width(editor->body, width);
	lv_obj_set_height(editor->body, ROW_PITCH);
	lv_obj_set_style_bg_opa(editor->body, 0, 0);
	lv_obj_set_style_border_width(editor->body, 0, 0);
	lv_obj_set_style_pad_all(editor->body, 0, 0);
	lv_obj_set_scrollable(editor->body, false);

	if (order->default_home) {
		editor->groups[editor->group_count++] = TILE_HOME;
		editor->headings[TILE_HOME] = make_heading(editor->body, "home", 0);
	}
	editor->groups[editor->group_count++] = TILE_VISIBLE;
	editor->groups[editor->group_count++] = TILE_HIDDEN;
	editor->headings[TILE_VISIBLE] = make_heading(editor->body, order->default_home ? "more" : "in_use", 0);
	editor->headings[TILE_HIDDEN] = make_heading(editor->body, "controlcentre_not_in_use", 0);

	// How many of the tiles are on the page, level with the first heading.
	editor->in_use_count = lv_label_create(editor->body);
	lv_obj_add_style(editor->in_use_count, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(editor->in_use_count, &font_ui_22, 0);
	lv_obj_align(editor->in_use_count, LV_ALIGN_TOP_RIGHT, -4, 10);

	for (int i = 0; i < editor->order->count; i++) {
		make_row(editor, &editor->entries[i], width);
	}

	editor->drop_line = lv_obj_create(editor->body);
	lv_obj_set_size(editor->drop_line, width, 4);
	lv_obj_set_scrollable(editor->drop_line, false);
	lv_obj_set_clickable(editor->drop_line, false);
	lv_obj_set_style_border_width(editor->drop_line, 0, 0);
	lv_obj_set_style_shadow_width(editor->drop_line, 0, 0);
	lv_obj_set_style_pad_all(editor->drop_line, 0, 0);
	lv_obj_add_style(editor->drop_line, &theme_style_accent_bg, 0);
	lv_obj_set_style_radius(editor->drop_line, 2, 0);
	lv_obj_set_hidden(editor->drop_line, true);

	lv_obj_add_event_cb(screen, loaded_cb, LV_EVENT_SCREEN_LOADED, editor);
	switcher_attach_back_gesture(screen);

	refresh(editor);
	return screen;
}

void musictiles_init(gui_config_t *cfg) {
	musictiles_screen = tile_editor_create(cfg, &music_tile_order, "musicsettings_rearrange_main_page");
}
