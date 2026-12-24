# Changelog

## 1.0.0 (2026-12-24)


### Features

* add AMD packaging and release automation ([#961](https://github.com/grimen/mainstream/issues/961)) ([818e237](https://github.com/grimen/mainstream/commit/818e237acebd84f4933e852ca86fff439cc8fbb2)), closes [#55](https://github.com/grimen/mainstream/issues/55)
* **nvdspostprocess:** complete portable tensor parsing parity ([9d5fad5](https://github.com/grimen/mainstream/commit/9d5fad5cf786d3414c99c6bee66e2c195d25bb39))
* **nvinfer:** on-the-fly model update and Service Maker plugin parity ([#1258](https://github.com/grimen/mainstream/issues/1258)) ([ae78e4f](https://github.com/grimen/mainstream/commit/ae78e4fbb612fafa3f9f05e454c605970f25f30c))
* **packet-444:** run seven C++ Service Maker samples ([0d91d3d](https://github.com/grimen/mainstream/commit/0d91d3d15d087dd423c70071805fe5cf296a4ecb))
* **site,parity:** port [#960](https://github.com/grimen/mainstream/issues/960) how-it's-possible diagrams & map deepstream-3d-lidar-sensor-fusion ([#1261](https://github.com/grimen/mainstream/issues/1261)) ([e2fe3b4](https://github.com/grimen/mainstream/commit/e2fe3b429ca6ff21795ca0f4a5a387592a1341ba))
* **site:** add per-module/feature/app coverage matrix and AMD eGPU FPS ([#1257](https://github.com/grimen/mainstream/issues/1257)) ([7edca01](https://github.com/grimen/mainstream/commit/7edca01b794725434ce9ec8556a46e078f64a831))
* **tools:** add clean-room AMD PipeTuner pipeline parameter tuner and CTest ([#1260](https://github.com/grimen/mainstream/issues/1260)) ([4187fff](https://github.com/grimen/mainstream/commit/4187fff6658fd30d7658b75ebc51495227b305a8))
* **tools:** add Tier 3 AMD companion tools, MCP server, accuracy eval, and coding agent CTests ([#1259](https://github.com/grimen/mainstream/issues/1259)) ([84728e9](https://github.com/grimen/mainstream/commit/84728e95f6d9048ceb7ee1317b8df4c573cb91dc))


### Bug Fixes

* allow explicit CPU NVMM alias for appsrc conversion ([f39917e](https://github.com/grimen/mainstream/commit/f39917e5a61ec620bb8486362afdeb7c33971ffb))
* compile the bodypose payload against the open schema ([#726](https://github.com/grimen/mainstream/issues/726)) ([2dba362](https://github.com/grimen/mainstream/commit/2dba362fff5c37716fc3ee6234c4e8b94c95ced5))
* convert device NV12 directly to packed RGB ([5309875](https://github.com/grimen/mainstream/commit/53098752cdc5292d1f2cc1ffa199f2e66acdeb2e))
* convert device NV12 directly to packed RGB ([bf7c989](https://github.com/grimen/mainstream/commit/bf7c989cd7343f2d15da4189634c41f2d77c7411))
* fail gst_nvquery_stream_caps_parse when no caps were set ([#1023](https://github.com/grimen/mainstream/issues/1023)) ([8af477e](https://github.com/grimen/mainstream/commit/8af477edbeea24c29e787e3d67c07b4635a9822f))
* honor CPU NVMM alias before VA decoder selection ([1dc9366](https://github.com/grimen/mainstream/commit/1dc936650aca4f207b7f6f476415f66f5eb289b9))
* keep multi-source VA decode in VAMemory ([f0785fa](https://github.com/grimen/mainstream/commit/f0785fa634dc5d727d966ed0a92087333f46ce04))
* make Ubuntu CPU acceptance paths portable ([3b38afe](https://github.com/grimen/mainstream/commit/3b38afe15ca10ac200ca45951f3e81fac20451e3))
* **nvdspostprocess:** decode nested preprocessor ROI tensors ([cec8a28](https://github.com/grimen/mainstream/commit/cec8a28d2d957804d9f71e75ea9d55f218f79daf))
* **nvdspostprocess:** honor classifier rows, segmentation config and letterbox ([3c599b9](https://github.com/grimen/mainstream/commit/3c599b95f040be37b91d6aa7cb7ae389ff1f91c0))
* **packaging:** allow submodule-free container builds with MAINSTREAM_BUILD_TESTS=OFF ([#1263](https://github.com/grimen/mainstream/issues/1263)) ([1661742](https://github.com/grimen/mainstream/commit/16617425eeb9317f699b22b82b42c5baee04a25b))
* **packet-444:** cover native sample modes and CI Ninja dependency ([bf3ede1](https://github.com/grimen/mainstream/commit/bf3ede1e2a29c1d0b01d2a1498653c8b870876b8))
* **packet-444:** map event schema types by detector label ([8133efa](https://github.com/grimen/mainstream/commit/8133efa965399d41f1022a2c771a33f8a5fb0f2c))
* **packet-444:** normalize event class labels ([709e02d](https://github.com/grimen/mainstream/commit/709e02d6287dbda8c946b8f74d21a8873903f938))
* **packet-545:** stabilize renderD128 VA-to-HIP app graphs ([91ac62e](https://github.com/grimen/mainstream/commit/91ac62e483a00dead6dc0124696f3a1b3bbd537e))
* parse dimensionless RTSP H.264 before VA decode ([#431](https://github.com/grimen/mainstream/issues/431)) ([#593](https://github.com/grimen/mainstream/issues/593)) ([3b35a2f](https://github.com/grimen/mainstream/commit/3b35a2f3a6c1ebd8251905d90f362b1c91e73200))
* retain copied ROI routing and reject invalid config ([906cd07](https://github.com/grimen/mainstream/commit/906cd07fe5ba7dfe474de186a0ac4cd874dbc7a8))
* stabilize renderD128 VA decode through HIP app graphs ([99b175a](https://github.com/grimen/mainstream/commit/99b175aa82969c6502b9ec883b3b873b8056a1d7))
* **surface:** safely reject caller-owned private mappings ([#709](https://github.com/grimen/mainstream/issues/709)) ([0119fca](https://github.com/grimen/mainstream/commit/0119fca94a04e75daf7ccd7b15bf0bc4861a0282))
* use object-owned ROI identity after metadata copy ([f119542](https://github.com/grimen/mainstream/commit/f119542a24c30863dfaca343821386ab40529c08))
* wait for smart record reset before RTSP source EOS ([ed5f26f](https://github.com/grimen/mainstream/commit/ed5f26fbe17db56f6964f507756a4b5c8eb491d9))


### Performance Improvements

* add audited sustained parity harness and runtime evidence ([#985](https://github.com/grimen/mainstream/issues/985)) ([aeeac4e](https://github.com/grimen/mainstream/commit/aeeac4e5874b71913d18f62e9ae586e28fa69406))
* add bounded function span tracing with depth controls ([#1009](https://github.com/grimen/mainstream/issues/1009)) ([3c899c6](https://github.com/grimen/mainstream/commit/3c899c61db3c315b023d236b7c48a774d5d7ff56))
* add opt-in HIP graph replay with sealed startup admission ([#994](https://github.com/grimen/mainstream/issues/994)) ([fec4ae8](https://github.com/grimen/mainstream/commit/fec4ae850cc0561d83a2d221df3a88285cd9039e))
* avoid N16 32-bit GPU mappings ([#979](https://github.com/grimen/mainstream/issues/979)) ([d91c5cf](https://github.com/grimen/mainstream/commit/d91c5cf1f620b3de0e5991be25a351135977cc9f))
* bound VA and HIP surface reuse ([#972](https://github.com/grimen/mainstream/issues/972)) ([9db177c](https://github.com/grimen/mainstream/commit/9db177c83de18cfd52461d8aeca7c2e5f12a89fc))
* execute primary inference in true batches ([#970](https://github.com/grimen/mainstream/issues/970)) ([f438035](https://github.com/grimen/mainstream/commit/f438035d1aaccc9e95f008409cafc5844ca42cfc))
* fix NVIDIA-referenced CPU interface regressions ([#1014](https://github.com/grimen/mainstream/issues/1014)) ([3c0be8b](https://github.com/grimen/mainstream/commit/3c0be8bdaf4deb27e09654b5d63c7d0810cd1fd3))
* gate CPU interfaces against NVIDIA DeepStream ([#1012](https://github.com/grimen/mainstream/issues/1012)) ([51f1cc1](https://github.com/grimen/mainstream/commit/51f1cc1c473d6a8ea641b749fa44333da8d10edd))
* make 16-source inference progress safely ([#977](https://github.com/grimen/mainstream/issues/977)) ([cbbd388](https://github.com/grimen/mainstream/commit/cbbd388507b351113cc3925f72f0773d05e5acdd))
* move YOLO output decoding to HIP and report sustained provider/pipeline ratios ([#1006](https://github.com/grimen/mainstream/issues/1006)) ([15429df](https://github.com/grimen/mainstream/commit/15429df3a19e0d35be6e92349b59879fb773578f))
* narrow external bbox parser serialization ([#998](https://github.com/grimen/mainstream/issues/998)) ([366e751](https://github.com/grimen/mainstream/commit/366e75104c6bdeab6e90fa42da1f6a547b633c5b))
* overlap primary inference in bounded slots ([#983](https://github.com/grimen/mainstream/issues/983)) ([c7ceeed](https://github.com/grimen/mainstream/commit/c7ceeedeef9caef8a0c1d9b1fe6a08d0f8639634))
* process oversized primary batches in capacity-sized chunks ([#990](https://github.com/grimen/mainstream/issues/990)) ([f73fa92](https://github.com/grimen/mainstream/commit/f73fa9250d52e47f35dd9a6cb2ee03ff1baca4ce))
* remove steady-state provider I/O and IOU mask allocation ([#968](https://github.com/grimen/mainstream/issues/968)) ([eee8ce9](https://github.com/grimen/mainstream/commit/eee8ce9aa122cb486c2564bf4f90e1ec00bf3978))
* retain MIGraphX program buffers and parameter bindings ([#992](https://github.com/grimen/mainstream/issues/992)) ([7141932](https://github.com/grimen/mainstream/commit/714193211b03ee9623873c2e17e1da340b163594))
* reuse pinned primary output staging for actual samples ([#1001](https://github.com/grimen/mainstream/issues/1001)) ([c731d9c](https://github.com/grimen/mainstream/commit/c731d9c52be97b28712390339fd9dc76afb9a8fa))
* reuse VA processing state during decoder linearization ([#987](https://github.com/grimen/mainstream/issues/987)) ([ee7dd37](https://github.com/grimen/mainstream/commit/ee7dd375eb70e308dd50c05e9122c9034a75cb7c))
* scope converter completion and preserve VA producer readiness ([#1005](https://github.com/grimen/mainstream/issues/1005)) ([d14386c](https://github.com/grimen/mainstream/commit/d14386c18232e616387ed808dbdbf22605b17c2f))
* seal inference graph capture before streaming admission ([#997](https://github.com/grimen/mainstream/issues/997)) ([48143f9](https://github.com/grimen/mainstream/commit/48143f976a7a0e164e811b87d4b202837f622654))
* synchronize MIGraphX on its HIP stream ([#1020](https://github.com/grimen/mainstream/issues/1020)) ([b84dd32](https://github.com/grimen/mainstream/commit/b84dd32126d16ad651f2941596a35b73fb5b6e09))
* synchronize mux composition once per batch ([#974](https://github.com/grimen/mainstream/issues/974)) ([1c760e4](https://github.com/grimen/mainstream/commit/1c760e4a1ba140037262348f86c057397da6e800))

## Mainstream releases

release-please maintains this file and the release pull request. No Mainstream
release has been published yet. See `docs/PACKAGING.md` for the release flow.
