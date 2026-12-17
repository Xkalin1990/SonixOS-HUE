#include "carmode.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl/lvgl.h"

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/quickpanel.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/topbar.h"
#include "src/system/audio/alsa-controls.h"
#include "src/system/audio/audio.h"
#include "src/system/bluetooth/bluetooth.h"
#include "src/system/core/config.h"
#include "src/system/device/power.h"
#include "src/system/library/library.h"
#include "src/system/library/metadata.h"
#include "src/system/library/playlists.h"
#include "src/system/playback/device_state.h"
#include "src/system/playback/playlist.h"

// Car Mode does not need twice-per-second background refreshes. One refresh
// per second keeps progress and status responsive while reducing wake-ups.
#define CAR_POLL_MS 1000
#define CAR_ART_SIZE 100
#define CAR_NAV_PAGE_SIZE 5
#define CAR_VOL_STEP 5
#define CAR_CFG_SECTION "carmode"
#define CAR_CFG_KEEP_AWAKE "keep_screen_on"

typedef enum {
	NAV_MODE_QUEUE = 0,
	NAV_MODE_PLAYLISTS,
	NAV_MODE_PLAYLIST_TRACKS,
} nav_mode_t;

typedef struct {
	lv_obj_t *btn;
	lv_obj_t *num_lbl;
	lv_obj_t *title_lbl;
	lv_obj_t *sub_lbl;
	lv_obj_t *badge;
	lv_obj_t *badge_lbl;
} nav_row_t;

static gui_config_t *car_cfg;
static bool car_open;
static bool keep_screen_on = true;
static lv_timer_t *poll_timer;

static lv_obj_t *root;
static lv_obj_t *player_view;
static lv_obj_t *nav_view;

// Primary view widgets
static lv_obj_t *top_bar;
static lv_obj_t *clock_lbl;
static lv_obj_t *bt_lbl;
static lv_obj_t *awake_btn;
static lv_obj_t *awake_icon;
static lv_obj_t *awake_lbl;
static lv_obj_t *exit_btn;
static lv_obj_t *exit_lbl;

static lv_obj_t *info_card;
static lv_obj_t *art_box;
static lv_obj_t *art_placeholder;
static lv_obj_t *art_img;
static lv_obj_t *title_lbl;
static lv_obj_t *artist_lbl;
static lv_obj_t *meta_pill;
static lv_obj_t *meta_lbl;
static lv_obj_t *elapsed_lbl;
static lv_obj_t *total_lbl;
static lv_obj_t *progress_bar;

static lv_obj_t *play_btn;
static lv_obj_t *play_icon;
static lv_obj_t *play_lbl;

static lv_obj_t *prev_btn;
static lv_obj_t *prev_icon;
static lv_obj_t *prev_lbl;
static lv_obj_t *next_btn;
static lv_obj_t *next_icon;
static lv_obj_t *next_lbl;

static lv_obj_t *queue_btn;
static lv_obj_t *queue_icon;
static lv_obj_t *queue_lbl;
static lv_obj_t *playlists_btn;
static lv_obj_t *playlists_icon;
static lv_obj_t *playlists_lbl;

static lv_obj_t *vol_down_btn;
static lv_obj_t *vol_down_lbl;
static lv_obj_t *vol_down_pct;
static lv_obj_t *vol_up_btn;
static lv_obj_t *vol_up_lbl;
static lv_obj_t *vol_up_pct;

static lv_obj_t *fav_btn;
static lv_obj_t *fav_icon;
static lv_obj_t *fav_lbl;
static lv_obj_t *mode_btn;
static lv_obj_t *mode_lbl;
static lv_obj_t *mode_sub_lbl;

// Navigation view widgets
static lv_obj_t *nav_top_bar;
static lv_obj_t *nav_back_btn;
static lv_obj_t *nav_back_lbl;
static lv_obj_t *nav_title_lbl;
static lv_obj_t *nav_empty_lbl;
static nav_row_t nav_rows[CAR_NAV_PAGE_SIZE];
static lv_obj_t *nav_up_btn;
static lv_obj_t *nav_up_icon;
static lv_obj_t *nav_up_lbl;
static lv_obj_t *nav_play_btn;
static lv_obj_t *nav_play_icon;
static lv_obj_t *nav_down_btn;
static lv_obj_t *nav_down_icon;
static lv_obj_t *nav_down_lbl;

// Cover copy state (never shares player_set_cover_release_cb with screensaver)
static cover_image_t art_copy;
static bool art_loaded;
static uint64_t art_id_loaded;
static char art_file_loaded[512];

// Cached UI snapshot values to skip redundant LVGL relayouts
static bool last_playing;
static bool last_fav;
static int last_queue_rev = -1;
static int last_queue_idx = -1;

// Navigation state
static nav_mode_t nav_mode = NAV_MODE_QUEUE;
static int nav_page;
static char **pl_names;
static int *pl_counts;
static int pl_name_count;
static int pl_name_cap;
static char selected_playlist[256];
static char **pl_paths;
static char **pl_titles;
static char **pl_artists;
static int pl_track_count;

static void refresh_all(void);
static void nav_bind(void);

static void fmt_mmss(double secs, char *out, size_t size) {
	if (secs < 0.0) {
		secs = 0.0;
	}
	int total = (int)(secs + 0.5);
	int h = total / 3600;
	int m = (total % 3600) / 60;
	int s = total % 60;
	if (h > 0) {
		snprintf(out, size, "%d:%02d:%02d", h, m, s);
	} else {
		snprintf(out, size, "%02d:%02d", m, s);
	}
}

static const char *path_basename_no_ext(const char *path, char *buf, size_t size) {
	if (!buf || size == 0) {
		return "";
	}
	if (!path || !path[0]) {
		buf[0] = '\0';
		return buf;
	}
	const char *slash = strrchr(path, '/');
	const char *name = slash ? slash + 1 : path;
	snprintf(buf, size, "%.*s", (int)(size - 1), name);
	char *dot = strrchr(buf, '.');
	if (dot && dot != buf) {
		*dot = '\0';
	}
	return buf;
}

static lv_color_t border_color(void) {
	const theme_palette_t *t = theme();
	return lv_color_mix(t->text_secondary, t->surface, t->dark ? LV_OPA_30 : LV_OPA_40);
}

static lv_obj_t *make_card_box(lv_obj_t *parent, int radius) {
	lv_obj_t *obj = lv_obj_create(parent);
	lv_obj_set_style_radius(obj, radius, 0);
	lv_obj_set_style_border_width(obj, 1, 0);
	lv_obj_set_style_shadow_width(obj, 0, 0);
	lv_obj_set_style_pad_all(obj, 0, 0);
	lv_obj_set_scrollable(obj, false);
	lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
	return obj;
}

static lv_obj_t *make_button(lv_obj_t *parent, int radius, lv_event_cb_t cb, void *user) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_set_style_radius(btn, radius, 0);
	lv_obj_set_style_border_width(btn, 1, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_pad_all(btn, 0, 0);
	lv_obj_set_scrollable(btn, false);
	lv_obj_set_scrollbar_mode(btn, LV_SCROLLBAR_MODE_OFF);
	if (cb) {
		lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user);
	}
	return btn;
}

static void free_playlist_names(void) {
	if (pl_names) {
		for (int i = 0; i < pl_name_count; i++) {
			free(pl_names[i]);
		}
		free(pl_names);
		pl_names = NULL;
	}
	free(pl_counts);
	pl_counts = NULL;
	pl_name_count = 0;
	pl_name_cap = 0;
}

static void free_playlist_tracks(void) {
	if (pl_paths) {
		playlists_free_list(pl_paths, pl_track_count);
		pl_paths = NULL;
	}
	if (pl_titles) {
		playlists_free_list(pl_titles, pl_track_count);
		pl_titles = NULL;
	}
	if (pl_artists) {
		playlists_free_list(pl_artists, pl_track_count);
		pl_artists = NULL;
	}
	pl_track_count = 0;
}

static void release_art(void) {
	if (art_img) {
		lv_image_set_src(art_img, NULL);
		lv_obj_set_hidden(art_img, true);
	}
	if (art_placeholder) {
		lv_obj_set_hidden(art_placeholder, false);
	}
	if (art_loaded) {
		cover_free(&art_copy);
		art_loaded = false;
	}
	art_id_loaded = 0;
	art_file_loaded[0] = '\0';
}

