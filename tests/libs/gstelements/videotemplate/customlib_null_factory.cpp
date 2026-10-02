/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* C++ factory that returns a null context and exports no C callback markers. */
typedef void *GObject;
extern "C" __attribute__((visibility("default"))) void *CreateCustomAlgoCtx(GObject *object)
{
    (void)object;
    return 0;
}
