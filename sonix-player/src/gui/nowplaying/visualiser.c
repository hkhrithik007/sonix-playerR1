#include "visualiser.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl/src/misc/lv_area_private.h"

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/corners.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/sx_mini.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/topbar.h"
#include "src/system/audio/visualiser_audio.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/device/power.h"
#include "src/system/playback/device_state.h"

void display_set_visualiser_presentation(bool enabled);
bool display_set_presentation(bool enabled, bool landscape);

#define FRAME_MS (2 * LV_DEF_REFR_PERIOD)
#define CONTROL_HIT_PADDING 16
#define RIDGE_COUNT 42
#define RIDGE_MAX_PEAKS 4
#define PULSE_EDGE_BLEED 2
#define PULSE_BANDS 16
#define CONTROLS_MS 2500
#define CONTROLS_FADE_MS 250
#define STEPS 32
#define STRANDS 7
#define GLOW_RIBBONS 3
#define GLOW_LEVELS 5
#define SPARK_COUNT 72
#define TUNNEL_RINGS 5
#define TUNNEL_STEPS 32
#define SUBPIXEL_BITS 8
#define SUBPIXEL (1 << SUBPIXEL_BITS)
#define SINE_SIZE 256
#define PULSE_FFT_SIZE SINE_SIZE
#define TWO_PI 6.28318530718f
#define TUNING_STEP 25
#define CASSETTE_TEETH 6
#define CASSETTE_ROTOR_FRAMES (360 / CASSETTE_TEETH)

static lv_obj_t *screen;
static lv_obj_t *image;
static lv_obj_t *close_button;
static lv_obj_t *settings_button;
static lv_obj_t *settings_screen;
static lv_timer_t *timer;
static lv_image_dsc_t picture;
static uint16_t *pixels;
static int width, height;
static uint32_t controls_at;
static uint32_t frame_at;
static float sine_table[SINE_SIZE];
static float reach;
static float phase, drift, twist, hue, beat, burst_angle, bass_floor, previous_low;
static float shape_phase, starting_hue = -1;
static float tunnel_travel;
static float bass, mid, treble;
static float target_bass, target_mid, target_treble, pulse;
static float pulse_target[PULSE_BANDS], pulse_level[PULSE_BANDS];
static unsigned beat_cooldown, silent_frames;
static uint32_t random_state;

typedef struct {
	float position, width, height, skew, phase;
} ridge_peak_t;

typedef struct {
	unsigned count;
	float phase;
	ridge_peak_t peaks[RIDGE_MAX_PEAKS];
} pulse_ridge_t;

static pulse_ridge_t pulse_ridges[RIDGE_COUNT];

typedef struct {
	float distance, angle, speed, glow, age;
} spark_t;

static spark_t sparks[SPARK_COUNT];
static unsigned next_spark;
static float spark_budget;

typedef struct {
	const char *label;
	const char *key;
	bool enabled;
} visualiser_layer_t;

static visualiser_layer_t sharp_layer = {"Sharp ribbons", "sharp_ribbons", true};
static visualiser_layer_t sharp_antialias = {"Anti-alias sharp ribbons", "sharp_antialias", true};
static visualiser_layer_t soft_layer = {"Soft ribbons", "soft_ribbons", true};
static visualiser_layer_t spark_layer = {"Sparks", "sparks", true};
static visualiser_layer_t tunnel_layer = {"Tunnel", "tunnel", true};
static visualiser_layer_t cassette_blur = {"visualiser_cassette_blur", "cassette_blur_cover", true};
static visualiser_layer_t cassette_hide_text = {"visualiser_cassette_hide_text", "cassette_hide_label_text", false};

typedef struct {
	const char *label;
	const char *key;
	int minimum;
	int maximum;
	int percent;
	lv_obj_t *value;
} visualiser_tuning_t;

static visualiser_tuning_t motion_speed = {"Motion speed", "speed", 50, 150, 100, NULL};
static visualiser_tuning_t music_response = {"Music response", "response", 0, 200, 100, NULL};
typedef enum {
	VISUALISER_RIBBONS,
	VISUALISER_PULSE_LINES,
	VISUALISER_CASSETTE,
	VISUALISER_STYLE_COUNT,
} visualiser_style_t;

static visualiser_style_t style;
static lv_obj_t *style_pills[VISUALISER_STYLE_COUNT];
static lv_obj_t *ribbon_options, *motion_options, *cassette_options;
static lv_obj_t *cassette, *cassette_label, *cassette_art, *cassette_paper_shadow;
static lv_obj_t *cassette_text_group, *cassette_title, *cassette_artist, *cassette_title_shadow, *cassette_artist_shadow;
static lv_obj_t *cassette_cutout, *cassette_window, *cassette_reels[2];
static cover_image_t cassette_cover;
static unsigned cassette_art_revision = (unsigned)-1;
static uint32_t cassette_read_at;
static bool cassette_live_playing;
static uint32_t cassette_reel_at;
static bool cassette_spinning;
static uint32_t cassette_phase; // 1/10000 degree
static uint16_t cassette_angle;  // 1/10 degree, as used by LVGL
typedef struct {
	lv_image_dsc_t mask;
	lv_area_t teeth[CASSETTE_TEETH];
} cassette_rotor_frame_t;

static cassette_rotor_frame_t cassette_rotor_frames[CASSETTE_ROTOR_FRAMES];
static uint8_t *cassette_rotor_pixels;
static int cassette_tape_radius[2];
static int cassette_tape_core, cassette_tape_full;
static bool reset_trails;
static bool settings_dirty;

// A table keeps trigonometry out of the inner drawing loop on the R1. Angles
// are measured in turns so a quarter turn also gives cosine.
static float wave(float turns) {
	float index = turns * SINE_SIZE;
	int base = (int)index;
	if (index < base) {
		base--;
	}
	unsigned slot = (unsigned)base & (SINE_SIZE - 1);
	float fraction = index - base;
	return sine_table[slot] + (sine_table[(slot + 1) & (SINE_SIZE - 1)] - sine_table[slot]) * fraction;
}

static float random_unit_from(uint32_t *state) {
	uint32_t sample = *state;
	sample ^= sample << 13;
	sample ^= sample >> 17;
	sample ^= sample << 5;
	*state = sample;
	return (sample >> 8) * (1.0f / 16777216.0f);
}

static float random_unit(void) {
	return random_unit_from(&random_state);
}

static float next_starting_hue(void) {
	float sample = random_unit();
	if (starting_hue < 0) {
		starting_hue = sample;
	} else {
		// Leave a gap around the last opening colour so a new palette is
		// apparent even when the next random sample would be very close.
		starting_hue += .125f + .75f * sample;
		if (starting_hue >= 1) starting_hue -= 1;
	}
	return starting_hue;
}

static float follow(float current, float target, float elapsed, float rise, float fall) {
	float smoothing = elapsed / (elapsed + (target > current ? rise : fall));
	return current + (target - current) * smoothing;
}

// Window and analyse the existing short PCM snapshot, on the UI thread.
// Log-spaced bands keep bass and mids useful instead of leaving most rows
// to the top octave. Only Pulse lines needs the extra analysis.
static void read_pulse_bands(const visualiser_audio_frame_t *frame) {
	static const int edges[PULSE_BANDS + 1] = {
		0, 90, 140, 200, 270, 360, 480, 630, 820, 1070, 1390, 1800, 2310, 2970, 3760, 4750, 6500,
	};
	float re[PULSE_FFT_SIZE], im[PULSE_FFT_SIZE] = {0};
	size_t count = frame->count < PULSE_FFT_SIZE ? frame->count : PULSE_FFT_SIZE;

	// Load the Hann-windowed input in bit-reversed order for the radix-2 FFT.
	for (unsigned i = 0, j = 0; i < PULSE_FFT_SIZE; i++) {
		unsigned angle = i * SINE_SIZE / count;
		float window = .5f - .5f * sine_table[(angle + SINE_SIZE / 4) & (SINE_SIZE - 1)];
		re[j] = i < count ? window * (frame->samples[i] / 32768.0f) : 0;
		unsigned bit = PULSE_FFT_SIZE / 2;
		while (j & bit) {
			j ^= bit;
			bit >>= 1;
		}
		j ^= bit;
	}
	for (unsigned span = 2; span <= PULSE_FFT_SIZE; span *= 2) {
		unsigned half = span / 2;
		for (unsigned offset = 0; offset < half; offset++) {
			unsigned angle = offset * SINE_SIZE / span;
			float c = sine_table[(angle + SINE_SIZE / 4) & (SINE_SIZE - 1)];
			float s = -sine_table[angle];
			for (unsigned i = offset; i < PULSE_FFT_SIZE; i += span) {
				unsigned j = i + half;
				float r = c * re[j] - s * im[j];
				float n = s * re[j] + c * im[j];
				re[j] = re[i] - r;
				im[j] = im[i] - n;
				re[i] += r;
				im[i] += n;
			}
		}
	}

	unsigned bin = 1; // skip DC
	float norm = 16.0f / (count * count); // Hann window and single-sided amplitude
	for (unsigned band = 0; band < PULSE_BANDS; band++) {
		float peak = 0;
		while (bin <= PULSE_FFT_SIZE / 2 && bin * (unsigned)frame->rate < edges[band + 1] * PULSE_FFT_SIZE) {
			float energy = re[bin] * re[bin] + im[bin] * im[bin];
			peak = fmaxf(peak, energy);
			bin++;
		}
		pulse_target[band] = fminf(sqrtf(sqrtf(peak * norm)), 1);
	}
}

