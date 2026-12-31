#ifndef SUMIRE_PCM_H
#define SUMIRE_PCM_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One built-in stereo output per HAL process, no input or allocation.
 * Open on the first StartIO, close on the last StopIO. If open returns
 * zero, keep the sink silent until the previous callbacks have drained. */
#define SUMIRE_PCM_MAX_FRAMES 4096u
uint32_t sumire_pcm_open(void);
void sumire_pcm_close(void);

/* Input must contain frames * 8 readable bytes, packed native stereo
 * Float32. A block is accepted whole or rejected with zero. */
uint32_t sumire_pcm_write(const void *input, uint32_t frames);

/* Valid calls fill frames * 4 writable bytes with S16_LE stereo, including
 * silence on short reads. Returns the number of queued frames consumed.
 * Pass 1..SUMIRE_PCM_MAX_FRAMES and a master level in [0,1]. */
uint32_t sumire_pcm_render(void *output, uint32_t frames, float master);

#ifdef __cplusplus
}
#endif
#endif
