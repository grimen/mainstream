/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Exactly one C callback marker. open() must refuse before CreateCustomAlgoCtx. */
int ProcessBuffer(void *ctx, void *buf)
{
    (void)ctx;
    (void)buf;
    return 0;
}
