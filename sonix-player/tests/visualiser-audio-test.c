// Deterministic PCM timing checks, without a display or audio device.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "src/system/audio/visualiser_audio.h"

int main(void) {
	int16_t pcm[4096 * 2];
	for (unsigned i = 0; i < 4096; i++) {
		pcm[i * 2] = pcm[i * 2 + 1] = (int16_t)(1000 * (1 + i / 1024));
	}
	visualiser_audio_set_active(true);
	unsigned epoch = visualiser_audio_epoch();
	visualiser_audio_capture(pcm, 4096, 2, 48000, 16, epoch, 1000, 4096);
	visualiser_audio_frame_t frame;
	assert(!visualiser_audio_take(&frame, 1009));
	assert(visualiser_audio_take(&frame, 1010) && frame.samples[0] == 1000);
	assert(frame.count == 256 && frame.rate == 12000);
	assert(!visualiser_audio_take(&frame, 1031));
	assert(visualiser_audio_take(&frame, 1032) && frame.samples[0] == 2000);
	assert(visualiser_audio_take(&frame, 1053) && frame.samples[0] == 3000);
	assert(visualiser_audio_take(&frame, 1074) && frame.samples[0] == 4000);
	assert(!visualiser_audio_take(&frame, 1100));

	// Drop older due windows after a slow UI tick, but retain future ones.
	visualiser_audio_capture(pcm, 4096, 2, 48000, 16, epoch, 2000, 8896);
	assert(!visualiser_audio_take(&frame, 2109));
	assert(visualiser_audio_take(&frame, 2154) && frame.samples[0] == 3000);
	visualiser_audio_reset();
	assert(!visualiser_audio_take(&frame, 2300));
	assert(!visualiser_audio_can_capture(epoch));

	// Signed 32-bit mono, partial windows and clock wraparound.
	int32_t mono[512];
	for (unsigned i = 0; i < 512; i++) mono[i] = -1234 * 65536;
	epoch = visualiser_audio_epoch();
	visualiser_audio_capture(mono, 512, 1, 24000, 32, epoch, UINT32_MAX - 5, 512);
	assert(!visualiser_audio_take(&frame, 3));
	assert(visualiser_audio_take(&frame, 4) && frame.samples[0] == -1234);
	visualiser_audio_capture(mono, 128, 1, 24000, 32, epoch, 100, 128);
	assert(visualiser_audio_take(&frame, 102) && frame.count == 64);
	visualiser_audio_set_screen_on(false);
	assert(!visualiser_audio_epoch());
	puts("PASS: continuous write windows, presentation timing, newest due frame, reset, PCM formats and clock wrap");
}
