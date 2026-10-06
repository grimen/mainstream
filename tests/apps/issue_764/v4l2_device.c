/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * Capture node for the stock deepstream-test1-usbcam script.
 * This box has no /dev/video node and cannot load vivid. v4l2src still
 * opens the path the app was given; only that path is answered here.
 * LD_PRELOAD. Every other fd uses the libc call.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define MAX_BUFS 4
#define MAX_TRACK 32
#define WIDTH 320
#define HEIGHT 240

struct buf {
    void *mem;
    size_t length;
    int queued;
    int ready;
};

static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int (*real_open64)(const char *, int, ...);
static int (*real_stat64)(const char *, struct stat64 *);
static int (*real_ioctl)(int, unsigned long, void *);
static int (*real_close)(int);
static int (*real_dup)(int);
static void *(*real_mmap64)(void *, size_t, int, int, int, off64_t);
static int (*real_munmap)(void *, size_t);

static char device_path[512];
static int trace;
static int efd = -1;
static int tracked[MAX_TRACK];
static int ntracked;
static struct buf bufs[MAX_BUFS];
static int nbuf;
static int streaming;
static unsigned sequence;
static uint32_t pixfmt = V4L2_PIX_FMT_YUYV;
static uint32_t width = WIDTH;
static uint32_t height = HEIGHT;

static void resolve(void)
{
    real_open64 = dlsym(RTLD_NEXT, "open64");
    real_stat64 = dlsym(RTLD_NEXT, "stat64");
    real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    real_close = dlsym(RTLD_NEXT, "close");
    real_dup = dlsym(RTLD_NEXT, "dup");
    real_mmap64 = dlsym(RTLD_NEXT, "mmap64");
    real_munmap = dlsym(RTLD_NEXT, "munmap");
    const char *path = getenv("ISSUE_764_V4L2_DEVICE");
    if (path && strlen(path) < sizeof device_path)
        memcpy(device_path, path, strlen(path) + 1);
    trace = getenv("ISSUE_764_V4L2_TRACE") != NULL;
}

static int is_device(const char *path)
{
    return device_path[0] && path && strcmp(path, device_path) == 0;
}

static int is_tracked(int fd)
{
    for (int i = 0; i < ntracked; i++)
        if (tracked[i] == fd)
            return 1;
    return 0;
}

static void track(int fd)
{
    if (fd < 0 || is_tracked(fd) || ntracked == MAX_TRACK)
        return;
    tracked[ntracked++] = fd;
}

static void untrack(int fd)
{
    for (int i = 0; i < ntracked; i++) {
        if (tracked[i] != fd)
            continue;
        tracked[i] = tracked[--ntracked];
        return;
    }
}

static size_t frame_bytes(void)
{
    return (size_t)width * height * 2;
}

static void free_bufs(void)
{
    for (int i = 0; i < nbuf; i++) {
        free(bufs[i].mem);
        bufs[i].mem = NULL;
        bufs[i].queued = 0;
        bufs[i].ready = 0;
    }
    nbuf = 0;
}

static void wake(void)
{
    if (efd < 0)
        return;
    uint64_t one = 1;
    ssize_t n = write(efd, &one, sizeof one);
    (void)n;
}

static void fill_yuyv(uint8_t *dst, unsigned frame)
{
    size_t n = frame_bytes();
    uint8_t y = (uint8_t)(32 + (frame * 12) % 192);
    for (size_t i = 0; i + 3 < n; i += 4) {
        dst[i] = y;
        dst[i + 1] = 128;
        dst[i + 2] = y;
        dst[i + 3] = 128;
    }
    unsigned bar = (frame * 16) % width;
    for (uint32_t row = 0; row < height && row < 24; row++) {
        for (uint32_t col = bar; col < width && col < bar + 32; col++) {
            size_t off = ((size_t)row * width + col) * 2;
            if (off + 1 < n) {
                dst[off] = 235;
                dst[off + 1] = 128;
            }
        }
    }
}

static void set_pix(struct v4l2_pix_format *pix)
{
    memset(pix, 0, sizeof *pix);
    pix->width = width;
    pix->height = height;
    pix->pixelformat = pixfmt;
    pix->field = V4L2_FIELD_NONE;
    pix->bytesperline = width * 2;
    pix->sizeimage = (uint32_t)frame_bytes();
    pix->colorspace = V4L2_COLORSPACE_SRGB;
}

