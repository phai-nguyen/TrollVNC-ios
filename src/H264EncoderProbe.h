// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>
// Called on the existing main-thread framebuffer path, before RFB swap.
void TVH264ProbeSubmit(const uint8_t *bgra, int width, int height, size_t stride);
