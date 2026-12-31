#ifndef HDA_H
#define HDA_H
#include <stdint.h>
/* Intel High Definition Audio. 0 — успех. */
int hda_beep(uint32_t hz, uint32_t ms);
int hda_play_wav(const uint8_t *data, uint32_t size);  /* PCM 16 бит, 44.1/48 кГц */
#endif
