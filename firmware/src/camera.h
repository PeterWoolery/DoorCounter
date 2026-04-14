// firmware/src/camera.h
#pragma once
#include <stdint.h>
#include <stddef.h>

// Initialise OV3660 camera for TimerCamera-F. Returns false on failure.
bool camera_init();

// Capture one frame, downscale to 96x96 grayscale, write into buf.
// buf must be CV_PIXELS (9216) bytes. Returns false on capture failure.
bool camera_capture_96(uint8_t* buf);
