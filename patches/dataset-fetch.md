# Sample datasets are downloaded, not stored

Two NVIDIA sample datasets are no longer in this repository:

| Path | Size | SHA-256 |
| --- | --- | --- |
| `src/apps/reference_apps/deepstream-tracker-3d-multi-view/assets/datasets.zip` | 169 MB | `c5f84916042e7bf3126ebdc958b24f1f4824a09a99ea50428bef3963ed2a60aa` |
| `src/apps/sample_apps/deepstream-3d-lidar-sensor-fusion/data/nuscene.tar.gz` | 52 MB | `1aad08a23b7e90f3ca625258526321aaa92032e22c7af6712819311cb8bca344` |

`scripts/fetch-datasets.sh` downloads them from a pinned commit of NVIDIA's public
DeepStream repository, checks the SHA-256, and writes them to the same paths.

Upstream files changed, each with an in-file notice:

- `src/apps/reference_apps/deepstream-tracker-3d-multi-view/scripts/setup_prerequisites.sh`:
  downloads the archive before extracting it.
- `src/apps/reference_apps/deepstream-tracker-3d-multi-view/docs/manual-setup.md`: step 3.
- `src/apps/sample_apps/deepstream-3d-lidar-sensor-fusion/README`: section 3.2.
- `src/apps/sample_apps/deepstream-3d-lidar-sensor-fusion/bevfusion/docker_run_ds3d_sensor_fusion_bevfusion_pipeline.sh`:
  downloads the archive before extracting it.
- `skills/deepstream-run-mv3dt/references/setup.md`: troubleshooting and preflight text.

The Git LFS rules in the two upstream `.gitattributes` files stay, so an upstream
sync cannot add the archives as plain Git blobs.

Owner: A8. Reason: they were half of the Git LFS download of every clone, and the
nuScenes subset is licensed for non-commercial use only (CC BY-NC-SA 4.0).
