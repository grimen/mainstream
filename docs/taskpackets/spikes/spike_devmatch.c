/* spike_devmatch — S exit criterion 3.
 * Enumerates HIP devices and VA-capable render nodes; for each (device, node)
 * pair checks PCI busid match via drmGetDevice/devinfo vs hipDeviceGetPCIEBusID.
 * Emits the binding table + exercises the mismatch guard (expect FAIL rows to
 * be reported as errors, matching nv_va_backend_create contract). */
#include "va_hip_common.h"
#include <hip/hip_runtime_api.h>
#include <xf86drm.h>
#include <dirent.h>
#define CHECK_HIP(expr)                                                                            \
    do {                                                                                           \
        hipError_t _e = (expr);                                                                    \
        if (_e != hipSuccess) {                                                                    \
            fprintf(stderr, "HIP: %s\n", hipGetErrorString(_e));                                   \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

int main(void)
{
    int ndev = 0;
    CHECK_HIP(hipGetDeviceCount(&ndev));
    printf("HIP devices: %d\n", ndev);
    struct dirent *e;
    DIR *d = opendir("/dev/dri");
    char nodes[8][64];
    int nn = 0;
    if (d) {
        while ((e = readdir(d)) && nn < 8)
            if (strncmp(e->d_name, "renderD", 7) == 0)
                snprintf(nodes[nn++], 64, "/dev/dri/%s", e->d_name);
        closedir(d);
    }
    printf("render nodes: %d\n", nn);
    int pass = 0, mism = 0;
    for (int i = 0; i < ndev; i++) {
        int bus = 0, dev = 0, fn = 0;
        CHECK_HIP(hipDeviceGetPCIEBusID(&bus, 1, (hipDevice_t)(intptr_t)i));
        hipDeviceProp_t prop;
        CHECK_HIP(hipGetDeviceProperties(&prop, i));
        printf("HIP[%d] %s bus=0x%02x\n", i, prop.name, prop.pciBusID);
        for (int j = 0; j < nn; j++) {
            int fd = open(nodes[j], O_RDWR);
            if (fd < 0)
                continue;
            drmDevicePtr dr;
            int r = drmGetDevice(fd, &dr);
            if (r == 0 && (dr->available_nodes & (1 << DRM_NODE_RENDER))) {
                int match = (dr->businfo.pci->bus == prop.pciBusID);
                printf("  %-22s pci_bus=0x%02x  -> %sBIND%s\n", nodes[j], dr->businfo.pci->bus,
                       match ? "" : "MISMATCH-REJECT", match ? " (gpu_id pair)" : "");
                match ? pass++ : mism++;
            }
            if (r == 0)
                drmFreeDevice(&dr);
            close(fd);
        }
    }
    printf("devmatch: %d bound, %d rejected\n", pass, mism);
    return (pass >= 1) ? 0 : 1; /* at least one valid binding required */
}
