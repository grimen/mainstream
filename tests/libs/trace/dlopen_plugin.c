/* SPDX-License-Identifier: Apache-2.0 */
static void plugin_leaf(void)
{
    __asm__ volatile("" ::: "memory");
}
void plugin_entry(void)
{
    plugin_leaf();
}