static void read_levels(uint32_t now) {
	if (beat_cooldown > 0) {
		beat_cooldown--;
	}

	visualiser_audio_frame_t frame;
	float low = 0, middle = 0, high = 0;
	if (visualiser_audio_take(&frame, now)) {
		silent_frames = 0;
		if (style == VISUALISER_PULSE_LINES) {
			read_pulse_bands(&frame);
		}
		float a = 1.0f - expf(-TWO_PI * 170.0f / frame.rate);
		float b = 1.0f - expf(-TWO_PI * 2100.0f / frame.rate);
		float slow = 0, fast = 0;
		for (size_t i = 0; i < frame.count; i++) {
			float sample = frame.samples[i] / 32768.0f;
			slow += a * (sample - slow);
			fast += b * (sample - fast);
			low += slow * slow;
			middle += (fast - slow) * (fast - slow);
			high += (sample - fast) * (sample - fast);
		}
		low = fminf(sqrtf(low / frame.count) * 5.6f, 1.0f);
		middle = fminf(sqrtf(middle / frame.count) * 5.6f, 1.0f);
		high = fminf(sqrtf(high / frame.count) * 10.0f, 1.0f);
	} else if (silent_frames < 4) {
		// Audio can arrive in 90 ms writes, with a drawing tick in between.
		// Hold the last levels briefly so a gap does not invent a bass hit.
		silent_frames++;
		return;
	} else {
		memset(pulse_target, 0, sizeof(pulse_target));
	}
	target_bass = low;
	target_mid = middle;
	target_treble = high;
	bass_floor += (low - bass_floor) * .075f;

	// React to the leading edge of a bass hit. A held note feeds a ribbon
	// without repeatedly firing a burst.
	float attack = low - previous_low;
	if (!beat_cooldown && low > .095f && attack > .055f && low > bass_floor * 1.18f) {
		beat = fminf(.30f + low * .52f + attack, 1.0f);
		burst_angle = random_unit();
		beat_cooldown = 6;
	}
	previous_low = low;
}

static void advance_motion(float elapsed) {
	// PCM arrives in batches. Ease toward the latest levels on every drawing
	// tick so a new batch doesn't suddenly bend or stretch the whole picture.
	float response = music_response.percent * .01f;
	if (style == VISUALISER_PULSE_LINES) {
		for (unsigned band = 0; band < PULSE_BANDS; band++) {
			float energy = fminf(pulse_target[band] * response, 1);
			pulse_level[band] = follow(pulse_level[band], energy, elapsed, 8, 105 + band * 3);
		}
	}
	bass = follow(bass, fminf(target_bass * response, 1), elapsed, 60, 145);
	mid = follow(mid, fminf(target_mid * response, 1), elapsed, 95, 180);
	treble = follow(treble, fminf(target_treble * response, 1), elapsed, 75, 150);
	pulse = follow(pulse, fminf(beat * response, 1), elapsed, 52, 100);
	beat *= 125.0f / (125.0f + elapsed);

	float step = elapsed / FRAME_MS * (motion_speed.percent * .01f);
	// Keep the overall rotation gentle while bends and forward travel retain
	// their pace and music response.
	phase += (.00075f + .0011f * mid + .00075f * pulse) * step;
	drift += (.0012f + .0011f * bass) * step;
	twist += (.0019f + .0014f * treble) * step;
	shape_phase += (.0032f + .0013f * mid) * step;
	tunnel_travel += (.017f + .009f * bass + .008f * pulse) * step;
	hue += elapsed / 48000.0f;
	if (phase >= 1) phase -= 1;
	if (drift >= 1) drift -= 1;
	if (twist >= 1) twist -= 1;
	if (shape_phase >= 1) shape_phase -= 1;
	if (hue >= 1) hue -= 1;
	if (tunnel_travel >= 1) tunnel_travel -= 1;
}

static unsigned rgb565(unsigned r, unsigned g, unsigned b) {
	return (r << 11) | (g << 5) | b;
}

static float palette_hue(float tone) {
	// Give red, orange, yellow, green, blue, purple and pink equal time.
	// A linear HSV sweep otherwise gives the broad green/cyan region much
	// more time than orange and pink, and green is brighter to the eye.
	static const float hues[] = {0, 30, 60, 120, 240, 275, 325, 360};
	tone -= floorf(tone);
	float position = tone * 7;
	int segment = (int)position;
	return hues[segment] + (hues[segment + 1] - hues[segment]) * (position - segment);
}

static uint16_t filament_color(float tone, float saturation, float level) {
	tone -= floorf(tone);
	lv_color_t rgb = lv_color_hsv_to_rgb((uint16_t)palette_hue(tone), (uint8_t)(saturation * 100),
										 (uint8_t)(level * 100));
	return lv_color_to_u16(rgb);
}

static void blend_pixel(uint16_t *dst, uint16_t ink) {
	unsigned old = *dst;
	unsigned r = (old >> 11) + (ink >> 11);
	unsigned g = ((old >> 5) & 63) + ((ink >> 5) & 63);
	unsigned b = (old & 31) + (ink & 31);
	*dst = (uint16_t)rgb565(r > 31 ? 31 : r, g > 63 ? 63 : g, b > 31 ? 31 : b);
}

static void point(int x, int y, uint16_t ink) {
	if ((unsigned)x < (unsigned)width && (unsigned)y < (unsigned)height) {
		blend_pixel(&pixels[y * width + x], ink);
	}
}

static void line(int x, int y, int end_x, int end_y, uint16_t ink) {
	if ((x < 0 && end_x < 0) || (x >= width && end_x >= width) ||
		(y < 0 && end_y < 0) || (y >= height && end_y >= height)) {
		return;
	}
	int dx = abs(end_x - x), dy = -abs(end_y - y);
	int sx = x < end_x ? 1 : -1;
	int sy = y < end_y ? 1 : -1;
	int error = dx + dy;
	while (x != end_x || y != end_y) {
		point(x, y, ink);
		int twice = 2 * error;
		if (twice >= dy) {
			error += dy;
			x += sx;
		}
		if (twice <= dx) {
			error += dx;
			y += sy;
		}
	}
}

typedef struct {
	int x, y; // framebuffer coordinates with 8 fractional bits
} subpixel_point_t;

static void point_coverage(bool steep, int axis, int across, uint16_t ink, unsigned coverage) {
	unsigned color = rgb565(((ink >> 11) * coverage + SUBPIXEL / 2) >> SUBPIXEL_BITS,
							(((ink >> 5) & 63) * coverage + SUBPIXEL / 2) >> SUBPIXEL_BITS,
							((ink & 31) * coverage + SUBPIXEL / 2) >> SUBPIXEL_BITS);
	if (color) {
		point(steep ? across : axis, steep ? axis : across, (uint16_t)color);
	}
}

// Walk the dominant axis and divide the line's light between its two nearest
// pixels. Fractional endpoints keep adjoining segments from drawing a full
// pixel twice. Everything blends into the existing RGB565 trails.
static void line_aa(subpixel_point_t start, subpixel_point_t end, uint16_t ink) {
	bool steep = abs(end.y - start.y) > abs(end.x - start.x);
	int a = steep ? start.y : start.x, b = steep ? end.y : end.x;
	int u = steep ? start.x : start.y, v = steep ? end.x : end.y;
	int limit = steep ? height : width;
	int across_limit = steep ? width : height;
	if (!ink || a == b || (u <= -SUBPIXEL && v <= -SUBPIXEL) ||
		(u >= across_limit * SUBPIXEL && v >= across_limit * SUBPIXEL)) {
		return;
	}
	if (a > b) {
		int tmp = a;
		a = b;
		b = tmp;
		tmp = u;
		u = v;
		v = tmp;
	}
	int first = (a + SUBPIXEL / 2) >> SUBPIXEL_BITS;
	int last = (b + SUBPIXEL / 2) >> SUBPIXEL_BITS;
	if (last < 0 || first >= limit) {
		return;
	}
	if (first < 0) first = 0;
	if (last >= limit) last = limit - 1;

	int slope = (v - u) * SUBPIXEL / (b - a);
	int minor = u * SUBPIXEL + slope * (first * SUBPIXEL - a);
	for (int i = first; i <= last; i++, minor += slope * SUBPIXEL) {
		int center = i * SUBPIXEL;
		int left = center - SUBPIXEL / 2;
		int right = center + SUBPIXEL / 2;
		if (left < a) left = a;
		if (right > b) right = b;
		unsigned weight = (unsigned)(right - left);
		int sample = (minor + slope * ((right + left) / 2 - center)) >> SUBPIXEL_BITS;
		int cross = sample >> SUBPIXEL_BITS;
		unsigned fraction = (unsigned)sample & (SUBPIXEL - 1);
		unsigned upper = (fraction * weight + SUBPIXEL / 2) >> SUBPIXEL_BITS;
		point_coverage(steep, i, cross, ink, weight - upper);
		point_coverage(steep, i, cross + 1, ink, upper);
	}
}

static void fade_trails(void) {
	for (int i = 0; i < width * height; i++) {
		unsigned p = pixels[i];
		pixels[i] = (uint16_t)rgb565((p >> 11) * 15 >> 4, ((p >> 5) & 63) * 15 >> 4, (p & 31) * 15 >> 4);
	}
}

static subpixel_point_t polar_point(float distance, float angle) {
	float radius = distance * reach * SUBPIXEL;
	return (subpixel_point_t){
		.x = width / 2 * SUBPIXEL + (int)(radius * wave(angle + .25f)),
		.y = height / 2 * SUBPIXEL + (int)(radius * wave(angle)),
	};
}

