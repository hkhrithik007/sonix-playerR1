// Exercises the real ordered SQL and letter mapping against an in-memory DB.
#include <assert.h>
#include "src/system/library/library.c"

static void check(library_order_t order, bool reverse) {
	library_index_t *ix = library_index_open(LIBRARY_LIST_ALBUMS, LIBRARY_FILTER_NONE, NULL, order, reverse);
	assert(ix && library_index_count(ix) == 8);
	int first[LIBRARY_INDEX_BUCKETS];
	assert(library_index_bucket_rows(ix, first));
	int expected[LIBRARY_INDEX_BUCKETS];
	for (int i = 0; i < LIBRARY_INDEX_BUCKETS; i++) expected[i] = -1;
	for (int i = 0; i < ix->count; i++) {
		int row = row_slot(ix, i);
		char sql[1024];
		bool by_artist = order == LIBRARY_ORDER_ARTIST || order == LIBRARY_ORDER_ARTIST_DESC;
		snprintf(sql, sizeof(sql), "SELECT %s FROM ALBUM_GROUP_TABLE g WHERE g.rowid=%d",
			by_artist ? ALBUM_GROUP_ARTIST : "album", ix->rows[row]);
		sqlite3_stmt *stmt;
		assert(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK);
		assert(sqlite3_step(stmt) == SQLITE_ROW);
		const char *artist = (const char *)sqlite3_column_text(stmt, 0);
		int bucket = library_index_slot(library_index_letter(artist ? artist : ""));
		if (expected[bucket] < 0) expected[bucket] = i;
		sqlite3_finalize(stmt);
	}
	assert(memcmp(first, expected, sizeof(first)) == 0);
	library_index_t *copy = library_index_clone(ix);
	assert(library_index_bucket_rows(copy, first));
	assert(memcmp(first, expected, sizeof(first)) == 0);
	library_index_close(copy);
	library_index_close(ix);
}
static void check_album_merge(void) {
	assert(exec("DELETE FROM ALBUM_GROUP_TABLE; DROP TABLE MEDIA_TABLE"));
	assert(exec("CREATE TABLE MEDIA_TABLE(album TEXT COLLATE NOCASE, album_key TEXT, album_artist TEXT,"
				" path TEXT, year INT)"));
	assert(sqlite3_create_function(db, "sortkey", 1, SQLITE_UTF8, NULL, sortkey_sql, NULL, NULL) == SQLITE_OK);
	assert(exec("INSERT INTO MEDIA_TABLE VALUES"
				"('Shared','old','A','/A/Shared/01.flac',2020),"
				"('shared','old','B','/B/Shared/02.flac',2020),"
				"('Shared','old','C','/A/Shared/03.flac',2020),"
				"('Shared','old','D','/D/Shared/01.flac',2022),"
				"('Shared','old','E','/E/Shared/01.flac',0),"
				"('Shared','old','F','/F/Shared/01.flac',NULL);"));

	assert(album_join_one("Shared") == 6);
	assert(count_rows("SELECT COUNT(*) FROM ALBUM_GROUP_TABLE") == 6);

	rules.join_albums = true;
	assert(album_join_one("Shared") > 0);
	assert(count_rows("SELECT COUNT(*) FROM ALBUM_GROUP_TABLE") == 5);

	rules.merge_albums_by_name = true;
	assert(album_join_one("Shared") == 6);
	assert(count_rows("SELECT COUNT(*) FROM ALBUM_GROUP_TABLE") == 3);
	assert(count_rows("SELECT COUNT(*) FROM MEDIA_TABLE WHERE album_key='m000007e4'") == 3);

	char key[ALBUM_KEY_MAX];
	track_album_key("Shared", "G", "/G/Shared/04.flac", 2020, key, sizeof(key));
	assert(strcmp(key, "m000007e4") == 0);
	track_album_key("", "G", "/G/Other/01.flac", 2020, key, sizeof(key));
	assert(key[0] == 'a');

	rules.merge_albums_by_name = false;
	assert(album_join_one("Shared") == 6);
	assert(count_rows("SELECT COUNT(*) FROM ALBUM_GROUP_TABLE") == 5);
	rules.join_albums = false;
	assert(album_join_one("Shared") == 1);
	assert(count_rows("SELECT COUNT(*) FROM ALBUM_GROUP_TABLE") == 6);
	puts("PASS: name-and-year merge, case-insensitive titles, unknown years, new keys, and restoring both original modes");
}

