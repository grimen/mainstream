/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP query behind cuda.bindings for the stock Python platform check.
 * HIP_VISIBLE_DEVICES=0 on the app child selects the RX 7900 XT. */
#include <hip/hip_runtime_api.h>

#include <stdio.h>
#include <string.h>

static unsigned pci_config_device(const hipDeviceProp_t *hip_prop)
{
    char path[96];
    FILE *file;
    unsigned id = 0;

    /* hip pciDeviceID is the slot, not the PCI configuration device id. */
    snprintf(path, sizeof path, "/sys/bus/pci/devices/%04x:%02x:%02x.0/device",
             hip_prop->pciDomainID, hip_prop->pciBusID, hip_prop->pciDeviceID);
    file = fopen(path, "r");
    if (!file)
        return 0;
    if (fscanf(file, "0x%x", &id) != 1)
        id = 0;
    fclose(file);
    return id;
}

int ms_hip_init(void)
{
    return hipInit(0) == hipSuccess ? 0 : 1;
}

int ms_hip_device_count(int *count)
{
    if (!count)
        return 1;
    return hipGetDeviceCount(count) == hipSuccess ? 0 : 1;
}

int ms_hip_device_props(int device, int *integrated)
{
    hipDeviceProp_t hip_prop;

    if (!integrated)
        return 1;
    if (hipGetDeviceProperties(&hip_prop, device) != hipSuccess)
        return 1;
    *integrated = hip_prop.integrated;
    fprintf(stderr, "PYTHON_SAMPLES_HIP name=%s arch=%s pciDeviceID=%#x integrated=%d device=%d\n",
            hip_prop.name, hip_prop.gcnArchName, pci_config_device(&hip_prop), *integrated, device);
    fprintf(stderr, "MAINSTREAM_HIP name=%s arch=%s pciDeviceID=%#x integrated=%d device=%d\n",
            hip_prop.name, hip_prop.gcnArchName, pci_config_device(&hip_prop), *integrated, device);
    fflush(stderr);
    return 0;
}