static void draw_tunnel(void) {
	// Equally spaced cross-sections in depth grow faster as they approach
	// the viewer. Both ends fade so recycling a section never flashes.
	for (int i = TUNNEL_RINGS; i > 0; i--) {
		float depth = i - tunnel_travel;
		// Depth decreases as we move forward. Nearby sections expand beyond
		// the edges, with a shared vanishing point for the distant sections.
		float distance = .68f / (.30f + depth);
		float fade = fminf(1, fminf(depth * 3.4f, (TUNNEL_RINGS - depth) * 1.6f));
		float turn = phase + .04f * wave(twist) - .02f * depth;
		int offset_x = (int)(reach * SUBPIXEL * distance * .105f * wave(drift));
		int offset_y = (int)(reach * SUBPIXEL * distance * .076f * wave(drift + .25f));
		uint16_t ink[3];
		for (int j = 0; j < 3; j++) {
			float level = fade * (.17f + .06f * bass) * (.58f + .21f * j);
			ink[j] = filament_color(hue + .07f + .044f * depth, .64f, level);
		}
		subpixel_point_t previous = {0};
		for (int j = 0; j <= TUNNEL_STEPS; j++) {
			float angle = (float)j / TUNNEL_STEPS;
			float shape = 1 + .17f * wave(2 * angle + twist) + .065f * wave(3 * angle + drift);
			subpixel_point_t p = polar_point(distance * shape, angle + turn);
			p.x += offset_x;
			p.y += offset_y;
			if (j > 0) {
				// Uneven illumination lets pieces of each cross-section
				// surface through the ribbons without dominating them.
				float light = wave(angle + drift + .19f * depth);
				int shade = light > .15f ? 2 : (light < -.5f ? 0 : 1);
				line_aa(previous, p, ink[shade]);
			}
			previous = p;
		}
	}
}

// Stamp a feathered brush directly into the RGB565 trails. This gives the
// broad layer a soft edge without a second framebuffer or a full-screen blur.
static void glow_dab(int x, int y, int radius, const uint16_t ink[GLOW_LEVELS]) {
	if (x + radius < 0 || x - radius >= width || y + radius < 0 || y - radius >= height) {
		return;
	}
	int r2 = radius * radius;
	unsigned scale = GLOW_LEVELS * 1024 / r2;
	int left = x - radius < 0 ? -x : -radius;
	int right = x + radius >= width ? width - 1 - x : radius;
	int top = y - radius < 0 ? -y : -radius;
	int bottom = y + radius >= height ? height - 1 - y : radius;
	for (int dy = top; dy <= bottom; dy++) {
		uint16_t *dst = &pixels[(y + dy) * width + x + left];
		for (int dx = left; dx <= right; dx++, dst++) {
			int d2 = dx * dx + dy * dy;
			if (d2 < r2) {
				uint16_t color = ink[(d2 * scale) >> 10];
				if (color) {
					blend_pixel(dst, color);
				}
			}
		}
	}
}

static void glow_segment(int x, int y, int nx, int ny, int radius, const uint16_t ink[GLOW_LEVELS]) {
	int dx = nx - x, dy = ny - y;
	int length = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
	int stamps = length / (radius * 2 / 3 + 1) + 1;
	for (int i = 0; i < stamps; i++) {
		glow_dab(x + dx * i / stamps, y + dy * i / stamps, radius, ink);
	}
}

static float zigzag(float position, float peak, float rise, float fall) {
	float fraction = position - (int)position;
	return (fraction < peak ? fraction * rise : (1 - fraction) * fall) - 1;
}

static void draw_ribbons(bool soft) {
	// Each layer has independently drifting bends and unevenly spaced lanes.
	// Paths can reverse their curl while the whole field keeps moving outwards.
	float bend[STEPS + 1], flare[STEPS + 1], ripple[STEPS + 1];
	for (int i = 0; i <= STEPS; i++) {
		float t = (float)i / STEPS;
		float curl = (.31f + .48f * wave(drift) + .19f * mid) * t;
		bend[i] = curl + (.16f + .17f * mid) * t * wave(t * 1.23f + twist);
		flare[i] = wave(t * .5f);
		ripple[i] = t * wave(t * 2.45f - twist * 2) * (.011f + treble * .024f);
	}

	int count = soft ? GLOW_RIBBONS : STRANDS;
	for (int strand = 0; strand < count; strand++) {
		float lane = ((float)strand + (soft ? .58f : 0)) / count;
		float base = lane + phase + .16f * wave(lane * 2 + drift);
		float fold = wave(lane * 4 + twist);
		float lean = wave(lane * 3 - drift);
		// Each ribbon eases into a different zigzag. The corners travel
		// outward with the ripple, and the uneven teeth drift in shape.
		float contour = fmaxf(0, wave(shape_phase + .56f * lane + (soft ? .12f : 0)));
		float zigzag_mix = contour * contour;
		float teeth = 2.65f + .75f * lean;
		float tooth_phase = 3 + lane - 2 * twist;
		float peak = .48f + .18f * fold;
		float rise = 2 / peak, fall = 2 / (1 - peak);
		float zigzag_depth = (soft ? .039f : .052f) + .010f * treble;
		float reach_scale = 1.04f + .17f * lean + .10f * pulse;
		float tone = hue + .27f * lane + (soft ? 0 : .07f);
		uint16_t halo[GLOW_LEVELS];
		uint16_t core = 0;
		if (soft) {
			float glow = .45f + .20f * bass + .22f * pulse;
			for (int level = 0; level < GLOW_LEVELS; level++) {
				float opacity = 1 - (float)level / GLOW_LEVELS;
				halo[level] = filament_color(tone, .85f, glow * opacity * opacity * .42f);
			}
		} else {
			core = filament_color(tone, .72f, .30f + .24f * mid + .17f * pulse);
		}

		// Stagger the starts so the crossing paths never draw a fixed centre
		// emblem. Wider strokes open up farther from the centre.
		float start = (soft ? .065f : .013f) + (soft ? .15f : .095f) * (.5f + .5f * fold);
		subpixel_point_t previous = polar_point(start, base);
		for (int i = 1; i <= STEPS; i++) {
			float t = (float)i / STEPS;
			float distance = start + t * (reach_scale - start);
			float detail = ripple[i];
			if (zigzag_mix > 0) {
				float angular = t * zigzag_depth * zigzag(t * teeth + tooth_phase, peak, rise, fall);
				detail += zigzag_mix * (angular - detail);
			}
			float angle = base + bend[i] * (.72f + .52f * lean) +
						  fold * .17f * t * flare[i] + detail;
			subpixel_point_t p = polar_point(distance, angle);
			if (soft) {
				float spread = .5f + .5f * wave(lane * 2 + drift + t * .87f);
				int radius = 2 + (int)(flare[i] * (4 + 9 * spread + 6 * bass + 3 * pulse));
				glow_segment(previous.x >> SUBPIXEL_BITS, previous.y >> SUBPIXEL_BITS,
							 p.x >> SUBPIXEL_BITS, p.y >> SUBPIXEL_BITS, radius, halo);
			} else if (sharp_antialias.enabled) {
				line_aa(previous, p, core);
			} else {
				line(previous.x >> SUBPIXEL_BITS, previous.y >> SUBPIXEL_BITS,
					 p.x >> SUBPIXEL_BITS, p.y >> SUBPIXEL_BITS, core);
			}
			previous = p;
		}
	}
}

static void draw_sparks(float step) {
	spark_budget += (4 * treble + 5 * pulse) * step;
	int count = (int)spark_budget;
	spark_budget -= count;
	for (int i = 0; i < count; i++) {
		float angle = random_unit();
		if (pulse > .16f && (i & 1)) {
			angle = burst_angle + (angle - .5f) * .30f;
		}
		sparks[next_spark] = (spark_t){
			.distance = .022f + random_unit() * .13f,
			.angle = angle,
			.speed = .012f + random_unit() * .023f + .020f * pulse,
			.glow = .46f + random_unit() * .24f + .28f * treble,
		};
		next_spark = (next_spark + 1) % SPARK_COUNT;
	}
	for (unsigned i = 0; i < SPARK_COUNT; i++) {
		spark_t *spark = &sparks[i];
		if (spark->glow < .035f || spark->distance >= 1.13f) {
			continue;
		}
		subpixel_point_t start = polar_point(spark->distance, spark->angle);
		spark->distance += spark->speed * step;
		spark->angle += (.007f + .018f * mid * wave(spark->angle * 2 + phase)) * step;
		spark->age += step;
		subpixel_point_t end = polar_point(spark->distance, spark->angle);
		float intensity = spark->glow * fminf(spark->age * .33f, 1.0f);
		uint16_t ink = filament_color(hue + .18f + .15f * spark->angle, .60f, intensity);
		line(start.x >> SUBPIXEL_BITS, start.y >> SUBPIXEL_BITS,
			 end.x >> SUBPIXEL_BITS, end.y >> SUBPIXEL_BITS, ink);
		spark->glow *= 1.0f / (1.0f + .075f * step);
	}
}

// Each column owns the two half-segments to its neighbours. Fill between
// their midpoints and the sample so steep peaks stay connected. The horizon
// clips the stroke against traces already drawn in front of it.
static void draw_pulse_trace(const int *trace, int *horizon, uint16_t ink) {
	int left = trace[0];
	for (int x = 0; x < width; x++) {
		int sample = trace[x];
		int right = x + 1 < width ? (sample + trace[x + 1]) / 2 : sample;
		int top = LV_MIN(sample, LV_MIN(left, right));
		int bottom = LV_MAX(sample, LV_MAX(left, right));
		left = right;

		int first = top >> SUBPIXEL_BITS;
		int last = (bottom + SUBPIXEL - 1) >> SUBPIXEL_BITS;
		int stop = LV_MIN(last, horizon[x] - 1);
		for (int y = LV_MAX(0, first); y <= stop; y++) {
			unsigned coverage = SUBPIXEL;
			if (y == first) {
				coverage -= (unsigned)top & (SUBPIXEL - 1);
			}
			if (y == last && (bottom & (SUBPIXEL - 1))) {
				coverage = (unsigned)bottom & (SUBPIXEL - 1);
			}
			if (coverage == SUBPIXEL) {
				pixels[y * width + x] = ink;
			} else {
				point_coverage(false, x, y, ink, coverage);
			}
		}
		horizon[x] = LV_MIN(horizon[x], first);
	}
}

