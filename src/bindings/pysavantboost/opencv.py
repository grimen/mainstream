# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from types import SimpleNamespace

import cupy as cp
import cv2
import numpy as np

_CHANNEL_SHIFT = 5 if cv2.CV_8UC4 == 96 else 3

_DEPTHS = {
    0: np.uint8,
    1: np.int8,
    2: np.uint16,
    3: np.int16,
    4: np.int32,
    5: np.float32,
    6: np.float64,
}


def _array(value):
    return value.array if isinstance(value, GpuMat) else cp.asarray(value)


def _sync(stream):
    if stream is not None:
        if hasattr(stream, "waitForCompletion"):
            stream.waitForCompletion()
        else:
            stream.synchronize()


class Stream:
    def __init__(self):
        self._stream = cp.cuda.Stream()

    def waitForCompletion(self):
        self._stream.synchronize()


class GpuMat:
    def __init__(self, *args, **kwargs):
        self.array = None
        if len(args) == 1 and isinstance(args[0], GpuMat):
            self.array = args[0].array
        elif len(args) == 1 and isinstance(args[0], (np.ndarray, cp.ndarray)):
            self.array = cp.asarray(args[0])
        elif len(args) == 2 and isinstance(args[0], GpuMat):
            left, top, width, height = args[1]
            self.array = args[0].array[top : top + height, left : left + width]
        elif len(args) == 2 and isinstance(args[0], (tuple, list)):
            (width, height), mat_type = args
            self.array = self._allocate(width, height, mat_type, kwargs.get("s"))
        elif len(args) == 3:
            rows, cols, mat_type = args
            self.array = self._allocate(cols, rows, mat_type, kwargs.get("s"))
        elif "size" in kwargs:
            (width, height) = kwargs["size"]
            self.array = self._allocate(width, height, kwargs["type"], kwargs.get("s"))
        elif "rows" in kwargs:
            self.array = self._allocate(
                kwargs["cols"], kwargs["rows"], kwargs["type"], kwargs.get("s")
            )
        else:
            raise TypeError(f"unsupported GpuMat arguments: {args!r} {kwargs!r}")

    @staticmethod
    def _allocate(width, height, mat_type, fill=None):
        depth = mat_type & 7
        channels = (mat_type >> _CHANNEL_SHIFT) + 1
        if depth not in _DEPTHS:
            raise ValueError(f"unsupported OpenCV depth {depth}")
        shape = (height, width) if channels == 1 else (height, width, channels)
        array = cp.empty(shape, dtype=_DEPTHS[depth])
        if fill is not None:
            array.fill(fill)
        return array

    @classmethod
    def from_pointer(cls, rows, cols, mat_type, address, step=None):
        depth = mat_type & 7
        shift = 3 if _CHANNEL_SHIFT == 5 and 8 <= mat_type < 32 else _CHANNEL_SHIFT
        channels = (mat_type >> shift) + 1
        dtype = _DEPTHS[depth]
        shape = (rows, cols) if channels == 1 else (rows, cols, channels)
        strides = (
            (step, dtype().itemsize)
            if channels == 1
            else (
                step,
                channels * dtype().itemsize,
                dtype().itemsize,
            )
        )
        if step is None:
            strides = None
            step = cols * channels * dtype().itemsize
        memory = cp.cuda.UnownedMemory(address, step * rows, None)
        pointer = cp.cuda.MemoryPointer(memory, 0)
        instance = cls.__new__(cls)
        instance.array = cp.ndarray(shape, dtype=dtype, memptr=pointer, strides=strides)
        return instance

    def size(self):
        return self.array.shape[1], self.array.shape[0]

    def type(self):
        depth = {dtype: code for code, dtype in _DEPTHS.items()}[self.array.dtype.type]
        return depth + ((self.channels() - 1) << _CHANNEL_SHIFT)

    def depth(self):
        return self.type() & 7

    def channels(self):
        return self.array.shape[2] if self.array.ndim == 3 else 1

    @property
    def rows(self):
        return self.array.shape[0]

    @property
    def cols(self):
        return self.array.shape[1]

    @property
    def step(self):
        return self.array.strides[0]

    def elemSize(self):
        return self.channels() * self.elemSize1()

    def elemSize1(self):
        return self.array.dtype.itemsize

    def cudaPtr(self):
        return self.array.data.ptr

    def rowRange(self, start, end):
        return GpuMat(self, (0, start, self.cols, end - start))

    def colRange(self, start, end):
        return GpuMat(self, (start, 0, end - start, self.rows))

    def setTo(self, value, stream=None):
        self.array[:] = cp.asarray(value)
        _sync(stream)

    def upload(self, value, stream=None):
        self.array[:] = cp.asarray(value)
        _sync(stream)

    def download(self):
        return cp.asnumpy(self.array)

    def get(self):
        return self.download()

    def clone(self):
        instance = self.__class__.__new__(self.__class__)
        instance.array = self.array.copy()
        return instance

    def copyTo(self, *args, stream=None, dst=None):
        positional = list(args)
        if positional and isinstance(positional[-1], Stream):
            stream = positional.pop()
        if positional and dst is None:
            dst = positional.pop(0)
        if dst is not None and isinstance(dst, GpuMat) and dst.channels() == 1:
            output = GpuMat(size=self.size(), type=self.type(), s=0)
            mask = dst.array != 0
            if self.array.ndim == 3:
                mask = mask[..., None]
            output.array[:] = cp.where(mask, self.array, 0)
            _sync(stream)
            return output
        if dst is None:
            dst = GpuMat(size=self.size(), type=self.type())
        dst.array[:] = self.array
        _sync(stream)
        return dst


