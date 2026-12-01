#ifndef GUI_TILEORDER_H
#define GUI_TILEORDER_H

#include "src/gui/shell/gridpage.h"

#define TILE_ORDER_MAX 16
#define HOME_TILE_LIMIT 4

typedef enum {
	TILE_HIDDEN,
	TILE_VISIBLE,
	TILE_HOME,
	TILE_GROUP_COUNT,
} tile_group_t;

typedef struct {
	const char *id;
	grid_entry_t entry;
	bool initially_hidden;
} tile_choice_t;

typedef struct {
	const char *section;
	const tile_choice_t *choices;
	int count;
	const char *default_home;
	void (*changed)(void);
	int items[TILE_GROUP_COUNT][TILE_ORDER_MAX];
	int lengths[TILE_GROUP_COUNT];
	bool loaded;
} tile_order_t;

int tile_order_count(tile_order_t *order, tile_group_t group);
int tile_order_at(tile_order_t *order, tile_group_t group, int position);
bool tile_order_move(tile_order_t *order, int tile, tile_group_t group, int position);

#endif