static int apply_fmt(struct v4l2_format *fmt)
{
    if (fmt->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
        errno = EINVAL;
        return -1;
    }
    if (fmt->fmt.pix.pixelformat != 0 && fmt->fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        errno = EINVAL;
        return -1;
    }
    pixfmt = V4L2_PIX_FMT_YUYV;
    if (fmt->fmt.pix.width >= 16 && fmt->fmt.pix.width <= 1920)
        width = fmt->fmt.pix.width;
    if (fmt->fmt.pix.height >= 16 && fmt->fmt.pix.height <= 1080)
        height = fmt->fmt.pix.height;
    if (width % 2)
        width--;
    set_pix(&fmt->fmt.pix);
    fmt->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    return 0;
}

static int handle_ioctl(unsigned long request, void *arg)
{
    unsigned nr = _IOC_NR(request);
    if (trace)
        fprintf(stderr, "issue764 v4l2 ioctl nr=%u size=%lu\n", nr,
                (unsigned long)_IOC_SIZE(request));
    if (!arg) {
        errno = EFAULT;
        return -1;
    }
    switch (nr) {
        case _IOC_NR(VIDIOC_QUERYCAP): {
            struct v4l2_capability cap;
            memset(&cap, 0, sizeof cap);
            memcpy(cap.driver, "issue764", 8);
            memcpy(cap.card, "issue764-camera", 15);
            memcpy(cap.bus_info, "usb-issue764", 12);
            cap.version = 0x00060600;
            cap.capabilities = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING | V4L2_CAP_DEVICE_CAPS;
            cap.device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;
            memcpy(arg, &cap, sizeof cap <= _IOC_SIZE(request) ? sizeof cap : _IOC_SIZE(request));
            return 0;
        }
        case _IOC_NR(VIDIOC_ENUMINPUT): {
            struct v4l2_input *in = arg;
            if (in->index != 0) {
                errno = EINVAL;
                return -1;
            }
            memset(in, 0, sizeof *in);
            memcpy(in->name, "Camera", 6);
            in->type = V4L2_INPUT_TYPE_CAMERA;
            return 0;
        }
        case _IOC_NR(VIDIOC_G_INPUT):
            *(int *)arg = 0;
            return 0;
        case _IOC_NR(VIDIOC_S_INPUT):
            if (*(int *)arg != 0) {
                errno = EINVAL;
                return -1;
            }
            return 0;
        case _IOC_NR(VIDIOC_ENUM_FMT): {
            struct v4l2_fmtdesc *d = arg;
            if (d->index != 0 || d->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                errno = EINVAL;
                return -1;
            }
            uint32_t index = d->index;
            uint32_t type = d->type;
            memset(d, 0, sizeof *d);
            d->index = index;
            d->type = type;
            memcpy(d->description, "YUYV", 4);
            d->pixelformat = V4L2_PIX_FMT_YUYV;
            return 0;
        }
        case _IOC_NR(VIDIOC_ENUM_FRAMESIZES): {
            struct v4l2_frmsizeenum *s = arg;
            if (s->index != 0 || s->pixel_format != V4L2_PIX_FMT_YUYV) {
                errno = EINVAL;
                return -1;
            }
            s->type = V4L2_FRMSIZE_TYPE_DISCRETE;
            s->discrete.width = WIDTH;
            s->discrete.height = HEIGHT;
            return 0;
        }
        case _IOC_NR(VIDIOC_ENUM_FRAMEINTERVALS): {
            struct v4l2_frmivalenum *v = arg;
            if (v->index != 0 || v->pixel_format != V4L2_PIX_FMT_YUYV) {
                errno = EINVAL;
                return -1;
            }
            v->type = V4L2_FRMIVAL_TYPE_DISCRETE;
            v->discrete.numerator = 1;
            v->discrete.denominator = 30;
            return 0;
        }
        case _IOC_NR(VIDIOC_G_FMT):
        case _IOC_NR(VIDIOC_S_FMT):
        case _IOC_NR(VIDIOC_TRY_FMT): {
            struct v4l2_format *fmt = arg;
            if (nr == _IOC_NR(VIDIOC_G_FMT)) {
                if (fmt->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                    errno = EINVAL;
                    return -1;
                }
                set_pix(&fmt->fmt.pix);
                return 0;
            }
            return apply_fmt(fmt);
        }
        case _IOC_NR(VIDIOC_G_PARM):
        case _IOC_NR(VIDIOC_S_PARM): {
            struct v4l2_streamparm *p = arg;
            if (p->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                errno = EINVAL;
                return -1;
            }
            memset(&p->parm, 0, sizeof p->parm);
            p->parm.capture.capability = V4L2_CAP_TIMEPERFRAME;
            p->parm.capture.timeperframe.numerator = 1;
            p->parm.capture.timeperframe.denominator = 30;
            return 0;
        }
        case _IOC_NR(VIDIOC_CROPCAP): {
            struct v4l2_cropcap *c = arg;
            if (c->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                errno = EINVAL;
                return -1;
            }
            memset(&c->bounds, 0, sizeof c->bounds);
            c->bounds.width = width;
            c->bounds.height = height;
            c->defrect = c->bounds;
            c->pixelaspect.numerator = 1;
            c->pixelaspect.denominator = 1;
            return 0;
        }
        case _IOC_NR(VIDIOC_G_SELECTION):
        case _IOC_NR(VIDIOC_S_SELECTION): {
            struct v4l2_selection *s = arg;
            if (s->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                errno = EINVAL;
                return -1;
            }
            s->r.left = 0;
            s->r.top = 0;
            s->r.width = width;
            s->r.height = height;
            return 0;
        }
        case _IOC_NR(VIDIOC_REQBUFS): {
            struct v4l2_requestbuffers *r = arg;
            if (r->type != V4L2_BUF_TYPE_VIDEO_CAPTURE || r->memory != V4L2_MEMORY_MMAP) {
                errno = EINVAL;
                return -1;
            }
            free_bufs();
            if (r->count == 0) {
                streaming = 0;
                return 0;
            }
            unsigned count = r->count > MAX_BUFS ? MAX_BUFS : r->count;
            if (count < 2)
                count = 2;
            size_t bytes = frame_bytes();
            for (unsigned i = 0; i < count; i++) {
                void *mem = aligned_alloc(4096, (bytes + 4095) & ~4095u);
                if (!mem) {
                    free_bufs();
                    errno = ENOMEM;
                    return -1;
                }
                memset(mem, 0, bytes);
                bufs[i].mem = mem;
                bufs[i].length = bytes;
                bufs[i].queued = 0;
                bufs[i].ready = 0;
            }
            nbuf = (int)count;
            r->count = count;
            r->capabilities = 0;
            return 0;
        }
        case _IOC_NR(VIDIOC_QUERYBUF):
        case _IOC_NR(VIDIOC_QBUF):
        case _IOC_NR(VIDIOC_DQBUF): {
            struct v4l2_buffer *b = arg;
            if (b->type != V4L2_BUF_TYPE_VIDEO_CAPTURE || b->memory != V4L2_MEMORY_MMAP ||
                b->index >= (uint32_t)nbuf) {
                errno = EINVAL;
                return -1;
            }
            struct buf *slot = &bufs[b->index];
            if (nr == _IOC_NR(VIDIOC_QUERYBUF)) {
                memset(b, 0, sizeof *b);
                b->index = slot - bufs;
                b->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                b->memory = V4L2_MEMORY_MMAP;
                b->length = (uint32_t)slot->length;
                b->m.offset = b->index * (uint32_t)slot->length;
                return 0;
            }
            if (nr == _IOC_NR(VIDIOC_QBUF)) {
                slot->queued = 1;
                if (streaming) {
                    slot->ready = 1;
                    wake();
                }
                b->flags |= V4L2_BUF_FLAG_QUEUED | V4L2_BUF_FLAG_MAPPED;
                return 0;
            }
            for (int i = 0; i < nbuf; i++) {
                if (!bufs[i].ready)
                    continue;
                bufs[i].ready = 0;
                b->index = (uint32_t)i;
                b->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                b->memory = V4L2_MEMORY_MMAP;
                b->field = V4L2_FIELD_NONE;
                b->length = (uint32_t)bufs[i].length;
                b->m.offset = b->index * b->length;
                b->sequence = sequence++;
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                b->timestamp.tv_sec = ts.tv_sec;
                b->timestamp.tv_usec = ts.tv_nsec / 1000;
                b->flags = V4L2_BUF_FLAG_MAPPED | V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
                /* v4l2src treats V4L2_BUF_FLAG_LAST as a driver bug, not EOS.
                 * A capture node keeps producing; the caller stops the live app. */
                fill_yuyv(bufs[i].mem, sequence);
                b->bytesused = (uint32_t)frame_bytes();
                uint64_t junk;
                ssize_t rd = read(efd, &junk, sizeof junk);
                (void)rd;
                for (int j = 0; j < nbuf; j++) {
                    if (bufs[j].ready) {
                        wake();
                        break;
                    }
                }
                return 0;
            }
            errno = EAGAIN;
            return -1;
        }
        case _IOC_NR(VIDIOC_STREAMON):
            if (*(int *)arg != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                errno = EINVAL;
                return -1;
            }
            streaming = 1;
            for (int i = 0; i < nbuf; i++) {
                if (bufs[i].queued) {
                    bufs[i].ready = 1;
                    wake();
                }
            }
            return 0;
        case _IOC_NR(VIDIOC_STREAMOFF):
            streaming = 0;
            for (int i = 0; i < nbuf; i++) {
                bufs[i].queued = 0;
                bufs[i].ready = 0;
            }
            return 0;
        case _IOC_NR(VIDIOC_QUERYCTRL):
        case _IOC_NR(VIDIOC_ENUMSTD):
        case _IOC_NR(VIDIOC_G_STD):
            errno = EINVAL;
            return -1;
        default:
            errno = ENOTTY;
            return -1;
    }
}