class Filter:
    pass


class GaussianFilter(Filter):
    def __init__(self, kernel, sigma_x, sigma_y):
        self.kernel = kernel
        self.sigma_x = sigma_x
        self.sigma_y = sigma_y

    def apply(self, src, dst, stream=None):
        dst.array[:] = cp.asarray(
            cv2.GaussianBlur(src.download(), self.kernel, self.sigma_x, self.sigma_y)
        )
        _sync(stream)


class BackgroundSubtractorMOG2:
    def __init__(self):
        self._model = cv2.createBackgroundSubtractorMOG2()

    def apply(self, src, learning_rate=-1, stream=None):
        mask = self._model.apply(src.download(), learningRate=learning_rate)
        _sync(stream)
        return GpuMat(mask)


def create_gaussian_filter(_src_type, _dst_type, kernel, sigma_x, sigma_y=0):
    return GaussianFilter(kernel, sigma_x, sigma_y)


def resize(src, dsize=None, dst=None, interpolation=cv2.INTER_LINEAR, stream=None, **kwargs):
    if dsize is None:
        dsize = kwargs["dsize"]
    if dst is None:
        dst = kwargs.get("dst")
    result = cv2.resize(src.download(), dsize, interpolation=interpolation)
    if dst is None:
        dst = GpuMat(result)
    else:
        dst.array[:] = cp.asarray(result)
    _sync(stream)
    return dst


def warp_affine(src, matrix=None, dsize=None, stream=None, **kwargs):
    if matrix is None:
        matrix = kwargs.pop("M", None)
    result = cv2.warpAffine(src.download(), matrix, dsize, **kwargs)
    _sync(stream)
    return GpuMat(result)


def alpha_comp(src, dst, _alpha_op, dst_out=None, stream=None):
    if dst_out is None:
        dst_out = dst
    foreground = src.array.astype(cp.float32)
    background = dst.array.astype(cp.float32)
    alpha = foreground[..., 3:4] / 255.0
    background_alpha = background[..., 3:4] / 255.0
    output_alpha = alpha + background_alpha * (1.0 - alpha)
    dst_out.array[:] = (
        cp.concatenate(
            (
                foreground[..., :3] + background[..., :3] * (1.0 - alpha),
                output_alpha * 255.0,
            ),
            axis=2,
        )
        .clip(0, 255)
        .astype(cp.uint8)
    )
    _sync(stream)


def install():
    cuda = SimpleNamespace(
        GpuMat=GpuMat,
        Stream=Stream,
        Stream_Null=lambda: cp.cuda.Stream.null,
        Filter=Filter,
        ALPHA_OVER=0,
        ALPHA_IN=1,
        ALPHA_OUT=2,
        ALPHA_OVER_PREMUL=3,
        createGaussianFilter=create_gaussian_filter,
        createBackgroundSubtractorMOG2=BackgroundSubtractorMOG2,
        createGpuMatFromCudaMemory=lambda shape, mat_type, address: GpuMat.from_pointer(
            shape[1], shape[0], mat_type, address
        ),
        resize=resize,
        warpAffine=warp_affine,
        alphaComp=alpha_comp,
    )
    savant = SimpleNamespace(createGpuMat=GpuMat.from_pointer)
    cv2.cuda = cuda
    cv2.cuda_GpuMat = GpuMat
    cv2.savant = savant
