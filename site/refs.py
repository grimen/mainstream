"""Reference links for technical terms on the mainstream website.

Each entry: (term, url). A term is matched as a whole word, case-sensitive,
longest terms first, so "NVIDIA DeepStream" wins over "NVIDIA".
Prefer the project's own documentation; fall back to the original paper or
a neutral overview when there is no official page.
Used by link_refs.py.
"""

DS91 = "https://archive.docs.nvidia.com/metropolis/deepstream/9.1"  # mainstream targets DeepStream 9.1
DS = DS91 + "/text"
DS_GH = "https://github.com/NVIDIA/DeepStream/blob/HEAD"

REFS = [
    # --- NVIDIA DeepStream and its parts ---
    ("NVIDIA DeepStream", "https://github.com/NVIDIA/DeepStream"),
    ("DeepStream", f"{DS91}/index.html"),
    ("deepstream_python_apps", "https://github.com/NVIDIA-AI-IOT/deepstream_python_apps"),
    ("yolo_deepstream", "https://github.com/NVIDIA-AI-IOT/yolo_deepstream"),
    ("deepstream-app", f"{DS}/DS_ref_app_deepstream.html"),
    ("pyds", "https://github.com/NVIDIA-AI-IOT/deepstream_python_apps/tree/master/bindings"),
    ("Service Maker", f"{DS}/DS_service_maker_intro.html"),
    ("NvBufSurface", f"{DS_GH}/includes/nvbufsurface.h"),
    ("NvDs metadata", f"{DS}/DS_plugin_metadata.html"),
    ("NvMOT", f"{DS_GH}/includes/nvdstracker.h"),
    ("NvDCF", f"{DS}/DS_plugin_gst-nvtracker.html"),
    ("MaskTracker", f"{DS}/DS_plugin_gst-nvtracker.html"),
    ("nvinfer", f"{DS}/DS_plugin_gst-nvinfer.html"),
    ("nvstreammux", f"{DS}/DS_plugin_gst-nvstreammux.html"),
    ("nvtracker", f"{DS}/DS_plugin_gst-nvtracker.html"),
    ("nvvideoconvert", f"{DS}/DS_plugin_gst-nvvideoconvert.html"),
    ("nvdsosd", f"{DS}/DS_plugin_gst-nvdsosd.html"),
    ("nvv4l2decoder", f"{DS}/DS_plugin_gst-nvvideo4linux2.html"),
    ("nvv4l2h264enc", f"{DS}/DS_plugin_gst-nvvideo4linux2.html"),
    ("nvmultistreamtiler", f"{DS}/DS_plugin_gst-nvmultistreamtiler.html"),
    ("nvdsanalytics", f"{DS}/DS_plugin_gst-nvdsanalytics.html"),
    ("nvmsgbroker", f"{DS}/DS_plugin_gst-nvmsgbroker.html"),
    # --- NVIDIA stack ---
    ("CUDA", "https://developer.nvidia.com/cuda/toolkit"),
    ("RTX 4060 Laptop", "https://www.nvidia.com/en-us/geforce/laptops/40-series/"),
    ("TensorRT", "https://developer.nvidia.com/tensorrt"),
    ("Triton", f"{DS}/DS_plugin_gst-nvinferserver.html"),
    ("NVDEC", "https://developer.nvidia.com/video-codec-sdk"),
    ("NVENC", "https://developer.nvidia.com/video-codec-sdk"),
    ("NVIDIA", "https://www.nvidia.com/"),
    # --- AMD stack ---
    ("ROCm", "https://rocm.docs.amd.com/"),
    ("HIP", "https://rocm.docs.amd.com/projects/HIP/en/latest/"),
    ("MIGraphX", "https://rocm.docs.amd.com/projects/AMDMIGraphX/en/latest/"),
    ("hipify", "https://github.com/ROCm/HIPIFY"),
    ("VCN", "https://en.wikipedia.org/wiki/Video_Core_Next"),
    ("RX 7900 XT", "https://www.amd.com/en/products/graphics/desktops/radeon/7000-series/amd-radeon-rx-7900xt.html"),
    ("Instinct", "https://www.amd.com/en/products/accelerators/instinct.html"),
    ("RDNA3", "https://en.wikipedia.org/wiki/RDNA_3"),
    ("RDNA4", "https://en.wikipedia.org/wiki/RDNA_4"),
    ("gfx1100", "https://llvm.org/docs/AMDGPUUsage.html#processors"),
    ("Radeon 780M", "https://www.amd.com/en/products/processors/laptop/ryzen/8000-series/amd-ryzen-9-8945hs.html"),
    ("gfx1103", "https://llvm.org/docs/AMDGPUUsage.html#processors"),
    ("UM890 Pro", "https://www.minisforum.com/products/minisforum-um890-pro"),
    ("AMD", "https://www.amd.com/en/products/graphics/desktops/radeon.html"),
    # --- Intel stack ---
    ("OpenVINO", "https://docs.openvino.ai/"),
    ("Level Zero", "https://oneapi-src.github.io/level-zero-spec/"),
    ("SYCL", "https://www.khronos.org/sycl/"),
    ("Arc", "https://www.intel.com/content/www/us/en/products/details/discrete-gpus/arc.html"),
    ("Intel", "https://www.intel.com/content/www/us/en/products/details/discrete-gpus/arc.html"),
    # --- shared open stack ---
    ("VA-API", "https://github.com/intel/libva"),
    ("libva", "https://github.com/intel/libva"),
    ("DMABUF", "https://docs.kernel.org/driver-api/dma-buf.html"),
    ("Mesa", "https://www.mesa3d.org/"),
    ("GStreamer", "https://gstreamer.freedesktop.org/"),
    ("gst-libav", "https://gstreamer.freedesktop.org/modules/gst-libav.html"),
    ("ONNX", "https://onnx.ai/"),
    ("CuPy", "https://docs.cupy.dev/en/stable/install.html#using-cupy-on-amd-gpu-experimental"),
    ("ZLUDA", "https://github.com/vosen/ZLUDA"),
    ("Savant", "https://github.com/insight-platform/Savant"),
    ("CTest", "https://cmake.org/cmake/help/latest/manual/ctest.1.html"),
    ("just", "https://just.systems/"),
    ("Apache-2.0", "https://www.apache.org/licenses/LICENSE-2.0"),
    # --- trackers and models ---
    ("IOU", "https://ieeexplore.ieee.org/document/8078516"),
    ("SORT", "https://arxiv.org/abs/1602.00763"),
    ("ByteTrack", "https://arxiv.org/abs/2110.06864"),
    ("YOLOv4", "https://arxiv.org/abs/2004.10934"),
]