int open64(const char *path, int flags, ...)
{
    pthread_once(&once, resolve);
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (is_device(path)) {
        pthread_mutex_lock(&lock);
        if (efd < 0)
            efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        int fd = efd;
        if (fd >= 0)
            track(fd);
        pthread_mutex_unlock(&lock);
        return fd;
    }
    return real_open64(path, flags, mode);
}

int stat64(const char *path, struct stat64 *st)
{
    pthread_once(&once, resolve);
    if (is_device(path)) {
        memset(st, 0, sizeof *st);
        st->st_mode = S_IFCHR | 0666;
        st->st_nlink = 1;
        st->st_rdev = makedev(81, 0);
        return 0;
    }
    return real_stat64(path, st);
}

int ioctl(int fd, unsigned long request, void *arg)
{
    pthread_once(&once, resolve);
    pthread_mutex_lock(&lock);
    int ours = is_tracked(fd);
    int rc = 0;
    if (ours)
        rc = handle_ioctl(request, arg);
    pthread_mutex_unlock(&lock);
    if (ours)
        return rc;
    return real_ioctl(fd, request, arg);
}

int close(int fd)
{
    pthread_once(&once, resolve);
    pthread_mutex_lock(&lock);
    int ours = is_tracked(fd);
    if (ours)
        untrack(fd);
    pthread_mutex_unlock(&lock);
    if (ours)
        return 0;
    return real_close(fd);
}

