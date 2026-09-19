/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * spike_devmatch — S exit criterion 3.
 * Enumerate HIP devices × VA render nodes; assert nv_va_pci_devices_match
 * (the B1 backend-create guard) accepts matching PCI BDFs and rejects the rest.
 */
#include "va_hip_common.h"

#include <dirent.h>

int main(void)
{
    int ndev = 0;
    CHECK_HIP(hipGetDeviceCount(&ndev));
    printf("HIP devices: %d\n", ndev);

    char nodes[8][64];
    int nn = 0;
    DIR *d = opendir("/dev/dri");
    CHECK(d, "opendir /dev/dri");
    struct dirent *e;
    while ((e = readdir(d)) && nn < 8) {
        if (strncmp(e->d_name, "renderD", 7) == 0)
            snprintf(nodes[nn++], sizeof(nodes[0]), "/dev/dri/%s", e->d_name);
    }
    closedir(d);
    printf("render nodes: %d\n", nn);

    int pass = 0, mism = 0, false_accept = 0, false_reject = 0;

    for (int i = 0; i < ndev; i++) {
        hipDeviceProp_t prop;
        CHECK_HIP(hipGetDeviceProperties(&prop, i));
        PciBdf hip_pci;
        CHECK(hip_pci_bdf(i, &hip_pci) == 0, "hip pci");
        char hbdf[32];
        pci_bdf_fmt(&hip_pci, hbdf, sizeof(hbdf));
        printf("HIP[%d] %-28s gcn=%-10s pci=%s\n", i, prop.name, prop.gcnArchName, hbdf);

        for (int j = 0; j < nn; j++) {
            int fd = open(nodes[j], O_RDWR);
            if (fd < 0)
                continue;
            PciBdf drm_pci;
            int got = drm_pci_bdf(fd, &drm_pci);
            int match = (got == 0) && nv_va_pci_devices_match(i, fd);
            int expect = (got == 0) && pci_bdf_equal(&hip_pci, &drm_pci);
            char dbdf[32];
            if (got == 0)
                pci_bdf_fmt(&drm_pci, dbdf, sizeof(dbdf));
            else
                snprintf(dbdf, sizeof(dbdf), "unknown");
            printf("  %-22s pci=%-12s guard=%s expect=%s\n", nodes[j], dbdf,
                   match ? "BIND" : "MISMATCH-REJECT", expect ? "bind" : "reject");
            if (match)
                pass++;
            else
                mism++;
            if (match && !expect)
                false_accept++;
            if (!match && expect)
                false_reject++;
            close(fd);
        }
    }

    printf("devmatch: %d bound, %d rejected; false_accept=%d false_reject=%d\n", pass, mism,
           false_accept, false_reject);
    CHECK(pass >= 1, "need at least one valid HIP↔render binding");
    CHECK(false_accept == 0, "guard accepted a PCI mismatch");
    CHECK(false_reject == 0, "guard rejected a PCI match");
    /* dual-GPU box (this UM890 + eGPU) must actually exercise a reject path */
    if (ndev >= 2 && nn >= 2)
        CHECK(mism >= 1, "dual-GPU box produced no mismatch row");
    printf("guard: PASS\n");
    return 0;
}
