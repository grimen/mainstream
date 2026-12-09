// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#ifndef CAN_ORIENTATION_AXIS_MATH_H
#define CAN_ORIENTATION_AXIS_MATH_H
#include <stdint.h>
/* Principal axis of dark (<128) pixels, in degrees modulo 180; NAN on no signal. */
double axis_orientation_deg(const uint8_t *luma, unsigned width, unsigned height, unsigned pitch);
#endif
