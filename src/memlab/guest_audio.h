#pragma once

#include <stdbool.h>

/* Call all three functions on the main thread. sec is elapsed test time.
 * Each 30-second interval selects 250, 192, 160, then 128 MiB, repeating.
 * The 250 MiB backing allocation stays resident until stop; the selected
 * budget limits the source range streamed by the audio worker.
 */
bool o2n_lab_audio_start(void);
bool o2n_lab_audio_step(unsigned sec);
void o2n_lab_audio_stop(void);
