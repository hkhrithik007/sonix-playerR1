#include "tileorder.h"

#include <stdio.h>
#include <string.h>

#include "src/system/core/config.h"

static const char *const keys[] = {"tiles_hidden", "tiles", "tiles"};

static const char *section(const tile_order_t *order, tile_group_t group) {
	return group == TILE_HOME ? "home" : order->section;
}

static void append_saved(tile_order_t *order, tile_group_t group, bool *placed) {
	const char *text = config_get(section(order, group), keys[group], group == TILE_HOME ? order->default_home : "");
	int limit = group == TILE_HOME ? HOME_TILE_LIMIT : order->count;
	while (*text && order->lengths[group] < limit) {
		const char *end = strchr(text, ',');
		size_t len = end ? (size_t)(end - text) : strlen(text);
		for (int i = 0; i < order->count; i++) {
			const char *id = order->choices[i].id;
			if (!placed[i] && strlen(id) == len && strncmp(id, text, len) == 0) {
				placed[i] = true;
				order->items[group][order->lengths[group]++] = i;
				break;
			}
		}
		if (!end) break;
		text = end + 1;
	}
}

static void load(tile_order_t *order) {
	if (order->loaded) return;
	order->loaded = true;
	bool placed[TILE_ORDER_MAX] = {0};
	if (order->default_home) append_saved(order, TILE_HOME, placed);
	append_saved(order, TILE_VISIBLE, placed);
	append_saved(order, TILE_HIDDEN, placed);
	for (int i = 0; i < order->count; i++) {
		if (!placed[i]) {
			tile_group_t group = order->choices[i].initially_hidden ? TILE_HIDDEN : TILE_VISIBLE;
			order->items[group][order->lengths[group]++] = i;
		}
	}
	if (!order->default_home && !order->lengths[TILE_VISIBLE] && order->lengths[TILE_HIDDEN]) {
		order->items[TILE_VISIBLE][order->lengths[TILE_VISIBLE]++] = order->items[TILE_HIDDEN][--order->lengths[TILE_HIDDEN]];
	}
}

static void save(tile_order_t *order, tile_group_t group) {
	char text[128] = "";
	size_t used = 0;
	for (int i = 0; i < order->lengths[group]; i++) {
		const char *id = order->choices[order->items[group][i]].id;
		int n = snprintf(text + used, sizeof(text) - used, "%s%s", i ? "," : "", id);
		if (n < 0 || (size_t)n >= sizeof(text) - used) return;
		used += (size_t)n;
	}
	config_set(section(order, group), keys[group], text);
}

int tile_order_count(tile_order_t *order, tile_group_t group) {
	load(order);
	return order->lengths[group];
}

int tile_order_at(tile_order_t *order, tile_group_t group, int position) {
	load(order);
	return position >= 0 && position < order->lengths[group] ? order->items[group][position] : -1;
}

bool tile_order_move(tile_order_t *order, int tile, tile_group_t group, int position) {
	load(order);
	if (tile < 0 || tile >= order->count || (group == TILE_HOME && !order->default_home)) return false;
	int *length = &order->lengths[group];
	int *items = order->items[group];
	for (tile_group_t from = TILE_HIDDEN; from < TILE_GROUP_COUNT; from++) {
		int *source = order->items[from];
		int *count = &order->lengths[from];
		for (int i = 0; i < *count; i++) {
			if (source[i] != tile) continue;
			if (!order->default_home && from == TILE_VISIBLE && group == TILE_HIDDEN && *count == 1) return false;
			if (from != TILE_HOME && group == TILE_HOME && *length == HOME_TILE_LIMIT) {
				position = LV_CLAMP(0, position, *length - 1);
				source[i] = items[position];
				items[position] = tile;
				goto changed;
			}
			memmove(source + i, source + i + 1, (size_t)(*count - i - 1) * sizeof(*source));
			--*count;
			goto insert;
		}
	}
	return false;

insert:
	position = LV_CLAMP(0, position, *length);
	memmove(items + position + 1, items + position, (size_t)(*length - position) * sizeof(*items));
	items[position] = tile;
	++*length;
changed:
	save(order, TILE_VISIBLE);
	save(order, TILE_HIDDEN);
	if (order->default_home) save(order, TILE_HOME);
	config_save();
	order->changed();
	return true;
}