static void paint_awake_button(void) {
	if (!awake_btn) {
		return;
	}
	const theme_palette_t *t = theme();
	if (keep_screen_on) {
		lv_obj_set_style_bg_color(awake_btn, t->accent, 0);
		lv_obj_set_style_bg_color(awake_btn, lv_color_mix(t->accent, lv_color_black(), LV_OPA_20), LV_STATE_PRESSED);
		lv_obj_set_style_border_color(awake_btn, t->accent, 0);
		lv_obj_set_style_image_recolor(awake_icon, lv_color_white(), 0);
		lv_obj_set_style_text_color(awake_lbl, lv_color_white(), 0);
	} else {
		lv_obj_set_style_bg_color(awake_btn, t->surface, 0);
		lv_obj_set_style_bg_color(awake_btn, t->surface_pressed, LV_STATE_PRESSED);
		lv_obj_set_style_border_color(awake_btn, border_color(), 0);
		lv_obj_set_style_image_recolor(awake_icon, t->text_secondary, 0);
		lv_obj_set_style_text_color(awake_lbl, t->text_secondary, 0);
	}
}

static void paint_fav_button(bool is_fav) {
	if (!fav_btn) {
		return;
	}
	const theme_palette_t *t = theme();
	lv_image_set_src(fav_icon, is_fav ? &icon_star_filled : &icon_star);
	lv_obj_set_style_border_width(fav_btn, is_fav ? 2 : 1, 0);
	lv_obj_set_style_border_color(fav_btn, is_fav ? t->accent : border_color(), 0);
	lv_obj_set_style_image_recolor(fav_icon, is_fav ? t->accent : t->text_secondary, 0);
	lv_obj_set_style_text_color(fav_lbl, is_fav ? t->text_primary : t->text_secondary, 0);
}

static void paint_play_buttons(bool playing) {
	const theme_palette_t *t = theme();
	if (play_btn) {
		lv_obj_set_style_bg_color(play_btn, t->accent, 0);
		lv_obj_set_style_bg_color(play_btn, lv_color_mix(t->accent, lv_color_black(), LV_OPA_20), LV_STATE_PRESSED);
		lv_obj_set_style_border_width(play_btn, 0, 0);
		lv_image_set_src(play_icon, playing ? &icon_pause_large : &icon_play_large);
		lv_label_set_text(play_lbl, playing ? "PAUSE" : "PLAY");
	}
	if (nav_play_btn) {
		lv_obj_set_style_bg_color(nav_play_btn, t->accent, 0);
		lv_obj_set_style_bg_color(nav_play_btn, lv_color_mix(t->accent, lv_color_black(), LV_OPA_20), LV_STATE_PRESSED);
		lv_obj_set_style_border_width(nav_play_btn, 0, 0);
		lv_image_set_src(nav_play_icon, playing ? &icon_pause_large : &icon_play_large);
	}
}

static void paint_mode_button(void) {
	if (!mode_btn) {
		return;
	}
	const theme_palette_t *t = theme();
	playback_mode_t m = playlist_get_mode();
	const char *main_txt = "NORM";
	const char *sub_txt = "OFF";
	bool active = true;

	switch (m) {
	case PLAYBACK_MODE_REPEAT_ALL:
		main_txt = "REP";
		sub_txt = "ALL";
		break;
	case PLAYBACK_MODE_REPEAT_ONE:
		main_txt = "REP";
		sub_txt = "ONE";
		break;
	case PLAYBACK_MODE_SHUFFLE:
		main_txt = "SHUF";
		sub_txt = "ON";
		break;
	case PLAYBACK_MODE_SHUFFLE_REPEAT:
		main_txt = "SHUF";
		sub_txt = "LOOP";
		break;
	case PLAYBACK_MODE_NORMAL:
	default:
		main_txt = "NORM";
		sub_txt = "OFF";
		active = false;
		break;
	}

	lv_label_set_text(mode_lbl, main_txt);
	lv_label_set_text(mode_sub_lbl, sub_txt);
	lv_obj_set_style_text_color(mode_lbl, active ? t->accent : t->text_primary, 0);
	lv_obj_set_style_text_color(mode_sub_lbl, active ? t->accent : t->text_secondary, 0);
	lv_obj_set_style_border_color(mode_btn, active ? t->accent : border_color(), 0);
}

static void apply_surface_btn_theme(lv_obj_t *btn, lv_color_t bg, lv_color_t pressed, lv_color_t bdr, int bdr_w) {
	lv_obj_set_style_bg_color(btn, bg, 0);
	lv_obj_set_style_bg_color(btn, pressed, LV_STATE_PRESSED);
	lv_obj_set_style_border_color(btn, bdr, 0);
	lv_obj_set_style_border_width(btn, bdr_w, 0);
}

static void carmode_apply_theme(void) {
	if (!root) {
		return;
	}
	const theme_palette_t *t = theme();
	lv_color_t bdr = border_color();

	lv_obj_set_style_bg_color(root, t->screen_bg, 0);

	// Top bar
	lv_obj_set_style_bg_color(top_bar, t->panel, 0);
	lv_obj_set_style_border_color(top_bar, bdr, 0);
	lv_obj_set_style_text_color(clock_lbl, t->text_primary, 0);
	apply_surface_btn_theme(exit_btn, t->surface, t->surface_pressed, bdr, 1);
	lv_obj_set_style_text_color(exit_lbl, t->text_primary, 0);
	paint_awake_button();

	// Info card
	lv_obj_set_style_bg_color(info_card, t->surface, 0);
	lv_obj_set_style_border_color(info_card, bdr, 0);
	lv_obj_set_style_bg_color(art_box, t->cover_bg, 0);
	lv_obj_set_style_image_recolor(art_placeholder, t->text_secondary, 0);
	lv_obj_set_style_text_color(title_lbl, t->text_primary, 0);
	lv_obj_set_style_text_color(artist_lbl, t->text_secondary, 0);
	lv_obj_set_style_bg_color(meta_pill, t->panel, 0);
	lv_obj_set_style_border_color(meta_pill, bdr, 0);
	lv_obj_set_style_text_color(meta_lbl, t->text_secondary, 0);
	lv_obj_set_style_text_color(elapsed_lbl, t->text_primary, 0);
	lv_obj_set_style_text_color(total_lbl, t->text_secondary, 0);
	lv_obj_set_style_bg_color(progress_bar, t->surface_pressed, LV_PART_MAIN);
	lv_obj_set_style_bg_color(progress_bar, t->accent, LV_PART_INDICATOR);

	// Transport & Navigation buttons
	paint_play_buttons(last_playing);
	apply_surface_btn_theme(prev_btn, t->surface, t->surface_pressed, bdr, 2);
	lv_obj_set_style_image_recolor(prev_icon, t->text_primary, 0);
	lv_obj_set_style_text_color(prev_lbl, t->text_primary, 0);

	apply_surface_btn_theme(next_btn, t->surface, t->surface_pressed, bdr, 2);
	lv_obj_set_style_image_recolor(next_icon, t->text_primary, 0);
	lv_obj_set_style_text_color(next_lbl, t->text_primary, 0);

	lv_color_t nav_bg = lv_color_mix(t->surface_pressed, t->surface, LV_OPA_50);
	apply_surface_btn_theme(queue_btn, nav_bg, t->surface_pressed, bdr, 1);
	lv_obj_set_style_image_recolor(queue_icon, t->text_primary, 0);
	lv_obj_set_style_text_color(queue_lbl, t->text_primary, 0);

	apply_surface_btn_theme(playlists_btn, nav_bg, t->surface_pressed, bdr, 1);
	lv_obj_set_style_image_recolor(playlists_icon, t->text_primary, 0);
	lv_obj_set_style_text_color(playlists_lbl, t->text_primary, 0);

	// Bottom utilities
	apply_surface_btn_theme(vol_down_btn, t->surface, t->surface_pressed, bdr, 1);
	lv_obj_set_style_text_color(vol_down_lbl, t->text_primary, 0);
	lv_obj_set_style_text_color(vol_down_pct, t->text_secondary, 0);

	apply_surface_btn_theme(vol_up_btn, t->surface, t->surface_pressed, bdr, 1);
	lv_obj_set_style_text_color(vol_up_lbl, t->text_primary, 0);
	lv_obj_set_style_text_color(vol_up_pct, t->text_secondary, 0);

	apply_surface_btn_theme(fav_btn, t->surface, t->surface_pressed, bdr, 1);
	paint_fav_button(last_fav);

	apply_surface_btn_theme(mode_btn, t->surface, t->surface_pressed, bdr, 1);
	paint_mode_button();

	// Navigation view
	lv_obj_set_style_bg_color(nav_top_bar, t->panel, 0);
	lv_obj_set_style_border_color(nav_top_bar, bdr, 0);
	apply_surface_btn_theme(nav_back_btn, t->accent, lv_color_mix(t->accent, lv_color_black(), LV_OPA_20), t->accent, 0);
	lv_obj_set_style_text_color(nav_back_lbl, lv_color_white(), 0);
	lv_obj_set_style_text_color(nav_title_lbl, t->text_primary, 0);
	lv_obj_set_style_text_color(nav_empty_lbl, t->text_secondary, 0);

	apply_surface_btn_theme(nav_up_btn, nav_bg, t->surface_pressed, bdr, 1);
	lv_obj_set_style_image_recolor(nav_up_icon, t->text_primary, 0);
	lv_obj_set_style_text_color(nav_up_lbl, t->text_primary, 0);

	apply_surface_btn_theme(nav_down_btn, nav_bg, t->surface_pressed, bdr, 1);
	lv_obj_set_style_image_recolor(nav_down_icon, t->text_primary, 0);
	lv_obj_set_style_text_color(nav_down_lbl, t->text_primary, 0);

	if (car_open && !lv_obj_is_hidden(nav_view)) {
		nav_bind();
	}
}

