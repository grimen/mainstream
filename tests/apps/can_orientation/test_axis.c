// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include "axis_math.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    FILE *file = fopen(argv[1], "rb");
    if (!file)
        return 3;
    const double expected[] = {0.0, 45.0, 90.0};
    unsigned char frame[64 * 64];
    for (unsigned i = 0; i < 3; ++i) {
        if (fread(frame, 1, sizeof(frame), file) != sizeof(frame))
            return 4;
        double actual = axis_orientation_deg(frame, 64, 64, 64);
        double delta = fabs(remainder(actual - expected[i], 180.0));
        if (!isfinite(actual) || delta > 5.0) {
            fprintf(stderr, "frame %u expected %.1f actual %.3f\n", i, expected[i], actual);
            return 5;
        }
    }
    if (fgetc(file) != EOF)
        return 6;
    fclose(file);
    return 0;
}