static void check_stored_totals(void) {
	assert(sqlite3_open(":memory:", &db) == SQLITE_OK);
	for (size_t i = 0; i < sizeof(SCHEMA) / sizeof(SCHEMA[0]); i++) {
		assert(exec(SCHEMA[i]));
	}
	assert(exec("ALTER TABLE MEDIA_TABLE ADD COLUMN album_key TEXT"));
	assert(exec("INSERT INTO ALBUM_GROUP_TABLE VALUES('Shared','one',''),('Shared','two',''),('','other','');"
				"INSERT INTO LISTENING_DAYS(path, day, seconds, plays) VALUES('old','2026-11-20',40,2);"
				"INSERT INTO PLAY_COUNTS(path,plays) VALUES('legacy',8)"));
	assert(totals_install());
	totals_ready = true;
	assert(browse_total(LIBRARY_LIST_ALBUMS, LIBRARY_FILTER_NONE) == 2);
	assert(exec("BEGIN; INSERT INTO ALBUM_GROUP_TABLE VALUES('New','three','')"));
	assert(browse_total(LIBRARY_LIST_ALBUMS, LIBRARY_FILTER_NONE) == 3);
	assert(exec("ROLLBACK"));
	assert(browse_total(LIBRARY_LIST_ALBUMS, LIBRARY_FILTER_NONE) == 2);
	assert(exec("DELETE FROM ALBUM_GROUP_TABLE WHERE album_key='two'"));
	assert(browse_total(LIBRARY_LIST_ALBUMS, LIBRARY_FILTER_NONE) == 1);

	assert(exec("WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<60)"
				" INSERT INTO MEDIA_TABLE(id,path,cue_id,name,artist,album,album_key)"
				" SELECT i,'track'||i,0,'Title'||i,'Artist'||i,'Album'||i,'key'||i FROM n;"
				"INSERT OR REPLACE INTO MEDIA_TABLE(id,path,cue_id,name,artist,album,album_key)"
				" VALUES(1,'track1',0,'Replacement','Artist1','Album1','key1');"
				"INSERT INTO PLAY_COUNTS(path,plays) SELECT path,1 FROM MEDIA_TABLE"));
	assert(browse_total(LIBRARY_LIST_TRACKS, LIBRARY_FILTER_NONE) == 60);
	library_stats_record(stats_session, "track1", "2026-11-20", 5, 1);
	library_stats_record(stats_session, "track1", "2026-11-20", 10, 1);
	assert(exec("DELETE FROM LISTENING_DAYS WHERE path='old'; DELETE FROM PLAY_COUNTS WHERE path='legacy'"));

	struct tm day = {.tm_year = 126, .tm_mon = 10, .tm_mday = 20, .tm_hour = 12, .tm_isdst = -1};
	time_t now = mktime(&day);
	listening_stats_t *stats = malloc(sizeof(*stats));
	assert(stats);
	library_stats_read(STATS_WEEK, now, stats);
	assert(stats->seconds == 15 && stats->plays == 2);
	library_stats_read(STATS_ALL, now, stats);
	assert(stats->seconds == 15 && stats->plays == 60);
	for (int kind = 0; kind < STATS_KINDS; kind++) {
		assert(stats->counts[kind] == 50);
	}
	assert(totals_install()); // reopening leaves the populated totals intact
	assert(browse_total(LIBRARY_LIST_TRACKS, LIBRARY_FILTER_NONE) == 60);
	free(stats);
	totals_ready = false;
	sqlite3_close(db);
	puts("PASS: stored totals backfill, add/remove, replacement, rollback, and 50-entry ranking limit");
}

int main(void) {
	assert(sqlite3_open(":memory:", &db) == SQLITE_OK);
	assert(sqlite3_create_collation(db, "listorder", SQLITE_UTF8, NULL, library_collate_listorder) == SQLITE_OK);
	assert(exec("CREATE TABLE ALBUM_GROUP_TABLE(album TEXT COLLATE NOCASE, album_key TEXT, sortkey TEXT)"));
	assert(exec("CREATE TABLE MEDIA_TABLE(album TEXT, album_key TEXT, album_artist TEXT, artist TEXT, disc INT, dis_id INT)"));
	const char *artists[] = {"The Beatles", "ABBA", "The Beatles", "Zebra", "Álpha", "", "123 Go", "東京"};
	for (int i = 0; i < 8; i++) {
		char sql[1024];
		snprintf(sql, sizeof(sql), "INSERT INTO ALBUM_GROUP_TABLE VALUES('Album %d','%d','');"
			"INSERT INTO MEDIA_TABLE VALUES('Album %d','%d','%s','%s',1,1)", i, i, i, i, artists[i], artists[i]);
		assert(exec(sql));
	}
	// Verify both upgraded indexes and databases still using the collation.
	for (int keyed = 0; keyed < 2; keyed++) {
		sortkeys_ready = keyed;
		if (keyed) {
			for (int i = 0; i < 8; i++) {
				char name[32], key[128];
				snprintf(name, sizeof(name), "Album %d", i);
				library_sort_key(name, key, sizeof(key));
				sqlite3_stmt *stmt;
				assert(sqlite3_prepare_v2(db, "UPDATE ALBUM_GROUP_TABLE SET sortkey=? WHERE album=?", -1, &stmt, NULL) == SQLITE_OK);
				sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
				sqlite3_bind_text(stmt, 2, name, -1, SQLITE_TRANSIENT);
				assert(sqlite3_step(stmt) == SQLITE_DONE);
				sqlite3_finalize(stmt);
			}
		}
		check(LIBRARY_ORDER_ARTIST, false);
		check(LIBRARY_ORDER_ARTIST_DESC, false);
		check(LIBRARY_ORDER_ARTIST, true);
		check(LIBRARY_ORDER_ARTIST_DESC, true);
		check(LIBRARY_ORDER_DEFAULT, false);
		check(LIBRARY_ORDER_DEFAULT, true);
	}
	check_album_merge();
	sqlite3_close(db);
	puts("PASS: artist A-Z/Z-A positions, shared initials, accents, articles, missing artists, non-Latin and cloned indexes");
	check_stored_totals();
}
