#pragma once

#include "miniaudio.h"

extern ma_decoding_backend_vtable g_mediaFoundationDecoder;

bool startMediaFoundation();
void stopMediaFoundation();
