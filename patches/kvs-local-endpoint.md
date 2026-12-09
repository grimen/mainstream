# Issue 894 — KVS control-plane endpoint

`examples/savant/libs/pykvssdk/pykvssdk/kvs_wrapper.cpp` carries an in-file change notice. The adapter passes the producer SDK's existing `CONTROL_PLANE_URI` environment setting through to `KinesisVideoProducer::createSync`. An unset variable preserves the AWS endpoint behavior. This is a generic adapter configuration feature used to run the unmodified Kinesis sample against the local KVS simulator; it does not replace the model, adapter logic, or media path.

`frame_buffer.cpp` also carries a change notice fixing a double free in `FrameBuffer::clear()`: the `VideoFrame` destructor releases `frameData`, so the outer loop deletes only the wrapper. `tests/apps/kvs_local/test_frame_buffer.cpp` reproduces the original abort and verifies the fix.
