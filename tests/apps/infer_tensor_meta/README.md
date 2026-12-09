# Infer tensor meta CPU-side acceptance draft

This local target compiles the **unchanged** `deepstream_infer_tensor_meta_test.cpp` and unchanged upstream ResNet parser. A linker wrap adds a read-only probe immediately after the sample's tiler sink probe. The observer records output layer names/dimensions and the app-attached object/classifier metadata. `check_capture.py` requires PGIE frame tensor metadata, both SGIE object tensor sets, nonzero parser objects, both SGIE labels, and EOS. The contract tests prove that EOS alone, missing classifier metadata, zero objects, and wrong dimensions fail.

The sample's comment mentions three SGIEs, but its actual graph creates **two** (`sgie1` and `sgie2`): three inference stages total. Existing nvinfer and deepstream-test2 coverage does not run this named sample or assert its parser output.

`manifest.json` pins the clip SHA-256 and the open stand-in SHA-256 values. Layer names and dims are the predeclared contract (`output_cov/Sigmoid:0` `[4, 34, 60]`, `output_bbox/BiasAdd:0` `[16, 34, 60]`, and both `predictions/Softmax:0` tensors). The stand-ins are not TrafficCamNet, VehicleMakeNet, or VehicleTypeNet. Numeric tolerance is recorded, but the required assertions are structural. The JSON capture fixture is a contract-example transcript for checker mutation tests, not runtime evidence.

`add_subdirectory(apps/infer_tensor_meta)` registers the CPU contract. `INFER_TENSOR_META_ENABLE_AMD` registers `infer_tensor_meta_acceptance`. That test has no skip path. The compile-only CUDA shim is used only when the AMD flag is off, and its binary name is refused by the acceptance runner.

## AMD acceptance

Host configure with `-DINFER_TENSOR_META_ENABLE_AMD=ON`, then:

```sh
ctest --test-dir build/host -R '^infer_tensor_meta_acceptance$' --output-on-failure -j1
```

The runner checks the pinned clip and stand-in hashes, refuses a busy KFD or the wrong GPU, and launches the unmodified app. Committed configs stay unmodified.
