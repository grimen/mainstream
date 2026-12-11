/* SPDX-License-Identifier: Apache-2.0 */
/* Stands in for GLib calling a qdata free callback: no surface library in
 * this module's dependency scope. */
int glue_release(int (*callback)(void *), void *pointer)
{
    volatile int status = callback(pointer);
    return status;
}