static void update_clock_and_bt(void) {
	time_t now = time(NULL);
	struct tm tm_now;
	if (localtime_r(&now, &tm_now)) {
		lv_label_set_text_fmt(clock_lbl, "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
	}
	const theme_palette_t *t = theme();
	bt_state_t bt = bluetooth_get_state();
	if (bt == BT_STATE_OFF) {
		lv_obj_set_hidden(bt_lbl, true);
	} else {
		lv_obj_set_hidden(bt_lbl, false);
		lv_obj_set_style_text_color(bt_lbl, bt == BT_STATE_CONNECTED ? t->accent : t->text_secondary, 0);
	}
}

static void update_art(const device_state_t *state) {
	if (state->live || !state->current_file[0]) {
		if (art_loaded || art_file_loaded[0]) {
			release_art();
		}
		return;
	}

	cover_image_t next_img;
	uint64_t next_id = 0;
	if (!player_cover_copy(CAR_ART_SIZE, &next_img, &next_id)) {
		if (strcmp(art_file_loaded, state->current_file) != 0) {
			release_art();
		}
		return;
	}

	// Avoid re-blitting the exact same cover every 500ms poll tick
	if (art_loaded && ((next_id != 0 && next_id == art_id_loaded) ||
					   (next_id == 0 && strcmp(art_file_loaded, state->current_file) == 0))) {
		cover_free(&next_img);
		return;
	}

	lv_image_set_src(art_img, NULL);
	if (art_loaded) {
		cover_free(&art_copy);
	}
	art_copy = next_img;
	art_copy.dsc.data = art_copy.pixels;
	art_loaded = true;
	art_id_loaded = next_id;
	snprintf(art_file_loaded, sizeof(art_file_loaded), "%s", state->current_file);

	lv_obj_set_hidden(art_placeholder, true);
	lv_obj_set_hidden(art_img, false);
	lv_image_set_src(art_img, &art_copy.dsc);
}

static void format_meta_line(const device_state_t *state, char *out, size_t size) {
	char fmt[40] = "";
	if (state->live) {
		snprintf(fmt, sizeof(fmt), "LIVE STREAM");
	} else if (state->stream_sample_rate > 0 && state->current_file[0]) {
		int dsd = audio_get_dsd_multiple();
		if (dsd > 0) {
			snprintf(fmt, sizeof(fmt), "DSD%d", dsd);
		} else {
			char codec[16] = "";
			audio_get_stream_codec(codec, sizeof(codec));
			if (!codec[0]) {
				const char *dot = strrchr(state->current_file, '.');
				if (dot) {
					size_t k = 0;
					for (const char *c = dot + 1; *c && k < sizeof(codec) - 1; c++) {
						codec[k++] = (char)((*c >= 'a' && *c <= 'z') ? *c - 32 : *c);
					}
					codec[k] = '\0';
				}
			}
			if (audio_stream_is_lossy()) {
				int kbps = audio_get_stream_bitrate_kbps();
				if (kbps > 0) {
					snprintf(fmt, sizeof(fmt), "%s %d", codec[0] ? codec : "AUDIO", kbps);
				} else {
					snprintf(fmt, sizeof(fmt), "%s", codec[0] ? codec : "AUDIO");
				}
			} else {
				int bits = audio_get_stream_bits();
				snprintf(fmt, sizeof(fmt), "%s %d/%.1f", codec[0] ? codec : "PCM", bits > 0 ? bits : 16,
						 state->stream_sample_rate / 1000.0);
			}
		}
	}

	int pos = 0;
	int cnt = 0;
	bool has_q = player_queue_position(&pos, &cnt);
	if (fmt[0] && has_q) {
		snprintf(out, size, "%s  •  %02d / %02d", fmt, pos, cnt);
	} else if (fmt[0]) {
		snprintf(out, size, "%s", fmt);
	} else if (has_q) {
		snprintf(out, size, "TRACK %02d / %02d", pos, cnt);
	} else {
		snprintf(out, size, "CAR MODE");
	}
}

static void refresh_volume_labels(int percent) {
	if (!vol_down_pct || !vol_up_pct) {
		return;
	}
	if (percent < 0) {
		percent = 0;
	}
	if (percent > 100) {
		percent = 100;
	}
	lv_label_set_text_fmt(vol_down_pct, "%d%%", percent);
	lv_label_set_text_fmt(vol_up_pct, "%d%%", percent);
	lv_color_t c = percent > VOLUME_WARN_PERCENT ? VOLUME_WARN_COLOR : theme()->text_secondary;
	lv_obj_set_style_text_color(vol_down_pct, c, 0);
	lv_obj_set_style_text_color(vol_up_pct, c, 0);
}

static void refresh_all(void) {
	if (!car_open) {
		return;
	}

	update_clock_and_bt();

	device_state_t state;
	device_state_get(&state);

	bool playing = state.status == AUDIO_STATUS_PLAYING;
	if (playing != last_playing) {
		last_playing = playing;
		paint_play_buttons(playing);
	}

	// Title / Artist / Album
	char fallback_title[256];
	const char *title = state.metadata.title[0] ? state.metadata.title
												: path_basename_no_ext(state.current_file, fallback_title, sizeof(fallback_title));
	if (!title || !title[0]) {
		title = "Nothing Playing";
	}
	lv_label_set_text(title_lbl, title);

	const char *shown_artist = metadata_shown_artist(&state.metadata);
	if (shown_artist && shown_artist[0] && state.metadata.album[0]) {
		lv_label_set_text_fmt(artist_lbl, "%s  •  %s", shown_artist, state.metadata.album);
	} else if (shown_artist && shown_artist[0]) {
		lv_label_set_text(artist_lbl, shown_artist);
	} else if (state.metadata.album[0]) {
		lv_label_set_text(artist_lbl, state.metadata.album);
	} else {
		lv_label_set_text(artist_lbl, state.live ? "Internet Radio" : "Ready");
	}

	char meta_buf[64];
	format_meta_line(&state, meta_buf, sizeof(meta_buf));
	lv_label_set_text(meta_lbl, meta_buf);

	// Progress bar
	if (state.live || state.progress_total_secs <= 0.5) {
		lv_label_set_text(elapsed_lbl, state.live ? "LIVE" : "--:--");
		lv_label_set_text(total_lbl, state.live ? "" : "--:--");
		lv_bar_set_value(progress_bar, state.live ? 100 : 0, LV_ANIM_OFF);
	} else {
		char cur_str[16], tot_str[16];
		fmt_mmss(state.progress_current_secs, cur_str, sizeof(cur_str));
		fmt_mmss(state.progress_total_secs, tot_str, sizeof(tot_str));
		lv_label_set_text(elapsed_lbl, cur_str);
		lv_label_set_text(total_lbl, tot_str);
		int pct = (int)((state.progress_current_secs * 1000.0) / state.progress_total_secs);
		if (pct < 0) {
			pct = 0;
		}
		if (pct > 1000) {
			pct = 1000;
		}
		lv_bar_set_value(progress_bar, pct, LV_ANIM_OFF);
	}

	update_art(&state);

	bool is_fav = (!state.live && state.current_file[0]) ? library_fav_contains(state.current_file) : false;
	if (is_fav != last_fav) {
		last_fav = is_fav;
		paint_fav_button(is_fav);
	}

	paint_mode_button();
	refresh_volume_labels(get_volume_percent());

	if (!lv_obj_is_hidden(nav_view) && nav_mode == NAV_MODE_QUEUE) {
		int rev = (int)playlist_revision();
		int idx = playlist_current_index();
		if (rev != last_queue_rev || idx != last_queue_idx) {
			last_queue_rev = rev;
			last_queue_idx = idx;
			nav_bind();
		}
	}
}

static void poll_timer_cb(lv_timer_t *t) {
	(void)t;
	refresh_all();
}

// ---------------------------------------------------------------------------
// Car Navigation (Queue / Playlists / Playlist Tracks)
// ---------------------------------------------------------------------------

static bool collect_playlist_name_cb(const char *name, void *user) {
	(void)user;
	if (pl_name_count >= pl_name_cap) {
		int next_cap = pl_name_cap ? pl_name_cap * 2 : 16;
		char **nn = realloc(pl_names, (size_t)next_cap * sizeof(char *));
		int *nc = realloc(pl_counts, (size_t)next_cap * sizeof(int));
		if (!nn || !nc) {
			free(nn ? nn : pl_names);
			free(nc ? nc : pl_counts);
			pl_names = NULL;
			pl_counts = NULL;
			pl_name_count = 0;
			pl_name_cap = 0;
			return false;
		}
		pl_names = nn;
		pl_counts = nc;
		pl_name_cap = next_cap;
	}
	pl_names[pl_name_count] = strdup(name);
	if (!pl_names[pl_name_count]) {
		return false;
	}
	pl_counts[pl_name_count] = playlists_count_tracks(name);
	pl_name_count++;
	return true;
}

static int nav_item_count(void) {
	switch (nav_mode) {
	case NAV_MODE_QUEUE:
		return playlist_count();
	case NAV_MODE_PLAYLISTS:
		return pl_name_count;
	case NAV_MODE_PLAYLIST_TRACKS:
		return pl_track_count;
	}
	return 0;
}

static void nav_bind(void) {
	const theme_palette_t *t = theme();
	lv_color_t bdr = border_color();

	int total = nav_item_count();
	int total_pages = total > 0 ? (total + CAR_NAV_PAGE_SIZE - 1) / CAR_NAV_PAGE_SIZE : 1;
	if (nav_page < 0) {
		nav_page = 0;
	}
	if (nav_page >= total_pages) {
		nav_page = total_pages - 1;
	}

	if (nav_mode == NAV_MODE_QUEUE) {
		lv_label_set_text_fmt(nav_title_lbl, "QUEUE (%d)  %d/%d", total, nav_page + 1, total_pages);
	} else if (nav_mode == NAV_MODE_PLAYLISTS) {
		lv_label_set_text_fmt(nav_title_lbl, "PLAYLISTS (%d)  %d/%d", total, nav_page + 1, total_pages);
	} else {
		lv_label_set_text_fmt(nav_title_lbl, "%s  %d/%d", selected_playlist, nav_page + 1, total_pages);
	}

	lv_obj_set_hidden(nav_empty_lbl, total > 0);
	if (total == 0) {
		lv_label_set_text(nav_empty_lbl, nav_mode == NAV_MODE_PLAYLISTS ? "No playlists found"
										 : (nav_mode == NAV_MODE_PLAYLIST_TRACKS ? "Playlist is empty" : "Queue is empty"));
	}

	int cur_q_idx = playlist_current_index();
	int start = nav_page * CAR_NAV_PAGE_SIZE;
	for (int i = 0; i < CAR_NAV_PAGE_SIZE; i++) {
		int idx = start + i;
		nav_row_t *r = &nav_rows[i];
		if (idx >= total) {
			lv_obj_set_hidden(r->btn, true);
			continue;
		}
		lv_obj_set_hidden(r->btn, false);

		bool active = false;
		char title_buf[256] = "";
		char sub_buf[256] = "";

		if (nav_mode == NAV_MODE_QUEUE) {
			active = (idx == cur_q_idx);
			char path[512];
			if (playlist_path_at(idx, path, sizeof(path))) {
				if (!library_track_title(path, title_buf, sizeof(title_buf))) {
					path_basename_no_ext(path, title_buf, sizeof(title_buf));
				}
			} else {
				snprintf(title_buf, sizeof(title_buf), "Track %d", idx + 1);
			}
			snprintf(sub_buf, sizeof(sub_buf), active ? "Now Playing" : "Tap to play");
		} else if (nav_mode == NAV_MODE_PLAYLISTS) {
			snprintf(title_buf, sizeof(title_buf), "%s", pl_names[idx]);
			snprintf(sub_buf, sizeof(sub_buf), "%d track%s", pl_counts[idx], pl_counts[idx] == 1 ? "" : "s");
		} else {
			if (pl_titles && pl_titles[idx] && pl_titles[idx][0]) {
				snprintf(title_buf, sizeof(title_buf), "%s", pl_titles[idx]);
			} else if (pl_paths && pl_paths[idx]) {
				path_basename_no_ext(pl_paths[idx], title_buf, sizeof(title_buf));
			}
			if (pl_artists && pl_artists[idx] && pl_artists[idx][0]) {
				snprintf(sub_buf, sizeof(sub_buf), "%s", pl_artists[idx]);
			} else {
				snprintf(sub_buf, sizeof(sub_buf), "Tap to play playlist");
			}
		}

		lv_label_set_text_fmt(r->num_lbl, "%02d", idx + 1);
		lv_label_set_text(r->title_lbl, title_buf);
		lv_label_set_text(r->sub_lbl, sub_buf);

		lv_color_t row_bg = active ? lv_color_mix(t->accent, t->surface, LV_OPA_20) : t->surface;
		apply_surface_btn_theme(r->btn, row_bg, t->surface_pressed, active ? t->accent : bdr, active ? 2 : 1);
		lv_obj_set_style_text_color(r->num_lbl, active ? t->accent : t->text_secondary, 0);
		lv_obj_set_style_text_color(r->title_lbl, t->text_primary, 0);
		lv_obj_set_style_text_color(r->sub_lbl, active ? t->accent : t->text_secondary, 0);
		lv_obj_set_hidden(r->badge, !active);
		if (active) {
			lv_obj_set_style_bg_color(r->badge, t->accent, 0);
			lv_obj_set_style_text_color(r->badge_lbl, lv_color_white(), 0);
		}
	}

	lv_obj_set_style_opa(nav_up_btn, nav_page > 0 ? LV_OPA_COVER : LV_OPA_40, 0);
	lv_obj_set_style_opa(nav_down_btn, nav_page + 1 < total_pages ? LV_OPA_COVER : LV_OPA_40, 0);
}

static void show_player_view(void) {
	lv_obj_set_hidden(nav_view, true);
	lv_obj_set_hidden(player_view, false);
	refresh_all();
}

static void show_nav_queue(void) {
	nav_mode = NAV_MODE_QUEUE;
	last_queue_rev = (int)playlist_revision();
	last_queue_idx = playlist_current_index();
	nav_page = last_queue_idx >= 0 ? (last_queue_idx / CAR_NAV_PAGE_SIZE) : 0;
	lv_obj_set_hidden(player_view, true);
	lv_obj_set_hidden(nav_view, false);
	nav_bind();
}

static void show_nav_playlists(void) {
	free_playlist_names();
	playlists_for_each(collect_playlist_name_cb, NULL);
	nav_mode = NAV_MODE_PLAYLISTS;
	nav_page = 0;
	lv_obj_set_hidden(player_view, true);
	lv_obj_set_hidden(nav_view, false);
	nav_bind();
}

static void show_nav_playlist_tracks(const char *name) {
	free_playlist_tracks();
	snprintf(selected_playlist, sizeof(selected_playlist), "%s", name);
	pl_track_count = playlists_load(name, &pl_paths, &pl_titles, &pl_artists);
	if (pl_track_count < 0) {
		pl_track_count = 0;
	}
	nav_mode = NAV_MODE_PLAYLIST_TRACKS;
	nav_page = 0;
	nav_bind();
}

// ---------------------------------------------------------------------------
// Button callbacks
// ---------------------------------------------------------------------------

// Allows pulling down the Quick Panel from Car Mode's top bar so Car Mode
// can be toggled from the top drop-down menu as well as the EXIT button.
static void car_top_drag_cb(lv_event_t *e) {
	static lv_point_t start;
	static bool tracking;
	static bool engaged;

	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}

	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) {
		lv_indev_get_point(indev, &start);
		tracking = !quickpanel_is_open() && !quickpanel_blocked();
		engaged = false;
		return;
	}
	if (!tracking) {
		return;
	}

	lv_point_t p;
	lv_indev_get_point(indev, &p);
	int dy = p.y - start.y;

	if (code == LV_EVENT_PRESSING) {
		if (!engaged) {
			if (dy < 8) {
				return;
			}
			engaged = true;
			quickpanel_drag_begin();
		}
		quickpanel_drag_update(dy);
		return;
	}

	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		tracking = false;
		if (engaged) {
			engaged = false;
			quickpanel_drag_end();
			return;
		}
		if (dy >= 30) {
			quickpanel_open();
		}
	}
}

