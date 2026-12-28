#ifndef WATERMARK_SETTINGS_H
#define WATERMARK_SETTINGS_H

#include "codec.h"

/* Avidemux owns this UTF-8 path and selects the installed or portable profile. */
const char *wm_profile_directory(void);
bool wm_configure(void);
const char *wm_load_logo(WMLogo *logo);

#endif