static void init_pulse_ridges(void) {
	uint32_t seed = 0x5ea47d23u;
	for (int row = 0; row < RIDGE_COUNT; row++) {
		pulse_ridge_t *ridge = &pulse_ridges[row];
		ridge->phase = random_unit_from(&seed);
		ridge->count = 2 + (unsigned)(random_unit_from(&seed) * (RIDGE_MAX_PEAKS - 1));
		unsigned main_peak = (unsigned)(random_unit_from(&seed) * ridge->count);
		float spacing = 1.64f / ridge->count;
		for (unsigned i = 0; i < ridge->count; i++) {
			ridge_peak_t *peak = &ridge->peaks[i];
			// One peak per section, with room for both close pairs and gaps.
			peak->position = -.82f + (i + .15f + .70f * random_unit_from(&seed)) * spacing;
			peak->width = .20f + .24f * random_unit_from(&seed);
			peak->height = i == main_peak ? .84f + .16f * random_unit_from(&seed)
										  : .31f + .47f * random_unit_from(&seed);
			peak->skew = .72f + .56f * random_unit_from(&seed);
			peak->phase = random_unit_from(&seed);
		}
	}
}

// Bass occupies the bottom of the stack, with narrower contours near the top.
static void draw_pulse_lines(void) {
	memset(pixels, 0, (size_t)width * height * sizeof(*pixels));

	int trace[width];
	int horizon[width];
	for (int x = 0; x < width; x++) {
		horizon[x] = height;
	}
	float inv_width = 1.0f / (width - 1);
	for (int row = RIDGE_COUNT - 1; row >= 0; row--) {
		float lane = (float)row / (RIDGE_COUNT - 1);
		float band_pos = (1 - lane) * (PULSE_BANDS - 1);
		unsigned band = (unsigned)band_pos;
		unsigned next = band < PULSE_BANDS - 1 ? band + 1 : band;
		float energy = pulse_level[band] + (pulse_level[next] - pulse_level[band]) * (band_pos - band);

		const pulse_ridge_t *ridge = &pulse_ridges[row];
		float lane_phase = ridge->phase + (row % 3 + 1) * twist;
		float center = .5f + (.025f + .023f * energy) * wave(lane_phase - 3 * drift);
		float inv_radius = 1 / (1.20f * (.18f + .045f * energy));
		float baseline = height * (.025f + lane * .96f);
		float lift = .80f * fminf(height * (.035f + .126f * energy), baseline * .88f);
		float ripple_rate = 11 + 9 * ridge->phase;
		float detail_rate = 4.6f + 2.6f * (1 - lane) + 3.5f * ridge->phase;
		unsigned value = 18 + (unsigned)(6 * lane + 7 * energy);
		uint16_t ink = (uint16_t)rgb565(value, value * 2, value);

		float position[RIDGE_MAX_PEAKS], left_slope[RIDGE_MAX_PEAKS], right_slope[RIDGE_MAX_PEAKS];
		float amplitude[RIDGE_MAX_PEAKS];
		for (unsigned i = 0; i < ridge->count; i++) {
			const ridge_peak_t *peak = &ridge->peaks[i];
			float sway = wave(peak->phase + 2 * drift - (i % 2 + 1) * shape_phase);
			position[i] = peak->position + (.045f + .07f * energy) * sway;
			float inverse_width = 1 / (peak->width * (.84f + .16f * lane));
			left_slope[i] = inverse_width / peak->skew;
			right_slope[i] = inverse_width * peak->skew;
			amplitude[i] = peak->height * (.91f + .09f * wave(peak->phase + 2 * twist));
		}

		for (int x = 0; x < width; x++) {
			float u = x * inv_width;
			float distance = (u - center) * inv_radius;
			float edge = fminf(1, 20 * fminf(u, 1 - u));
			float y = baseline + edge * (.62f * wave(u * (2.5f + 3 * ridge->phase) + lane_phase) +
										 .36f * wave(u * ripple_rate - 2 * lane_phase) +
										 .15f * wave(u * (ripple_rate * 1.9f + 5) + ridge->phase));
			if (fabsf(distance) < 1) {
				float crest = 0;
				for (unsigned i = 0; i < ridge->count; i++) {
					float offset = distance - position[i];
					float slope = offset < 0 ? left_slope[i] : right_slope[i];
					float span = offset * slope;
					float shape = fmaxf(0, 1 - span * span);
					// Rounded tops and a smooth join where neighbouring peaks overlap.
					crest += (1 - crest) * amplitude[i] * shape * shape;
				}
				float shoulder = 1 - distance * distance;
				float taper = fminf(1, shoulder * 3);
				float fold = wave(distance * (1.25f + 1.2f * ridge->phase) + lane_phase);
				float ripple = wave(distance * detail_rate - lane_phase + shape_phase);
				float body = .16f + .08f * fold + .026f * ripple;
				y -= lift * (body * shoulder * shoulder + .83f * taper * crest);
			}
			trace[x] = (int)(y * SUBPIXEL);
		}
		draw_pulse_trace(trace, horizon, ink);
	}
}

static lv_obj_t *cassette_box(lv_obj_t *parent, int x, int y, int w, int h, int radius,
							 uint32_t fill, uint32_t edge) {
	lv_obj_t *box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_set_pos(box, x, y);
	lv_obj_set_size(box, w, h);
	lv_obj_set_style_radius(box, radius, 0);
	lv_obj_set_style_bg_color(box, lv_color_hex(fill), 0);
	lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(box, lv_color_hex(edge), 0);
	lv_obj_set_style_border_width(box, 1, 0);
	lv_obj_set_scrollable(box, false);
	lv_obj_set_clickable(box, false);
	return box;
}

static void cassette_disc(lv_layer_t *layer, int x, int y, int radius, uint32_t color) {
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.bg_color = lv_color_hex(color);
	d.radius = LV_RADIUS_CIRCLE;
	lv_area_t area = {x - radius, y - radius, x + radius, y + radius};
	lv_draw_rect(layer, &d, &area);
}

static void cassette_draw_rotor(lv_layer_t *layer, const lv_obj_t *obj, int x, int y) {
	if (!cassette_rotor_pixels) {
		return;
	}
	int angle = (cassette_angle + (obj == cassette_reels[1] ? 256 : 0) + 5) / 10 % 360;
	const cassette_rotor_frame_t *frame = &cassette_rotor_frames[angle % CASSETTE_ROTOR_FRAMES];
	int radius = frame->mask.header.w / 2;
	lv_area_t hub = {x - radius, y - radius, x + radius, y + radius};
	lv_draw_image_dsc_t draw;
	lv_draw_image_dsc_init(&draw);
	draw.src = &frame->mask;
	draw.recolor = lv_color_hex(0xded1b5);
	lv_draw_image(layer, &draw, &hub);

	// The marked tooth follows the full revolution while the common masks
	// repeat every sixty degrees.
	lv_area_t mark = frame->teeth[angle / CASSETTE_ROTOR_FRAMES];
	lv_area_move(&mark, x, y);
	lv_area_t clip = layer->_clip_area;
	if (lv_area_intersect(&layer->_clip_area, &clip, &mark)) {
		draw.recolor = lv_color_hex(0xa0977b);
		lv_draw_image(layer, &draw, &hub);
	}
	layer->_clip_area = clip;
}

static void cassette_reel_draw(lv_event_t *e) {
	lv_obj_t *obj = lv_event_get_target(e);
	lv_area_t a;
	lv_obj_get_coords(obj, &a);
	lv_layer_t *layer = lv_event_get_layer(e);
	int r = (lv_area_get_width(&a) - 1) / 2;
	int x = a.x1 + r, y = a.y1 + r;
	cassette_disc(layer, x, y, r, 0x46505a);
	cassette_disc(layer, x, y, r - 2, 0x07090d);
	cassette_disc(layer, x, y, r - 5, 0x70674f);
	cassette_disc(layer, x, y, r - 8, 0xcfc4a3);
	cassette_disc(layer, x, y, r - 15, 0x191d24);
	cassette_disc(layer, x, y, r - 20, 0x252931);
	cassette_draw_rotor(layer, obj, x, y);
}

// The six teeth repeat every sixty degrees. Supersample each pose once so a
// refresh only has to blend two fixed-size masks and their small accent clips.
static void cassette_make_rotor(int reel_radius) {
	if (cassette_rotor_pixels) {
		return;
	}
	int radius = reel_radius - 10;
	int size = 2 * radius + 1;
	int stride = (size + 3) & ~3;
	size_t plane = (size_t)stride * size;
	cassette_rotor_pixels = calloc(CASSETTE_ROTOR_FRAMES, plane);
	if (!cassette_rotor_pixels) {
		return;
	}
	float half_width = LV_MAX(5, reel_radius / 5) * .5f;
	float inner = reel_radius - 22;
	float outer = reel_radius - 12;
	float middle = (outer + inner) * .5f;
	for (int phase = 0; phase < CASSETTE_ROTOR_FRAMES; phase++) {
		cassette_rotor_frame_t *frame = &cassette_rotor_frames[phase];
		uint8_t *pixels = cassette_rotor_pixels + (size_t)phase * plane;
		frame->mask = (lv_image_dsc_t){
			.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8,
					   .w = size, .h = size, .stride = stride},
			.data_size = (uint32_t)plane,
			.data = pixels,
		};
		for (int tooth = 0; tooth < CASSETTE_TEETH; tooth++) {
			float angle = (phase + tooth * CASSETTE_ROTOR_FRAMES) * (TWO_PI / 360);
			float dx = cosf(angle), dy = sinf(angle);
			float cx = middle * dx, cy = middle * dy;
			float hx = fabsf(dx) * (outer - inner) * .5f + fabsf(dy) * half_width + 1;
			float hy = fabsf(dy) * (outer - inner) * .5f + fabsf(dx) * half_width + 1;
			lv_area_t bounds = {
				LV_MAX(-radius, (int)floorf(cx - hx)), LV_MAX(-radius, (int)floorf(cy - hy)),
				LV_MIN(radius, (int)ceilf(cx + hx)), LV_MIN(radius, (int)ceilf(cy + hy)),
			};
			frame->teeth[tooth] = bounds;
			for (int y = bounds.y1; y <= bounds.y2; y++) {
				for (int x = bounds.x1; x <= bounds.x2; x++) {
					int coverage = 0;
					for (int sy = 0; sy < 2; sy++) {
						for (int sx = 0; sx < 2; sx++) {
							float px = x + (sx ? .25f : -.25f);
							float py = y + (sy ? .25f : -.25f);
							float radial = px * dx + py * dy;
							float across = px * dy - py * dx;
							coverage += radial >= inner && radial <= outer && fabsf(across) < half_width;
						}
					}
					pixels[(size_t)(y + radius) * stride + x + radius] = coverage * 255 / 4;
				}
			}
		}
	}
}

