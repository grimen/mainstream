/* SPDX-License-Identifier: Apache-2.0 */
#include "nvds_logger.h"
#include <assert.h>
#include <stdlib.h>
int main(void)
{
    assert(!setenv("NVDS_LOG_PERROR", "1", 1));
    nvds_log_open();
    int count = -1;
    nvds_log("camera%7", LOG_ERR, "abc%n value=%d", &count, 7);
    assert(count == 3); /* The category is data, not part of the message format. */
    nvds_log_close();
}
