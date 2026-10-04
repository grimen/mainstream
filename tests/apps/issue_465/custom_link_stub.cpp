// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// The sample custom library calls these from the unmodified sources. The
// stream-EOS parser is declared in gst-nvevent.h and has no library body.
// Convert_FtFTensor is the CUDA kernel the sample Makefile builds from
// data_conversion.cu; this translation unit keeps that .cu off the host compile.
#include "data_conversion.h"
#include "gst-nvevent.h"

void Convert_FtFTensor(float *inBuffer, unsigned char *outBuffer, unsigned int width,
                       unsigned int height)
{
    (void)inBuffer;
    (void)outBuffer;
    (void)width;
    (void)height;
}

extern "C" void gst_nvevent_parse_stream_eos(GstEvent *event, guint *source_id)
{
    (void)event;
    if (source_id)
        *source_id = 0;
}
