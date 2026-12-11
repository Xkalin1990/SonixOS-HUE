#ifndef CARMODE_H
#define CARMODE_H

#include <stdbool.h>

#include "src/gui/shell/gui.h"

// Isolated Car Mode UI overlay: oversized transport, large navigation views
// (Queue / Playlists), and an integrated "Keep screen on" (AWAKE) toggle.
// Leaves the rest of the system UI untouched when closed.
void carmode_init(gui_config_t *cfg);
void carmode_open(void);
void carmode_close(void);
bool carmode_is_open(void);

// Updates the volume readout when hardware keys or remote volume change.
void carmode_refresh_volume(int percent);

#endif // CARMODE_H