static void cassette_pack(lv_layer_t *layer, int x, int y, int radius, int nearest) {
	static const uint32_t tape[] = {0x593e32, 0x392922, 0x4e362b, 0x3a2b24, 0x452f27};
	if (radius >= nearest) {
		// Only the parts of these concentric layers inside the glass are drawn.
		for (int band = radius; band >= nearest; band -= 3) {
			cassette_disc(layer, x, y, band, tape[(radius - band) / 3 % 5]);
		}
	}
}

static void cassette_tape_draw(lv_event_t *e) {
	lv_obj_t *obj = lv_event_get_target(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	lv_area_t glass;
	lv_obj_get_coords(obj, &glass);
	lv_area_increase(&glass, -3, -3);
	lv_area_t original = layer->_clip_area;
	if (!lv_area_intersect(&layer->_clip_area, &original, &glass)) {
		layer->_clip_area = original;
		return;
	}

	for (int side = 0; side < 2; side++) {
		lv_area_t reel;
		lv_obj_get_coords(cassette_reels[side], &reel);
		int x = (reel.x1 + reel.x2) / 2, y = (reel.y1 + reel.y2) / 2;
		int nearest = side ? x - glass.x2 : glass.x1 - x;
		cassette_pack(layer, x, y, cassette_tape_radius[side], nearest);
	}
	layer->_clip_area = original;
}

static void cassette_line(lv_layer_t *layer, lv_point_precise_t a, lv_point_precise_t b,
						  int width, uint32_t color, lv_opa_t opa) {
	lv_draw_line_dsc_t d;
	lv_draw_line_dsc_init(&d);
	d.p1 = a;
	d.p2 = b;
	d.width = width;
	d.color = lv_color_hex(color);
	d.opa = opa;
	lv_draw_line(layer, &d);
}

static void cassette_rim(lv_obj_t *parent, int x, int y, int w, int h, int radius,
						 uint32_t color, lv_opa_t opa) {
	lv_obj_t *rim = cassette_box(parent, x, y, w, h, radius, 0, color);
	lv_obj_set_style_bg_opa(rim, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_opa(rim, opa, 0);
}

static void cassette_shell_draw(lv_event_t *e) {
	lv_obj_t *obj = lv_event_get_target(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	lv_area_t shell;
	lv_obj_get_coords(obj, &shell);

	// The clear outer case exposes the tape packs where the sticker ends.
	for (int side = 0; side < 2; side++) {
		lv_area_t reel;
		lv_obj_get_coords(cassette_reels[side], &reel);
		int x = (reel.x1 + reel.x2) / 2, y = (reel.y1 + reel.y2) / 2;
		int r = cassette_tape_radius[side];
		if (r > 4) {
			cassette_disc(layer, x, y, r + 2, 0x5b605b);
			cassette_disc(layer, x, y, r, 0x302721);
			cassette_disc(layer, x, y, r - 2, 0x211e1c);
			cassette_disc(layer, x, y, r - 9, 0x2a2521);
			cassette_disc(layer, x, y, r - 13, 0x211f1e);
		}
	}

	int w = lv_area_get_width(&shell), h = lv_area_get_height(&shell);
	int y = shell.y1 + h * 78 / 100;
	cassette_line(layer, (lv_point_precise_t){shell.x1 + w / 14, y},
				  (lv_point_precise_t){shell.x2 - w / 14, y}, 2, 0xaeb9b3, LV_OPA_30);
	y += 5;
	cassette_line(layer, (lv_point_precise_t){shell.x1 + w / 14, y},
				  (lv_point_precise_t){shell.x2 - w / 14, y}, 1, 0xaeb9b3, LV_OPA_20);
}

static void cassette_base_draw(lv_event_t *e) {
	lv_area_t area;
	lv_obj_get_coords(lv_event_get_target(e), &area);
	lv_layer_t *layer = lv_event_get_layer(e);
	int slant = lv_area_get_height(&area) * 36 / 100;
	lv_point_precise_t top_l = {area.x1 + slant, area.y1 + 1};
	lv_point_precise_t top_r = {area.x2 - slant, area.y1 + 1};
	lv_point_precise_t bottom_l = {area.x1 + 1, area.y2 - 1};
	lv_point_precise_t bottom_r = {area.x2 - 1, area.y2 - 1};
	// Draw each band once so the clear plastic has even opacity across
	// the face. The molded outline follows the exact angle of the sides.
	lv_draw_rect_dsc_t fill;
	lv_draw_rect_dsc_init(&fill);
	fill.bg_color = lv_color_hex(0x353c3b);
	fill.bg_opa = LV_OPA_60;
	for (int y = area.y1 + 1; y < area.y2; y += 3) {
		int inset = slant * (area.y2 - 1 - y) / (area.y2 - area.y1 - 2);
		lv_area_t band = {area.x1 + 1 + inset, y, area.x2 - 1 - inset, LV_MIN(y + 2, area.y2 - 1)};
		lv_draw_rect(layer, &fill, &band);
	}
	cassette_line(layer, top_l, top_r, 2, 0xb0b8af, LV_OPA_60);
	cassette_line(layer, top_l, bottom_l, 2, 0x99a6a0, LV_OPA_60);
	cassette_line(layer, top_r, bottom_r, 2, 0x99a6a0, LV_OPA_50);
	cassette_line(layer, bottom_l, bottom_r, 2, 0x586461, LV_OPA_70);
}

#define CASSETTE_LABEL_INSET 26

static lv_obj_t *cassette_text(lv_obj_t *label, const lv_font_t *font, uint32_t color) {
	lv_obj_t *text = lv_label_create(label);
	lv_obj_set_width(text, lv_pct(100));
	lv_obj_set_style_pad_hor(text, CASSETTE_LABEL_INSET, 0);
	lv_obj_set_style_text_font(text, font, 0);
	lv_obj_set_style_text_color(text, lv_color_hex(color), 0);
	lv_label_set_long_mode(text, LV_LABEL_LONG_DOT);
	lv_label_set_text(text, "");
	return text;
}

static void cassette_label_layout(const char *title, const char *artist) {
	lv_obj_update_layout(cassette_label);
	int available = lv_obj_get_y(cassette_cutout);
	int label_w = lv_obj_get_width(cassette_art);
	const lv_font_t *title_face = lv_obj_get_style_text_font(cassette_title, 0);
	const lv_font_t *artist_face = lv_obj_get_style_text_font(cassette_artist, 0);
	int title_line = lv_font_get_line_height(title_face);
	int artist_line = artist[0] ? lv_font_get_line_height(artist_face) : 0;
	int gap = artist_line ? 5 : 0;
	lv_point_t natural;
	lv_text_get_size(&natural, title, title_face, 0, 0,
					 LV_MAX(1, label_w - 2 * CASSETTE_LABEL_INSET), LV_TEXT_FLAG_NONE);
	int title_h = title_line;
	if (natural.y > title_line && available >= 2 * title_line + artist_line + gap + 10) {
		title_h += title_line;
	}
	int top = (available - title_h - artist_line - gap) / 2;
	lv_obj_set_y(cassette_title, top + 7);
	lv_obj_set_y(cassette_title_shadow, top + 9);
	lv_obj_set_height(cassette_title, title_h);
	lv_obj_set_height(cassette_title_shadow, title_h);
	int artist_top = top + title_h + gap;
	lv_obj_set_y(cassette_artist, artist_top);
	lv_obj_set_y(cassette_artist_shadow, artist_top + 2);
	lv_obj_set_height(cassette_artist, artist_line);
	lv_obj_set_height(cassette_artist_shadow, artist_line);
}

static void cassette_screw_draw(lv_event_t *e) {
	lv_area_t head;
	lv_obj_get_coords(lv_event_get_target(e), &head);
	lv_layer_t *layer = lv_event_get_layer(e);
	int d = lv_area_get_width(&head);
	int arm = (d / 2) & ~1;
	int thickness = d >= 20 ? 4 : 2;
	int start = (d - arm) / 2, middle = (d - thickness) / 2;

	lv_area_t horizontal = {head.x1 + start, head.y1 + middle,
							head.x2 - start, head.y2 - middle};
	lv_area_t vertical = {head.x1 + middle, head.y1 + start,
						  head.x2 - middle, head.y2 - start};
	lv_draw_rect_dsc_t slot;
	lv_draw_rect_dsc_init(&slot);
	slot.bg_color = lv_color_hex(0x25292a);
	lv_draw_rect(layer, &slot, &horizontal);
	lv_draw_rect(layer, &slot, &vertical);
}

static void cassette_screw(lv_obj_t *parent, int x, int y, int d) {
	lv_obj_t *screw = cassette_box(parent, x, y, d, d, LV_RADIUS_CIRCLE, 0xa59a83, 0x333b3d);
	lv_obj_set_style_bg_grad_color(screw, lv_color_hex(0x65645c), 0);
	lv_obj_set_style_bg_grad_dir(screw, LV_GRAD_DIR_VER, 0);
	lv_obj_add_event_cb(screw, cassette_screw_draw, LV_EVENT_DRAW_MAIN_END, NULL);
}

static lv_obj_t *cassette_sticker_image(lv_obj_t *parent, int w, int h) {
	lv_obj_t *art = lv_image_create(parent);
	lv_obj_set_size(art, w, h);
	lv_image_set_inner_align(art, LV_IMAGE_ALIGN_STRETCH);
	lv_obj_set_clickable(art, false);
	return art;
}

static void cassette_shell_gradient(lv_obj_t *shell, int height) {
	// A wider tile keeps the same 4px dither and reduces the number of
	// image regions LVGL visits when repainting a reel or tape pack.
	enum { TILE_WIDTH = 64 };
	static lv_image_dsc_t gradient;
	uint16_t *tile = malloc((size_t)TILE_WIDTH * height * sizeof(*tile));
	if (!tile) {
		lv_obj_set_style_bg_grad_color(shell, lv_color_hex(0x111618), 0);
		lv_obj_set_style_bg_grad_dir(shell, LV_GRAD_DIR_VER, 0);
		return;
	}
	static const int8_t dither[4][4] = {
		{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2},
	};
	for (int y = 0; y < height; y++) {
		int r = 50 - 33 * y / (height - 1);
		int g = 59 - 37 * y / (height - 1);
		int b = 59 - 35 * y / (height - 1);
		for (int x = 0; x < TILE_WIDTH; x++) {
			int noise = dither[y & 3][x & 3];
			tile[y * TILE_WIDTH + x] = (uint16_t)rgb565((r + noise) >> 3, (g + noise / 2) >> 2,
													 (b + noise) >> 3);
		}
	}
	gradient = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
				   .w = TILE_WIDTH, .h = height, .stride = TILE_WIDTH * 2},
		.data_size = (uint32_t)(TILE_WIDTH * height * sizeof(*tile)),
		.data = (const uint8_t *)tile,
	};
	lv_obj_set_style_bg_image_src(shell, &gradient, 0);
	lv_obj_set_style_bg_image_tiled(shell, true, 0);
}

static void cassette_build(gui_config_t *cfg) {
	int w = cfg->screen_height, h = cfg->screen_width;
	cassette = cassette_box(screen, 1, 1, w - 2, h - 2, h / 26, 0x323b3b, 0x9baba7);
	cassette_shell_gradient(cassette, h - 2);
	lv_obj_set_style_border_width(cassette, 2, 0);
	lv_obj_add_event_cb(cassette, cassette_shell_draw, LV_EVENT_DRAW_MAIN_END, NULL);
	cassette_rim(cassette, 3, 3, w - 12, h - 12, h / 29, 0xd3ded6, LV_OPA_70);
	cassette_rim(cassette, 8, 8, w - 22, h - 22, h / 34, 0x82a199, LV_OPA_40);
	cassette_rim(cassette, 14, 12, w - 34, h - 30, h / 41, 0x839590, LV_OPA_30);

	int label_x = w * 7 / 100, label_y = h * 9 / 100;
	int label_w = w - 2 * label_x, label_h = h * 61 / 100;
	cassette_label = cassette_box(cassette, label_x - 3, label_y - 3, label_w + 2, label_h + 4, 0, 0, 0);
	lv_obj_set_style_bg_opa(cassette_label, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(cassette_label, 0, 0);
	cassette_paper_shadow = cassette_sticker_image(cassette_label, label_w, label_h);
	lv_obj_set_pos(cassette_paper_shadow, 1, 3);
	lv_obj_set_style_image_recolor(cassette_paper_shadow, lv_color_black(), 0);
	lv_obj_set_style_image_recolor_opa(cassette_paper_shadow, LV_OPA_COVER, 0);
	lv_obj_set_style_image_opa(cassette_paper_shadow, LV_OPA_50, 0);
	cassette_art = cassette_sticker_image(cassette_label, label_w, label_h);

	cassette_text_group = cassette_box(cassette_label, 0, 0, label_w, label_h, 0, 0, 0);
	lv_obj_set_style_bg_opa(cassette_text_group, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(cassette_text_group, 0, 0);
	const lv_font_t *title_face = fonts_cassette_label(true);
	const lv_font_t *artist_face = fonts_cassette_label(false);
	cassette_title_shadow = cassette_text(cassette_text_group, title_face, 0x080706);
	cassette_artist_shadow = cassette_text(cassette_text_group, artist_face, 0x080706);
	lv_obj_set_x(cassette_title_shadow, 2);
	lv_obj_set_x(cassette_artist_shadow, 2);
	lv_obj_set_style_text_opa(cassette_title_shadow, LV_OPA_60, 0);
	lv_obj_set_style_text_opa(cassette_artist_shadow, LV_OPA_60, 0);
	cassette_title = cassette_text(cassette_text_group, title_face, 0xfff1d2);
	cassette_artist = cassette_text(cassette_text_group, artist_face, 0xe5d3b5);

	int cut_w = w * 58 / 100, cut_h = h * 28 / 100, cut_y = h * 22 / 100;
	cassette_cutout = cassette_box(cassette_label, (label_w - cut_w) / 2 - 1, cut_y,
								   cut_w, cut_h, cut_h / 2, 0x1b2020, 0x838d84);
	lv_obj_set_style_border_width(cassette_cutout, 2, 0);
	lv_obj_set_style_bg_grad_color(cassette_cutout, lv_color_hex(0x121517), 0);
	lv_obj_set_style_bg_grad_dir(cassette_cutout, LV_GRAD_DIR_VER, 0);
	int reel_d = cut_h * 77 / 100;
	int glass_w = w * 22 / 100, glass_h = cut_h * 68 / 100;
	cassette_window = cassette_box(cassette_cutout, (cut_w - glass_w) / 2 - 2, (cut_h - glass_h) / 2 - 2,
								   glass_w, glass_h, 5, 0x0d1015, 0x7f8084);
	lv_obj_set_style_border_width(cassette_window, 2, 0);
	lv_obj_add_event_cb(cassette_window, cassette_tape_draw, LV_EVENT_DRAW_MAIN_END, NULL);

	int reel_margin = (cut_h - reel_d) / 2;
	cassette_tape_core = reel_d / 2;
	cassette_tape_full = (cut_w - glass_w - reel_d) / 2 - reel_margin + glass_w * 72 / 100;
	for (int side = 0; side < 2; side++) {
		int x = side ? cut_w - reel_margin - reel_d - 4 : reel_margin;
		cassette_reels[side] = cassette_box(cassette_cutout, x, reel_margin - 2, reel_d, reel_d,
										  LV_RADIUS_CIRCLE, 0x080a0c, 0x353a42);
		lv_obj_add_event_cb(cassette_reels[side], cassette_reel_draw, LV_EVENT_DRAW_MAIN_END, NULL);
	}

	int base_w = w * 69 / 100, base_h = h * 23 / 100;
	lv_obj_t *base = cassette_box(cassette, (w - base_w) / 2 - 3, h - base_h - 13, base_w, base_h, 0, 0, 0);
	lv_obj_set_style_bg_opa(base, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(base, 0, 0);
	lv_obj_add_event_cb(base, cassette_base_draw, LV_EVENT_DRAW_MAIN_END, NULL);
	cassette_screw(base, base_w / 2 - 10, base_h / 9, 18);
	for (int side = 0; side < 2; side++) {
		int x = side ? w - 45 : 18;
		cassette_rim(cassette, x - 4, 12, 30, 30, 15, 0xd5dacf, LV_OPA_50);
		cassette_rim(cassette, x - 4, h - 49, 30, 30, 15, 0xd5dacf, LV_OPA_50);
		cassette_screw(cassette, x, 16, 22);
		cassette_screw(cassette, x, h - 45, 22);
		int hole_x = side ? base_w * 84 / 100 : base_w * 16 / 100 - 12;
		cassette_box(base, hole_x, base_h * 57 / 100, 25, 24, 12, 0x070809, 0x3a3d44);
	}
}

static void cassette_release_art(void) {
	lv_image_set_src(cassette_art, NULL);
	lv_image_set_src(cassette_paper_shadow, NULL);
	cover_free(&cassette_cover);
	cassette_art_revision = (unsigned)-1;
}

static lv_area_t cassette_reel_area(int side, int radius) {
	lv_area_t reel;
	lv_obj_get_coords(cassette_reels[side], &reel);
	int x = (reel.x1 + reel.x2) / 2;
	int y = (reel.y1 + reel.y2) / 2;
	return (lv_area_t){x - radius, y - radius, x + radius, y + radius};
}

static void cassette_wind(float progress) {
	int core_area = cassette_tape_core * cassette_tape_core;
	int tape_area = cassette_tape_full * cassette_tape_full - core_area;
	// Wound area is proportional to length. Both packs share a fixed length.
	int radius[] = {
		(int)sqrtf(core_area + (1.0f - progress) * tape_area),
		(int)sqrtf(core_area + progress * tape_area),
	};
	for (int side = 0; side < 2; side++) {
		int previous = cassette_tape_radius[side];
		if (radius[side] != previous) {
			cassette_tape_radius[side] = radius[side];
			lv_area_t pack = cassette_reel_area(side, LV_MAX(radius[side], previous) + 3);
			lv_obj_invalidate_area(cassette, &pack);
		}
	}
}

static bool cassette_playing(void) {
	return cassette_live_playing || audio_get_status() == AUDIO_STATUS_PLAYING;
}

static void cassette_refresh_cb(lv_event_t *e) {
	if (style != VISUALISER_CASSETTE || lv_screen_active() != screen || lv_obj_is_hidden(cassette)) {
		return;
	}
	if (!cassette_playing() || !cassette_rotor_pixels) {
		cassette_spinning = false;
		return;
	}

	// Advance on the display's clock so a separate animation timer can't
	// miss a refresh or deliver two angles for the same frame.
	uint32_t now = visualiser_audio_now_ms();
	uint32_t elapsed = now - cassette_reel_at;
	cassette_reel_at = now;
	if (cassette_spinning && elapsed < 250) {
		cassette_phase = (cassette_phase + elapsed * 2592) % 3600000;
		uint16_t angle = ((cassette_phase + 500) / 1000) % 3600;
		if (angle != cassette_angle) {
			cassette_angle = angle;
			for (int side = 0; side < 2; side++) {
				lv_area_t hub = cassette_reel_area(side, cassette_rotor_frames[0].mask.header.w / 2);
				lv_obj_invalidate_area(cassette_reels[side], &hub);
			}
		}
	}
	cassette_spinning = true;
	// LVGL pauses its refresh timer on entry. Keep it running even on the
	// first refresh after playback resumes, when the angle has yet to change.
	lv_display_t *display = lv_event_get_current_target(e);
	lv_timer_resume(lv_display_get_refr_timer(display));
}

static void cassette_update(uint32_t now) {
	if (now - cassette_read_at >= 125) {
		cassette_read_at = now;
		device_state_t state;
		device_state_get_playback(&state);
		cassette_live_playing = state.live && state.status == AUDIO_STATUS_PLAYING;
		const char *file = strrchr(state.current_file, '/');
		const char *title = state.metadata.title[0] ? state.metadata.title : file ? file + 1 : state.current_file;
		const char *artist = metadata_shown_artist(&state.metadata);
		if (strcmp(lv_label_get_text(cassette_title), title) || strcmp(lv_label_get_text(cassette_artist), artist)) {
			cassette_label_layout(title, artist);
			lv_label_set_text(cassette_title, title);
			lv_label_set_text(cassette_artist, artist);
			lv_label_set_text(cassette_title_shadow, title);
			lv_label_set_text(cassette_artist_shadow, artist);
		}
		float progress = state.progress_total_secs > 0 ? state.progress_current_secs / state.progress_total_secs : 0;
		cassette_wind(LV_CLAMP(0.0f, progress, 1.0f));

		unsigned revision = player_cover_revision();
		if (cassette_art_revision != revision) {
			cassette_release_art();
			cassette_art_revision = revision;
			lv_obj_update_layout(cassette_label);
			int w = lv_obj_get_width(cassette_art), h = lv_obj_get_height(cassette_art);
			if (player_cassette_label(w / 2, h / 2, cassette_blur.enabled, &cassette_cover)) {
				lv_image_set_src(cassette_art, &cassette_cover.dsc);
				lv_image_set_src(cassette_paper_shadow, &cassette_cover.dsc);
			}
		}
	}
	if (!cassette_spinning && cassette_playing() && cassette_rotor_pixels) {
		lv_timer_resume(lv_display_get_refr_timer(lv_obj_get_display(screen)));
	}
}

static void set_controls_opacity(lv_opa_t opacity) {
	lv_obj_set_style_opa(close_button, opacity, 0);
	lv_obj_set_style_opa(settings_button, opacity, 0);
	lv_obj_set_hidden(close_button, opacity == LV_OPA_TRANSP);
	lv_obj_set_hidden(settings_button, opacity == LV_OPA_TRANSP);
}

static void reveal_controls(void) {
	controls_at = lv_tick_get();
	set_controls_opacity(LV_OPA_COVER);
}

static void reveal_cb(lv_event_t *e) {
	(void)e;
	reveal_controls();
}

static void close_cb(lv_event_t *e) {
	(void)e;
	back_btn_cb(NULL);
}

static void release_picture(void) {
	lv_image_set_src(image, NULL);
	free(pixels);
	pixels = NULL;
}

static void settings_unloaded(lv_event_t *e) {
	(void)e;
	if (settings_dirty && config_save()) {
		settings_dirty = false;
	}
	if (lv_screen_active() != screen) {
		release_picture();
		cassette_release_art();
	}
}

static void settings_cb(lv_event_t *e) {
	(void)e;
	switch_screen(settings_screen);
}

static void layer_changed(lv_event_t *e) {
	visualiser_layer_t *layer = lv_event_get_user_data(e);
	layer->enabled = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	if (layer == &spark_layer && !layer->enabled) {
		memset(sparks, 0, sizeof(sparks));
		spark_budget = 0;
	} else if (layer == &cassette_blur) {
		cassette_art_revision = (unsigned)-1;
	} else if (layer == &cassette_hide_text) {
		lv_obj_set_hidden(cassette_text_group, layer->enabled);
	}
	config_set_bool("visualiser", layer->key, layer->enabled);
	settings_dirty = true;
}

static void tuning_changed(lv_event_t *e) {
	visualiser_tuning_t *tuning = lv_event_get_user_data(e);
	tuning->percent = tuning->minimum + lv_slider_get_value(lv_event_get_target(e)) * TUNING_STEP;
	lv_label_set_text_fmt(tuning->value, "%d%%", tuning->percent);
	config_set_int("visualiser", tuning->key, tuning->percent);
	settings_dirty = true;
}

static void add_layer_toggle(lv_obj_t *panel, visualiser_layer_t *layer) {
	lv_obj_t *toggle;
	lv_obj_t *card = settingsrow_toggle(panel, layer->label, &toggle, NULL);
	lv_obj_set_height(card, 76);
	layer->enabled = config_get_bool("visualiser", layer->key, layer->enabled);
	if (layer->enabled) {
		lv_obj_add_state(toggle, LV_STATE_CHECKED);
	}
	lv_obj_add_event_cb(toggle, layer_changed, LV_EVENT_VALUE_CHANGED, layer);
}

static void add_tuning_slider(lv_obj_t *panel, visualiser_tuning_t *tuning) {
	lv_obj_t *slider;
	int steps = (tuning->maximum - tuning->minimum) / TUNING_STEP + 1;
	settingsrow_slider(panel, tuning->label, steps, &tuning->value, &slider, NULL);
	long saved = config_get_int("visualiser", tuning->key, 100);
	int index = 0;
	if (saved >= tuning->maximum) {
		index = steps - 1;
	} else if (saved > tuning->minimum) {
		index = (int)(saved - tuning->minimum) / TUNING_STEP;
	}
	tuning->percent = tuning->minimum + index * TUNING_STEP;
	lv_slider_set_value(slider, index, LV_ANIM_OFF);
	lv_label_set_text_fmt(tuning->value, "%d%%", tuning->percent);
	lv_obj_add_event_cb(slider, tuning_changed, LV_EVENT_VALUE_CHANGED, tuning);
}

static void style_refresh(void) {
	for (int i = 0; i < VISUALISER_STYLE_COUNT; i++) {
		settingsrow_pill_active(style_pills[i], i == (int)style);
	}
	lv_obj_set_hidden(ribbon_options, style != VISUALISER_RIBBONS);
	lv_obj_set_hidden(cassette_options, style != VISUALISER_CASSETTE);
	lv_obj_set_hidden(cassette_text_group, cassette_hide_text.enabled);
	lv_obj_set_hidden(motion_options, style == VISUALISER_CASSETTE);
	lv_obj_set_hidden(image, style == VISUALISER_CASSETTE);
	lv_obj_set_hidden(cassette, style != VISUALISER_CASSETTE);
	corners_suppress_on_screen(screen, style != VISUALISER_RIBBONS);
	// LVGL's bilinear scaler blends the image boundary with transparency.
	// Move both boundaries beyond the panel so horizontal traces stay bright
	// into the first and last visible columns.
	int screen_width = lv_display_get_horizontal_resolution(lv_obj_get_display(image));
	lv_obj_set_width(image, style == VISUALISER_PULSE_LINES ? screen_width + 2 * PULSE_EDGE_BLEED : lv_pct(100));
}

static void style_clicked(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	visualiser_style_t selected = (visualiser_style_t)(intptr_t)lv_event_get_user_data(e);
	if (selected == style) {
		return;
	}
	style = selected;
	memset(pulse_target, 0, sizeof(pulse_target));
	memset(pulse_level, 0, sizeof(pulse_level));
	reset_trails = true;
	config_set_int("visualiser", "style", style);
	settings_dirty = true;
	style_refresh();
}

static void build_settings(gui_config_t *cfg) {
	settings_screen = lv_obj_create(NULL);
	lv_obj_t *panel = settingsrow_page(settings_screen, cfg, "visualiser_settings");
	settingsrow_title_corner_slots(settingsrow_page_title(settings_screen), cfg, 0);
	lv_obj_set_scroll_dir(panel, LV_DIR_VER);
	switcher_attach_back_gesture(settings_screen);
	lv_obj_add_event_cb(settings_screen, settings_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);

	lv_obj_t *pills;
	settingsrow_pills(panel, "visualiser_style", &pills);
	lv_obj_set_flex_flow(pills, LV_FLEX_FLOW_ROW);
	style_pills[VISUALISER_RIBBONS] = settingsrow_pill(pills, "visualiser_ribbons", VISUALISER_RIBBONS, style_clicked);
	style_pills[VISUALISER_PULSE_LINES] = settingsrow_pill(pills, "visualiser_lines", VISUALISER_PULSE_LINES, style_clicked);
	style_pills[VISUALISER_CASSETTE] = settingsrow_pill(pills, "visualiser_cassette", VISUALISER_CASSETTE, style_clicked);
	for (int i = 0; i < VISUALISER_STYLE_COUNT; i++) {
		lv_obj_set_flex_grow(style_pills[i], 1);
		lv_obj_set_height(style_pills[i], 68);
		lv_obj_set_style_pad_hor(style_pills[i], 8, 0);
	}
	long saved_style = config_get_int("visualiser", "style", VISUALISER_RIBBONS);
	style = saved_style >= 0 && saved_style < VISUALISER_STYLE_COUNT ? saved_style : VISUALISER_RIBBONS;

	ribbon_options = lv_obj_create(panel);
	lv_obj_remove_style_all(ribbon_options);
	lv_obj_set_size(ribbon_options, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_scrollable(ribbon_options, false);
	lv_obj_set_flex_flow(ribbon_options, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(ribbon_options, 6, 0);
	add_layer_toggle(ribbon_options, &sharp_layer);
	add_layer_toggle(ribbon_options, &sharp_antialias);
	add_layer_toggle(ribbon_options, &soft_layer);
	add_layer_toggle(ribbon_options, &spark_layer);
	add_layer_toggle(ribbon_options, &tunnel_layer);
	cassette_options = lv_obj_create(panel);
	lv_obj_remove_style_all(cassette_options);
	lv_obj_set_size(cassette_options, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_scrollable(cassette_options, false);
	lv_obj_set_flex_flow(cassette_options, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(cassette_options, 6, 0);
	add_layer_toggle(cassette_options, &cassette_blur);
	add_layer_toggle(cassette_options, &cassette_hide_text);
	motion_options = lv_obj_create(panel);
	lv_obj_remove_style_all(motion_options);
	lv_obj_set_size(motion_options, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_scrollable(motion_options, false);
	lv_obj_set_flex_flow(motion_options, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(motion_options, 6, 0);
	add_tuning_slider(motion_options, &motion_speed);
	add_tuning_slider(motion_options, &music_response);
	style_refresh();
	theme_register_refresh(style_refresh);
}

static void frame_cb(lv_timer_t *t) {
	if (lv_screen_active() != screen || (style != VISUALISER_CASSETTE && !pixels)) {
		lv_timer_pause(t);
		return;
	}
	uint32_t now = visualiser_audio_now_ms();
	uint32_t elapsed = now - frame_at;
	frame_at = now;
	// After a stall or screen wake, avoid advancing the whole field in one jump.
	if (!elapsed || elapsed > FRAME_MS * 2) {
		elapsed = FRAME_MS;
	}
	if (style == VISUALISER_CASSETTE) {
		cassette_update(now);
	} else {
		// Account for the next display refresh when selecting audible PCM.
		read_levels(now + LV_DEF_REFR_PERIOD);
		advance_motion(elapsed);
		if (style == VISUALISER_PULSE_LINES) {
			draw_pulse_lines();
		} else {
			// Keep the previous picture up until its replacement has been drawn.
			if (reset_trails) memset(pixels, 0, (size_t)width * height * sizeof(*pixels));
			else fade_trails();
			if (tunnel_layer.enabled) draw_tunnel();
			if (soft_layer.enabled) draw_ribbons(true);
			if (sharp_layer.enabled) draw_ribbons(false);
			if (spark_layer.enabled) draw_sparks((float)elapsed / FRAME_MS * (motion_speed.percent * .01f));
		}
		reset_trails = false;
		lv_obj_invalidate(image);
	}

	uint32_t controls_elapsed = lv_tick_elaps(controls_at);
	if (controls_elapsed >= CONTROLS_MS + CONTROLS_FADE_MS) {
		if (!lv_obj_is_hidden(close_button)) {
			set_controls_opacity(LV_OPA_TRANSP);
		}
	} else if (controls_elapsed >= CONTROLS_MS) {
		set_controls_opacity((lv_opa_t)((CONTROLS_MS + CONTROLS_FADE_MS - controls_elapsed) *
									  LV_OPA_COVER / CONTROLS_FADE_MS));
	}
}

static bool prepare_picture(void);

static void screen_loaded(lv_event_t *e) {
	(void)e;
	power_hold_screen_for_view(true);
	display_set_visualiser_presentation(true);
	topbar_set_hidden(true);
	reveal_controls();
	if (style != VISUALISER_CASSETTE && !pixels && !prepare_picture()) {
		return;
	}
	if (!display_set_presentation(style != VISUALISER_CASSETTE, style == VISUALISER_CASSETTE) &&
		style == VISUALISER_CASSETTE) {
		// Keep the navigation controls available if the staging allocation
		// fails; no sideways artwork can fit the portrait display.
		lv_obj_set_hidden(cassette, true);
		return;
	}
	lv_obj_set_hidden(cassette, style != VISUALISER_CASSETTE);
	visualiser_audio_frame_t old;
	uint32_t now = visualiser_audio_now_ms();
	frame_at = now - FRAME_MS;
	if (style == VISUALISER_CASSETTE) {
		release_picture();
		lv_obj_update_layout(cassette_reels[0]);
		cassette_make_rotor((lv_obj_get_width(cassette_reels[0]) - 1) / 2);
		cassette_read_at = now - 125;
	} else {
		free(cassette_rotor_pixels);
		cassette_rotor_pixels = NULL;
		cassette_release_art();
		visualiser_audio_take(&old, now);
		visualiser_audio_set_active(true);
	}
	frame_cb(timer);
	lv_timer_reset(timer);
	lv_timer_resume(timer);
}

static void screen_unload_start(lv_event_t *e) {
	(void)e;
	lv_timer_pause(timer);
	cassette_spinning = false;
	display_set_presentation(false, false);
}

static void screen_unloaded(lv_event_t *e) {
	(void)e;
	power_hold_screen_for_view(false);
	display_set_visualiser_presentation(false);
	visualiser_audio_set_active(false);
	if (lv_screen_active() != settings_screen || style != VISUALISER_CASSETTE) {
		free(cassette_rotor_pixels);
		cassette_rotor_pixels = NULL;
	}
	if (lv_screen_active() != settings_screen) {
		release_picture();
		cassette_release_art();
	}
	back_btn_hide_on_screen(screen, false);
}

static lv_obj_t *build_button(lv_align_t align, int padding, const lv_image_dsc_t *icon, lv_event_cb_t cb) {
	lv_obj_t *button = lv_button_create(screen);
	lv_obj_set_size(button, 56, 56);
	lv_obj_set_ext_click_area(button, CONTROL_HIT_PADDING);
	lv_obj_align(button, align, align == LV_ALIGN_TOP_LEFT ? padding : -padding, padding);
	lv_obj_set_style_bg_color(button, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(button, LV_OPA_70, 0);
	lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_shadow_width(button, 0, 0);
	lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *glyph = lv_image_create(button);
	lv_image_set_src(glyph, icon);
	lv_obj_set_style_image_recolor(glyph, lv_color_white(), 0);
	lv_obj_set_style_image_recolor_opa(glyph, LV_OPA_COVER, 0);
	lv_obj_set_clickable(glyph, false);
	lv_obj_center(glyph);
	return button;
}

static void build(gui_config_t *cfg) {
	screen = lv_obj_create(NULL);
	sx_mini_hide_on_screen(screen);
	lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(screen, 0, 0);
	lv_obj_set_scrollable(screen, false);
	lv_obj_set_clickable(screen, true);
	lv_obj_add_event_cb(screen, reveal_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(screen, screen_loaded, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(screen, screen_unload_start, LV_EVENT_SCREEN_UNLOAD_START, NULL);
	lv_obj_add_event_cb(screen, screen_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);

	image = lv_image_create(screen);
	lv_obj_set_size(image, lv_pct(100), lv_pct(100));
	lv_obj_center(image);
	lv_obj_set_clickable(image, false);
	lv_image_set_inner_align(image, LV_IMAGE_ALIGN_STRETCH);

	width = cfg->screen_width / 2;
	height = cfg->screen_height / 2;
	cassette_build(cfg);
	lv_display_add_event_cb(lv_obj_get_display(screen), cassette_refresh_cb, LV_EVENT_REFR_START, NULL);
	build_settings(cfg);
	close_button = build_button(LV_ALIGN_TOP_LEFT, cfg->padding, &icon_close, close_cb);
	settings_button = build_button(LV_ALIGN_TOP_RIGHT, cfg->padding, &icon_music_settings, settings_cb);

	timer = lv_timer_create(frame_cb, FRAME_MS, NULL);
	power_pause_in_standby(timer);
	lv_timer_pause(timer);
	for (int i = 0; i < SINE_SIZE; i++) {
		sine_table[i] = sinf(i * (TWO_PI / SINE_SIZE));
	}
	init_pulse_ridges();
}

static bool prepare_picture(void) {
	// LVGL scales the small software framebuffer to the panel.
	pixels = calloc((size_t)width * height, sizeof(*pixels));
	if (!pixels) {
		return false;
	}
	picture = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
				   .w = width, .h = height, .stride = width * 2},
		.data_size = (uint32_t)(width * height * 2),
		.data = (const uint8_t *)pixels,
	};
	lv_image_set_src(image, &picture);
	reach = .54f * sqrtf((float)width * width + (float)height * height);
	if (!random_state) {
		random_state = (0xcf624a18u ^ visualiser_audio_now_ms() ^ (uint32_t)time(NULL)) | 1u;
	}
	phase = random_unit();
	drift = random_unit();
	twist = random_unit();
	shape_phase = random_unit();
	hue = next_starting_hue();
	tunnel_travel = 0;
	bass = mid = treble = target_bass = target_mid = target_treble = 0;
	memset(pulse_target, 0, sizeof(pulse_target));
	memset(pulse_level, 0, sizeof(pulse_level));
	beat = pulse = bass_floor = previous_low = spark_budget = 0;
	beat_cooldown = silent_frames = next_spark = 0;
	memset(sparks, 0, sizeof(sparks));
	return true;
}

void visualiser_open(gui_config_t *cfg) {
	if (!screen) {
		build(cfg);
	}
	if (lv_screen_active() == screen || (style != VISUALISER_CASSETTE && !pixels && !prepare_picture())) {
		return;
	}
	player_sheet_close(false);
	back_btn_hide_on_screen(screen, true);
	switch_screen(screen);
	switcher_set_player_return(screen);
}