static void attach_top_drag(lv_obj_t *bar) {
	lv_obj_set_clickable(bar, true);
	lv_obj_add_event_cb(bar, car_top_drag_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(bar, car_top_drag_cb, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(bar, car_top_drag_cb, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(bar, car_top_drag_cb, LV_EVENT_PRESS_LOST, NULL);
}

static void awake_cb(lv_event_t *e) {
	(void)e;
	keep_screen_on = !keep_screen_on;
	config_set_bool(CAR_CFG_SECTION, CAR_CFG_KEEP_AWAKE, keep_screen_on);
	config_save();
	power_hold_screen_for_car_mode(keep_screen_on);
	paint_awake_button();
}

static void exit_cb(lv_event_t *e) {
	(void)e;
	carmode_close();
}

static void play_pause_cb(lv_event_t *e) {
	(void)e;
	player_key_play_pause();
	refresh_all();
}

static void prev_cb(lv_event_t *e) {
	(void)e;
	player_screen_prev();
	refresh_all();
}

static void next_cb(lv_event_t *e) {
	(void)e;
	player_screen_next();
	refresh_all();
}

static void queue_open_cb(lv_event_t *e) {
	(void)e;
	show_nav_queue();
}

static void playlists_open_cb(lv_event_t *e) {
	(void)e;
	show_nav_playlists();
}

static void vol_down_cb(lv_event_t *e) {
	(void)e;
	change_volume_percent(-CAR_VOL_STEP);
	int pct = get_volume_percent();
	topbar_refresh_volume(pct);
	refresh_volume_labels(pct);
}

static void vol_up_cb(lv_event_t *e) {
	(void)e;
	change_volume_percent(CAR_VOL_STEP);
	int pct = get_volume_percent();
	topbar_refresh_volume(pct);
	refresh_volume_labels(pct);
}

static void fav_cb(lv_event_t *e) {
	(void)e;
	device_state_t state;
	device_state_get(&state);
	if (state.live || !state.current_file[0]) {
		return;
	}
	char fallback[256];
	const char *title = state.metadata.title[0]
							? state.metadata.title
							: path_basename_no_ext(state.current_file, fallback, sizeof(fallback));
	bool now_fav = library_fav_toggle(state.current_file, title, state.metadata.artist);
	last_fav = now_fav;
	paint_fav_button(now_fav);
	player_refresh_now_playing();
}

static void mode_cb(lv_event_t *e) {
	(void)e;
	playlist_cycle_mode();
	paint_mode_button();
	player_refresh_now_playing();
}

static void nav_back_cb(lv_event_t *e) {
	(void)e;
	if (nav_mode == NAV_MODE_PLAYLIST_TRACKS) {
		free_playlist_tracks();
		show_nav_playlists();
	} else {
		show_player_view();
	}
}

static void nav_up_cb(lv_event_t *e) {
	(void)e;
	if (nav_page > 0) {
		nav_page--;
		nav_bind();
	}
}

static void nav_down_cb(lv_event_t *e) {
	(void)e;
	int total = nav_item_count();
	int total_pages = total > 0 ? (total + CAR_NAV_PAGE_SIZE - 1) / CAR_NAV_PAGE_SIZE : 1;
	if (nav_page + 1 < total_pages) {
		nav_page++;
		nav_bind();
	}
}

static void nav_row_cb(lv_event_t *e) {
	int slot = (int)(intptr_t)lv_event_get_user_data(e);
	int idx = nav_page * CAR_NAV_PAGE_SIZE + slot;
	int total = nav_item_count();
	if (idx < 0 || idx >= total) {
		return;
	}

	if (nav_mode == NAV_MODE_QUEUE) {
		device_state_play_queue_index(idx);
		player_refresh_now_playing();
		show_player_view();
	} else if (nav_mode == NAV_MODE_PLAYLISTS) {
		show_nav_playlist_tracks(pl_names[idx]);
	} else {
		if (pl_paths && pl_track_count > 0) {
			device_state_play_list((const char *const *)pl_paths, pl_track_count, idx);
			player_refresh_now_playing();
		}
		show_player_view();
	}
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

static void build_player_view(gui_config_t *cfg) {
	bool tall = cfg->screen_height >= 780;
	int gap = tall ? 12 : 8;

	player_view = lv_obj_create(root);
	lv_obj_set_size(player_view, cfg->screen_width, cfg->screen_height);
	lv_obj_set_pos(player_view, 0, 0);
	lv_obj_set_style_bg_opa(player_view, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(player_view, 0, 0);
	lv_obj_set_style_pad_all(player_view, 14, 0);
	lv_obj_set_style_pad_row(player_view, gap, 0);
	lv_obj_set_scrollable(player_view, false);
	lv_obj_set_flex_flow(player_view, LV_FLEX_FLOW_COLUMN);

	// 1. Top bar: Clock + BT + AWAKE + EXIT
	top_bar = make_card_box(player_view, 16);
	lv_obj_set_size(top_bar, lv_pct(100), 60);
	lv_obj_set_style_pad_hor(top_bar, 10, 0);
	lv_obj_set_style_pad_column(top_bar, 8, 0);
	lv_obj_set_flex_flow(top_bar, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(top_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	attach_top_drag(top_bar);

	clock_lbl = lv_label_create(top_bar);
	lv_obj_set_style_text_font(clock_lbl, &font_ui_24_bold, 0);
	lv_label_set_text(clock_lbl, "00:00");

	bt_lbl = lv_label_create(top_bar);
	lv_obj_set_style_text_font(bt_lbl, &font_ui_16, 0);
	lv_label_set_text(bt_lbl, "BT");

	lv_obj_t *spacer = lv_obj_create(top_bar);
	lv_obj_set_size(spacer, 1, 1);
	lv_obj_set_style_bg_opa(spacer, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(spacer, 0, 0);
	lv_obj_set_flex_grow(spacer, 1);

	awake_btn = make_button(top_bar, 12, awake_cb, NULL);
	lv_obj_set_size(awake_btn, 142, 46);
	lv_obj_set_style_pad_hor(awake_btn, 10, 0);
	lv_obj_set_style_pad_column(awake_btn, 6, 0);
	lv_obj_set_flex_flow(awake_btn, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(awake_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	awake_icon = lv_image_create(awake_btn);
	lv_image_set_src(awake_icon, &icon_sun);
	lv_obj_set_style_image_recolor_opa(awake_icon, LV_OPA_COVER, 0);
	awake_lbl = lv_label_create(awake_btn);
	lv_obj_set_style_text_font(awake_lbl, &font_ui_16, 0);
	lv_label_set_text(awake_lbl, "AWAKE");

	exit_btn = make_button(top_bar, 12, exit_cb, NULL);
	lv_obj_set_size(exit_btn, 92, 46);
	exit_lbl = lv_label_create(exit_btn);
	lv_obj_set_style_text_font(exit_lbl, &font_ui_18, 0);
	lv_label_set_text(exit_lbl, "EXIT");
	lv_obj_center(exit_lbl);

	// 2. Now Playing Info Card
	info_card = make_card_box(player_view, 20);
	lv_obj_set_size(info_card, lv_pct(100), tall ? 156 : 140);
	lv_obj_set_style_pad_all(info_card, 12, 0);
	lv_obj_set_style_pad_row(info_card, 8, 0);
	lv_obj_set_flex_flow(info_card, LV_FLEX_FLOW_COLUMN);

	lv_obj_t *top_row = lv_obj_create(info_card);
	lv_obj_set_width(top_row, lv_pct(100));
	lv_obj_set_flex_grow(top_row, 1);
	lv_obj_set_style_bg_opa(top_row, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(top_row, 0, 0);
	lv_obj_set_style_pad_all(top_row, 0, 0);
	lv_obj_set_style_pad_column(top_row, 12, 0);
	lv_obj_set_scrollable(top_row, false);
	lv_obj_set_flex_flow(top_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(top_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

	int art_sz = tall ? CAR_ART_SIZE : 86;
	art_box = make_card_box(top_row, 14);
	lv_obj_set_size(art_box, art_sz, art_sz);
	lv_obj_set_style_border_width(art_box, 0, 0);
	lv_obj_set_style_clip_corner(art_box, true, 0);

	art_placeholder = lv_image_create(art_box);
	lv_image_set_src(art_placeholder, &icon_music_note);
	lv_obj_set_style_image_recolor_opa(art_placeholder, LV_OPA_COVER, 0);
	lv_obj_center(art_placeholder);

	art_img = lv_image_create(art_box);
	lv_obj_set_size(art_img, art_sz, art_sz);
	lv_image_set_inner_align(art_img, LV_IMAGE_ALIGN_COVER);
	lv_obj_set_hidden(art_img, true);

	lv_obj_t *text_col = lv_obj_create(top_row);
	lv_obj_set_height(text_col, lv_pct(100));
	lv_obj_set_flex_grow(text_col, 1);
	lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(text_col, 0, 0);
	lv_obj_set_style_pad_all(text_col, 0, 0);
	lv_obj_set_style_pad_row(text_col, 4, 0);
	lv_obj_set_scrollable(text_col, false);
	lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

	title_lbl = lv_label_create(text_col);
	lv_obj_set_width(title_lbl, lv_pct(100));
	lv_obj_set_style_text_font(title_lbl, &font_ui_24_bold, 0);
	lv_label_set_long_mode(title_lbl, LV_LABEL_LONG_DOT);
	lv_label_set_text(title_lbl, "Nothing Playing");

	artist_lbl = lv_label_create(text_col);
	lv_obj_set_width(artist_lbl, lv_pct(100));
	lv_obj_set_style_text_font(artist_lbl, &font_ui_18, 0);
	lv_label_set_long_mode(artist_lbl, LV_LABEL_LONG_DOT);
	lv_label_set_text(artist_lbl, "Ready");

	meta_pill = make_card_box(text_col, 8);
	lv_obj_set_size(meta_pill, LV_SIZE_CONTENT, 26);
	lv_obj_set_style_pad_hor(meta_pill, 10, 0);
	meta_lbl = lv_label_create(meta_pill);
	lv_obj_set_style_text_font(meta_lbl, &font_ui_14, 0);
	lv_label_set_text(meta_lbl, "CAR MODE");
	lv_obj_center(meta_lbl);

	lv_obj_t *prog_row = lv_obj_create(info_card);
	lv_obj_set_size(prog_row, lv_pct(100), 22);
	lv_obj_set_style_bg_opa(prog_row, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(prog_row, 0, 0);
	lv_obj_set_style_pad_all(prog_row, 0, 0);
	lv_obj_set_style_pad_column(prog_row, 10, 0);
	lv_obj_set_scrollable(prog_row, false);
	lv_obj_set_flex_flow(prog_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(prog_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

	elapsed_lbl = lv_label_create(prog_row);
	lv_obj_set_style_text_font(elapsed_lbl, &font_ui_16, 0);
	lv_label_set_text(elapsed_lbl, "--:--");

	progress_bar = lv_bar_create(prog_row);
	lv_obj_set_height(progress_bar, 10);
	lv_obj_set_flex_grow(progress_bar, 1);
	lv_bar_set_range(progress_bar, 0, 1000);
	lv_obj_set_style_radius(progress_bar, 5, LV_PART_MAIN);
	lv_obj_set_style_radius(progress_bar, 5, LV_PART_INDICATOR);

	total_lbl = lv_label_create(prog_row);
	lv_obj_set_style_text_font(total_lbl, &font_ui_16, 0);
	lv_label_set_text(total_lbl, "--:--");

	// 3. Hero PLAY / PAUSE button
	play_btn = make_button(player_view, 22, play_pause_cb, NULL);
	lv_obj_set_width(play_btn, lv_pct(100));
	lv_obj_set_flex_grow(play_btn, 1);
	lv_obj_set_style_pad_column(play_btn, 16, 0);
	lv_obj_set_flex_flow(play_btn, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(play_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	play_icon = lv_image_create(play_btn);
	lv_image_set_src(play_icon, &icon_play_large);
	lv_obj_set_style_image_recolor(play_icon, lv_color_white(), 0);
	lv_obj_set_style_image_recolor_opa(play_icon, LV_OPA_COVER, 0);
	play_lbl = lv_label_create(play_btn);
	lv_obj_set_style_text_font(play_lbl, &font_ui_28, 0);
	lv_obj_set_style_text_color(play_lbl, lv_color_white(), 0);
	lv_label_set_text(play_lbl, "PLAY");

	// 4. Huge PREV / NEXT row
	lv_obj_t *skip_row = lv_obj_create(player_view);
	lv_obj_set_width(skip_row, lv_pct(100));
	lv_obj_set_flex_grow(skip_row, 1);
	lv_obj_set_style_bg_opa(skip_row, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(skip_row, 0, 0);
	lv_obj_set_style_pad_all(skip_row, 0, 0);
	lv_obj_set_style_pad_column(skip_row, 12, 0);
	lv_obj_set_scrollable(skip_row, false);
	lv_obj_set_flex_flow(skip_row, LV_FLEX_FLOW_ROW);

	prev_btn = make_button(skip_row, 22, prev_cb, NULL);
	lv_obj_set_height(prev_btn, lv_pct(100));
	lv_obj_set_flex_grow(prev_btn, 1);
	lv_obj_set_style_pad_row(prev_btn, 6, 0);
	lv_obj_set_flex_flow(prev_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(prev_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	prev_icon = lv_image_create(prev_btn);
	lv_image_set_src(prev_icon, &icon_skip_back_large);
	lv_obj_set_style_image_recolor_opa(prev_icon, LV_OPA_COVER, 0);
	prev_lbl = lv_label_create(prev_btn);
	lv_obj_set_style_text_font(prev_lbl, &font_ui_22_bold, 0);
	lv_label_set_text(prev_lbl, "PREV");

	next_btn = make_button(skip_row, 22, next_cb, NULL);
	lv_obj_set_height(next_btn, lv_pct(100));
	lv_obj_set_flex_grow(next_btn, 1);
	lv_obj_set_style_pad_row(next_btn, 6, 0);
	lv_obj_set_flex_flow(next_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(next_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	next_icon = lv_image_create(next_btn);
	lv_image_set_src(next_icon, &icon_skip_forward_large);
	lv_obj_set_style_image_recolor_opa(next_icon, LV_OPA_COVER, 0);
	next_lbl = lv_label_create(next_btn);
	lv_obj_set_style_text_font(next_lbl, &font_ui_22_bold, 0);
	lv_label_set_text(next_lbl, "NEXT");

	// 5. Large Navigation Row: QUEUE / PLAYLISTS
	lv_obj_t *nav_row = lv_obj_create(player_view);
	lv_obj_set_width(nav_row, lv_pct(100));
	lv_obj_set_flex_grow(nav_row, 1);
	lv_obj_set_style_bg_opa(nav_row, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(nav_row, 0, 0);
	lv_obj_set_style_pad_all(nav_row, 0, 0);
	lv_obj_set_style_pad_column(nav_row, 12, 0);
	lv_obj_set_scrollable(nav_row, false);
	lv_obj_set_flex_flow(nav_row, LV_FLEX_FLOW_ROW);

	queue_btn = make_button(nav_row, 20, queue_open_cb, NULL);
	lv_obj_set_height(queue_btn, lv_pct(100));
	lv_obj_set_flex_grow(queue_btn, 1);
	lv_obj_set_style_pad_row(queue_btn, 6, 0);
	lv_obj_set_flex_flow(queue_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(queue_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	queue_icon = lv_image_create(queue_btn);
	lv_image_set_src(queue_icon, &icon_list_queue);
	lv_obj_set_style_image_recolor_opa(queue_icon, LV_OPA_COVER, 0);
	queue_lbl = lv_label_create(queue_btn);
	lv_obj_set_style_text_font(queue_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(queue_lbl, "QUEUE");

	playlists_btn = make_button(nav_row, 20, playlists_open_cb, NULL);
	lv_obj_set_height(playlists_btn, lv_pct(100));
	lv_obj_set_flex_grow(playlists_btn, 1);
	lv_obj_set_style_pad_row(playlists_btn, 6, 0);
	lv_obj_set_flex_flow(playlists_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(playlists_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	playlists_icon = lv_image_create(playlists_btn);
	lv_image_set_src(playlists_icon, &icon_list_music);
	lv_obj_set_style_image_recolor_opa(playlists_icon, LV_OPA_COVER, 0);
	playlists_lbl = lv_label_create(playlists_btn);
	lv_obj_set_style_text_font(playlists_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(playlists_lbl, "PLAYLISTS");

	// 6. Bottom Utility Row: VOL - | VOL + | FAV | MODE
	lv_obj_t *util_row = lv_obj_create(player_view);
	lv_obj_set_width(util_row, lv_pct(100));
	lv_obj_set_flex_grow(util_row, 1);
	lv_obj_set_style_bg_opa(util_row, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(util_row, 0, 0);
	lv_obj_set_style_pad_all(util_row, 0, 0);
	lv_obj_set_style_pad_column(util_row, 10, 0);
	lv_obj_set_scrollable(util_row, false);
	lv_obj_set_flex_flow(util_row, LV_FLEX_FLOW_ROW);

	vol_down_btn = make_button(util_row, 20, vol_down_cb, NULL);
	lv_obj_set_height(vol_down_btn, lv_pct(100));
	lv_obj_set_flex_grow(vol_down_btn, 1);
	lv_obj_set_style_pad_row(vol_down_btn, 4, 0);
	lv_obj_set_flex_flow(vol_down_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(vol_down_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	vol_down_lbl = lv_label_create(vol_down_btn);
	lv_obj_set_style_text_font(vol_down_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(vol_down_lbl, "VOL -");
	vol_down_pct = lv_label_create(vol_down_btn);
	lv_obj_set_style_text_font(vol_down_pct, &font_ui_16, 0);
	lv_label_set_text(vol_down_pct, "0%");

	vol_up_btn = make_button(util_row, 20, vol_up_cb, NULL);
	lv_obj_set_height(vol_up_btn, lv_pct(100));
	lv_obj_set_flex_grow(vol_up_btn, 1);
	lv_obj_set_style_pad_row(vol_up_btn, 4, 0);
	lv_obj_set_flex_flow(vol_up_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(vol_up_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	vol_up_lbl = lv_label_create(vol_up_btn);
	lv_obj_set_style_text_font(vol_up_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(vol_up_lbl, "VOL +");
	vol_up_pct = lv_label_create(vol_up_btn);
	lv_obj_set_style_text_font(vol_up_pct, &font_ui_16, 0);
	lv_label_set_text(vol_up_pct, "0%");

	fav_btn = make_button(util_row, 20, fav_cb, NULL);
	lv_obj_set_height(fav_btn, lv_pct(100));
	lv_obj_set_flex_grow(fav_btn, 1);
	lv_obj_set_style_pad_row(fav_btn, 4, 0);
	lv_obj_set_flex_flow(fav_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(fav_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	fav_icon = lv_image_create(fav_btn);
	lv_image_set_src(fav_icon, &icon_star);
	lv_obj_set_style_image_recolor_opa(fav_icon, LV_OPA_COVER, 0);
	fav_lbl = lv_label_create(fav_btn);
	lv_obj_set_style_text_font(fav_lbl, &font_ui_18, 0);
	lv_label_set_text(fav_lbl, "FAV");

	mode_btn = make_button(util_row, 20, mode_cb, NULL);
	lv_obj_set_height(mode_btn, lv_pct(100));
	lv_obj_set_flex_grow(mode_btn, 1);
	lv_obj_set_style_pad_row(mode_btn, 4, 0);
	lv_obj_set_flex_flow(mode_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(mode_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	mode_lbl = lv_label_create(mode_btn);
	lv_obj_set_style_text_font(mode_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(mode_lbl, "NORM");
	mode_sub_lbl = lv_label_create(mode_btn);
	lv_obj_set_style_text_font(mode_sub_lbl, &font_ui_16, 0);
	lv_label_set_text(mode_sub_lbl, "OFF");
}

static void build_nav_view(gui_config_t *cfg) {
	nav_view = lv_obj_create(root);
	lv_obj_set_size(nav_view, cfg->screen_width, cfg->screen_height);
	lv_obj_set_pos(nav_view, 0, 0);
	lv_obj_set_style_bg_opa(nav_view, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(nav_view, 0, 0);
	lv_obj_set_style_pad_all(nav_view, 14, 0);
	lv_obj_set_style_pad_row(nav_view, 10, 0);
	lv_obj_set_scrollable(nav_view, false);
	lv_obj_set_flex_flow(nav_view, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_hidden(nav_view, true);

	// Top bar: < BACK + Title
	nav_top_bar = make_card_box(nav_view, 16);
	lv_obj_set_size(nav_top_bar, lv_pct(100), 62);
	lv_obj_set_style_pad_hor(nav_top_bar, 10, 0);
	lv_obj_set_style_pad_column(nav_top_bar, 12, 0);
	lv_obj_set_flex_flow(nav_top_bar, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(nav_top_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	attach_top_drag(nav_top_bar);

	nav_back_btn = make_button(nav_top_bar, 12, nav_back_cb, NULL);
	lv_obj_set_size(nav_back_btn, 124, 46);
	nav_back_lbl = lv_label_create(nav_back_btn);
	lv_obj_set_style_text_font(nav_back_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(nav_back_lbl, "< BACK");
	lv_obj_center(nav_back_lbl);

	nav_title_lbl = lv_label_create(nav_top_bar);
	lv_obj_set_flex_grow(nav_title_lbl, 1);
	lv_obj_set_style_text_font(nav_title_lbl, &font_ui_22_bold, 0);
	lv_label_set_long_mode(nav_title_lbl, LV_LABEL_LONG_DOT);
	lv_label_set_text(nav_title_lbl, "QUEUE");

	// Middle list container holding 5 large fixed slots
	lv_obj_t *list_box = lv_obj_create(nav_view);
	lv_obj_set_width(list_box, lv_pct(100));
	lv_obj_set_flex_grow(list_box, 1);
	lv_obj_set_style_bg_opa(list_box, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(list_box, 0, 0);
	lv_obj_set_style_pad_all(list_box, 0, 0);
	lv_obj_set_style_pad_row(list_box, 10, 0);
	lv_obj_set_scrollable(list_box, false);
	lv_obj_set_flex_flow(list_box, LV_FLEX_FLOW_COLUMN);

	nav_empty_lbl = lv_label_create(list_box);
	lv_obj_set_width(nav_empty_lbl, lv_pct(100));
	lv_obj_set_style_text_font(nav_empty_lbl, &font_ui_22_bold, 0);
	lv_obj_set_style_text_align(nav_empty_lbl, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_pad_top(nav_empty_lbl, 60, 0);
	lv_label_set_text(nav_empty_lbl, "Empty");
	lv_obj_set_hidden(nav_empty_lbl, true);

	for (int i = 0; i < CAR_NAV_PAGE_SIZE; i++) {
		nav_row_t *r = &nav_rows[i];
		r->btn = make_button(list_box, 18, nav_row_cb, (void *)(intptr_t)i);
		lv_obj_set_width(r->btn, lv_pct(100));
		lv_obj_set_flex_grow(r->btn, 1);
		lv_obj_set_style_pad_hor(r->btn, 14, 0);
		lv_obj_set_style_pad_column(r->btn, 12, 0);
		lv_obj_set_flex_flow(r->btn, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(r->btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

		r->num_lbl = lv_label_create(r->btn);
		lv_obj_set_width(r->num_lbl, 38);
		lv_obj_set_style_text_font(r->num_lbl, &font_ui_22_bold, 0);
		lv_obj_set_style_text_align(r->num_lbl, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_text(r->num_lbl, "01");

		lv_obj_t *txt = lv_obj_create(r->btn);
		lv_obj_set_height(txt, lv_pct(100));
		lv_obj_set_flex_grow(txt, 1);
		lv_obj_set_style_bg_opa(txt, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(txt, 0, 0);
		lv_obj_set_style_pad_all(txt, 0, 0);
		lv_obj_set_style_pad_row(txt, 2, 0);
		lv_obj_set_scrollable(txt, false);
		lv_obj_set_event_bubble(txt, true);
		lv_obj_set_clickable(txt, false);
		lv_obj_set_flex_flow(txt, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(txt, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

		r->title_lbl = lv_label_create(txt);
		lv_obj_set_width(r->title_lbl, lv_pct(100));
		lv_obj_set_style_text_font(r->title_lbl, &font_ui_22_bold, 0);
		lv_label_set_long_mode(r->title_lbl, LV_LABEL_LONG_DOT);

		r->sub_lbl = lv_label_create(txt);
		lv_obj_set_width(r->sub_lbl, lv_pct(100));
		lv_obj_set_style_text_font(r->sub_lbl, &font_ui_16, 0);
		lv_label_set_long_mode(r->sub_lbl, LV_LABEL_LONG_DOT);

		r->badge = make_card_box(r->btn, 10);
		lv_obj_set_size(r->badge, 56, 34);
		lv_obj_set_style_border_width(r->badge, 0, 0);
		lv_obj_set_clickable(r->badge, false);
		r->badge_lbl = lv_label_create(r->badge);
		lv_obj_set_style_text_font(r->badge_lbl, &font_ui_14, 0);
		lv_label_set_text(r->badge_lbl, "NOW");
		lv_obj_center(r->badge_lbl);
		lv_obj_set_hidden(r->badge, true);
	}

	// Bottom Pager + Transport Bar
	lv_obj_t *bot = lv_obj_create(nav_view);
	lv_obj_set_size(bot, lv_pct(100), 104);
	lv_obj_set_style_bg_opa(bot, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(bot, 0, 0);
	lv_obj_set_style_pad_all(bot, 0, 0);
	lv_obj_set_style_pad_column(bot, 12, 0);
	lv_obj_set_scrollable(bot, false);
	lv_obj_set_flex_flow(bot, LV_FLEX_FLOW_ROW);

	nav_up_btn = make_button(bot, 20, nav_up_cb, NULL);
	lv_obj_set_height(nav_up_btn, lv_pct(100));
	lv_obj_set_flex_grow(nav_up_btn, 1);
	lv_obj_set_style_pad_row(nav_up_btn, 4, 0);
	lv_obj_set_flex_flow(nav_up_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(nav_up_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	nav_up_icon = lv_image_create(nav_up_btn);
	lv_image_set_src(nav_up_icon, &icon_chevron_up);
	lv_obj_set_style_image_recolor_opa(nav_up_icon, LV_OPA_COVER, 0);
	nav_up_lbl = lv_label_create(nav_up_btn);
	lv_obj_set_style_text_font(nav_up_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(nav_up_lbl, "UP");

	nav_play_btn = make_button(bot, 20, play_pause_cb, NULL);
	lv_obj_set_height(nav_play_btn, lv_pct(100));
	lv_obj_set_flex_grow(nav_play_btn, 1);
	nav_play_icon = lv_image_create(nav_play_btn);
	lv_image_set_src(nav_play_icon, &icon_play_large);
	lv_obj_set_style_image_recolor(nav_play_icon, lv_color_white(), 0);
	lv_obj_set_style_image_recolor_opa(nav_play_icon, LV_OPA_COVER, 0);
	lv_obj_center(nav_play_icon);

	nav_down_btn = make_button(bot, 20, nav_down_cb, NULL);
	lv_obj_set_height(nav_down_btn, lv_pct(100));
	lv_obj_set_flex_grow(nav_down_btn, 1);
	lv_obj_set_style_pad_row(nav_down_btn, 4, 0);
	lv_obj_set_flex_flow(nav_down_btn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(nav_down_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	nav_down_icon = lv_image_create(nav_down_btn);
	lv_image_set_src(nav_down_icon, &icon_chevron_down);
	lv_obj_set_style_image_recolor_opa(nav_down_icon, LV_OPA_COVER, 0);
	nav_down_lbl = lv_label_create(nav_down_btn);
	lv_obj_set_style_text_font(nav_down_lbl, &font_ui_20_bold, 0);
	lv_label_set_text(nav_down_lbl, "DOWN");
}

void carmode_init(gui_config_t *cfg) {
	car_cfg = cfg;
	keep_screen_on = config_get_bool(CAR_CFG_SECTION, CAR_CFG_KEEP_AWAKE, true);

	root = lv_obj_create(lv_layer_top());
	lv_obj_set_size(root, cfg->screen_width, cfg->screen_height);
	lv_obj_set_pos(root, 0, 0);
	lv_obj_set_style_radius(root, 0, 0);
	lv_obj_set_style_border_width(root, 0, 0);
	lv_obj_set_style_pad_all(root, 0, 0);
	lv_obj_set_scrollable(root, false);
	lv_obj_set_scrollbar_mode(root, LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_clickable(root, true);
	lv_obj_set_hidden(root, true);

	build_player_view(cfg);
	build_nav_view(cfg);
	carmode_apply_theme();
	theme_register_refresh(carmode_apply_theme);

	poll_timer = lv_timer_create(poll_timer_cb, CAR_POLL_MS, NULL);
	lv_timer_pause(poll_timer);
	power_pause_in_standby(poll_timer);
}

void carmode_open(void) {
	if (!root) {
		return;
	}
	if (quickpanel_is_open()) {
		quickpanel_close();
	}
	car_open = true;
	keep_screen_on = config_get_bool(CAR_CFG_SECTION, CAR_CFG_KEEP_AWAKE, true);
	power_hold_screen_for_car_mode(keep_screen_on);
	topbar_set_hidden(true);

	last_queue_rev = -1;
	last_queue_idx = -1;
	lv_obj_set_hidden(nav_view, true);
	lv_obj_set_hidden(player_view, false);
	lv_obj_set_hidden(root, false);
	lv_obj_move_foreground(root);

	carmode_apply_theme();
	refresh_all();

	if (poll_timer) {
		lv_timer_reset(poll_timer);
		lv_timer_resume(poll_timer);
	}
}

void carmode_close(void) {
	if (!root || !car_open) {
		return;
	}
	car_open = false;
	power_hold_screen_for_car_mode(false);

	if (poll_timer) {
		lv_timer_pause(poll_timer);
	}

	free_playlist_names();
	free_playlist_tracks();
	release_art();

	lv_obj_set_hidden(root, true);
	topbar_set_hidden(player_sheet_is_open() && !player_statusbar_always());
}

bool carmode_is_open(void) { return car_open; }

void carmode_refresh_volume(int percent) {
	if (car_open) {
		refresh_volume_labels(percent);
	}
}

