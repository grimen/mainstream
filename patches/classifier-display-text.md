# Issue #909: classifier labels in object display text

`src/libs/gstelements/nvinfer/nvinfer_engine.c` now propagates built-in and custom
classifier labels to `NvDsObjectMeta.obj_label` and `text_params.display_text`.
The stock OSD consumes these fields. Previously, classifier metadata existed but
classification, pose, and license-plate results were absent from rendered output.

The same file also carries an in-file change notice pointing here. A contract
test requires the custom classifier result to reach object display text; TAO
acceptance verifies the rendered labels through the unmodified applications.

A classifier with several output layers attaches one label per layer, as DS
`parseAttributesFromSoftmaxLayers` does. The display text joins those labels with
spaces, and `obj_label` takes the first label.
