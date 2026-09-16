# nvvideo4linux2 element properties

> **Source & attribution:** tables extracted 2026-09-16 from NVIDIA's public
> DeepStream 9.1 plugin guide
> (https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvvideo4linux2.html).
> Property names/values are functional API facts; presentation © NVIDIA —
> verify license terms (repo docs are CC-BY-4.0) before redistributing this
> file outside this repository. Counsel question L3-Q4.

Property | Meaning | Type and Range | Example/Notes
capture-io-mode | Capture I/O mode (matches src pad)
(0): auto             - GST_V4L2_IO_AUTO
(2): mmap      | On dGPU:
Enum “GstNvV4l2IOMode”
On Jetson:
Enum “GstNvV4l2DecCaptureIOMode” | Default: 0
cudadec-memtype | Memory type for CUDA decoder buffers.
(0): memtype_device   - Memory type Device
(1): memt | Enum “CudaDecMemType” | Default: 2
disable-dpb | Set to disable DPB buffer for low latency | Boolean | Default: false
drop-frame-interval | Interval to drop the frames, e.g. a value of 5 means the decoder outputs every fifth frame | Integer,
1 to 30 | Default: 0
gpu-id | Device ID of GPU to use for decoding. | Integer | Default:0
low-latency-mode | Set low latency mode for bitstreams having I and IPPP frames with no B frames | Boolean | Default: false
num-extra-surfaces | Number of surfaces in addition to min decode surfaces given by the V4L2 driver. | Integer, 1 to 24 | Default: 0
output-io-mode | Output side I/O mode (matches sink pad)
On dGPU:
(0): auto             - GST_V4L2_IO_AUTO
 | On dGPU:
Enum “GstNvV4l2IOMode”
On Jetson:
Enum “GstNvV4l2DecOutputIOMode” | Default: 0, “auto”
Property | Meaning | Type and Range | Example/Notes
aq | Enable spatial AQ and set its strength | Unsigned Integer, 0-15 | Default: 0, “auto”
bitrate | Sets bitrate for encoding, in bits/seconds. | Unsigned Integer | Default: 4000000
capture-io-mode | Capture I/O mode (matches src pad)
(0): auto - GST_V4L2_IO_AUTO
(2): mmap - GST_V4L2_IO_MM | Enum “GstNvV4l2IOMode” | Default: 0, “auto”
control-rate | Sets rate control mode for v4l2 encoding
(0): variable_bitrate - GST_V4L2_VIDENC_VARIABLE_ | Enum “GstV4l2VideoEncRateControlType” | Default: 1, “constant_bitrate”
enable-lossless | Enable lossless encoding for YUV444 | Boolean | Default: false
EnableMVBufferMeta | Enable Motion Vector Meta data for encoding | Boolean | Default: false
EnableTwopassCBR | Enable two pass CBR while encoding | Boolean | Default: false
gpu-id | Device ID of GPU to used. | Unsigned Integer | Default:0
iframeinterval | Sets encoding intra-frame occurrence frequency. | Unsigned Integer | Default: 30
insert-sps-pps | Insert H.264 SPS, PPS at every IDR frame | Boolean | Default: false
maxbitrate | Set maxbitrate for v4l2 encoder. This mode is specified by setting rateControlMode to VBR | Unsigned Integer | Default: 0
maxperf-enable | Enable or Disable Max Performance mode | Boolean | Default: false
MeasureEncoderLatency | Enable Measure Encoder latency Per Frame | Boolean | Default: false
output-io-mode | Sets output side I/O mode (matches sink pad)
(0): auto - GST_V4L2_IO_AUTO
(2): mmap - GST_ | Enum “GstNvV4l2IOMode” | Default: 0, “auto”
peak-bitrate | Peak bitrate in variable control-rate. The value must be >= bitrate (1.2*bitrate) is set b | Unsigned Integer | Default: 0
preset-level | HW preset level for encoder.
(0): DisablePreset    - Disable HW-Preset
(1): UltraFastPrese | Enum “GstV4L2VideoEncHwPreset” | Default: 1, “UltraFastPreset”
Profile | H.264/H.265 encoder profile.
For H.264:
(0): Baseline         - GST_V4L2_H264_VIDENC_BASEL | Enum “GstV4l2VideoEncProfileType” | For H.264:
Default: 0 (Baseline)
For H.265:
Default: 0 (Main)
Property | Meaning | Type and Range | Example/Notes
ratecontrol-enable | Enable or Disable rate control mode | Boolean | Default: true