int dup(int fd)
{
    pthread_once(&once, resolve);
    int rc = real_dup(fd);
    if (rc >= 0) {
        pthread_mutex_lock(&lock);
        if (is_tracked(fd))
            track(rc);
        pthread_mutex_unlock(&lock);
    }
    return rc;
}

void *mmap64(void *addr, size_t length, int prot, int flags, int fd, off64_t offset)
{
    pthread_once(&once, resolve);
    pthread_mutex_lock(&lock);
    int ours = is_tracked(fd);
    void *mem = MAP_FAILED;
    if (ours) {
        for (int i = 0; i < nbuf; i++) {
            off64_t at = (off64_t)i * (off64_t)bufs[i].length;
            if (at == offset && length <= bufs[i].length) {
                mem = bufs[i].mem;
                break;
            }
        }
        if (mem == MAP_FAILED)
            errno = EINVAL;
    }
    pthread_mutex_unlock(&lock);
    if (ours)
        return mem;
    return real_mmap64(addr, length, prot, flags, fd, offset);
}

int munmap(void *addr, size_t length)
{
    pthread_once(&once, resolve);
    pthread_mutex_lock(&lock);
    for (int i = 0; i < nbuf; i++) {
        if (bufs[i].mem == addr) {
            pthread_mutex_unlock(&lock);
            (void)length;
            return 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return real_munmap(addr, length);
}
