# SPDX-License-Identifier: Apache-2.0
import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from inventory import ROOT, generate


class InventoryTests(unittest.TestCase):
    def test_public_cpu_contract_families_are_inventoried(self):
        rows = {r["id"]: r for r in generate()["interfaces"]}
        for name in (
            "nvds_meta::nvds_create_audio_batch_meta",
            "nvds_meta::nvds_copy_audio_frame_meta",
            "gst_helper::gst_nvevent_new_pad_added",
            "gst_helper::gst_nvquery_batch_size_new",
            "nvdsgst_meta::gst_buffer_add_nvds_meta",
            "gstnvdsseimeta::gst_video_sei_meta_api_get_type",
            "gstnvdsseimeta::gst_buffer_add_video_sei_meta",
        ):
            with self.subTest(name=name):
                self.assertEqual(rows[name]["scope"], "cpu")

    def test_sei_add_get_follow_the_sdk_declared_cpp_abi(self):
        # Independent oracle: compile the public header with our own C++
        # compiler and read the link names from that object with nm. No
        # vendor binary is involved.
        tools = [shutil.which(tool) for tool in ("c++", "nm", "pkg-config")]
        if not all(tools):
            self.skipTest("c++, nm or pkg-config unavailable")
        flags = subprocess.run(
            ["pkg-config", "--cflags", "gstreamer-1.0"], capture_output=True, text=True
        )
        if flags.returncode:
            self.skipTest("gstreamer-1.0 development files unavailable")
        names = ("gst_buffer_add_video_sei_meta", "gst_buffer_get_video_sei_meta")
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp, "sei_names.cpp")
            source.write_text(
                '#include "gstnvdsseimeta.h"\n'
                "void *sei_refs[] = {" + ", ".join(f"(void *)&{name}" for name in names) + "};\n"
            )
            obj = Path(temp, "sei_names.o")
            subprocess.run(
                [
                    "c++",
                    "-std=c++17",
                    "-c",
                    str(source),
                    "-o",
                    str(obj),
                    "-I",
                    str(ROOT / "includes"),
                ]
                + flags.stdout.split(),
                check=True,
            )
            undefined = subprocess.run(
                ["nm", "-u", str(obj)], capture_output=True, text=True, check=True
            ).stdout.split()
        rows = {r["id"]: r for r in generate()["interfaces"]}
        for name in names:
            with self.subTest(name=name):
                emitted = [symbol for symbol in undefined if name in symbol]
                self.assertEqual(len(emitted), 1, undefined)
                self.assertNotEqual(emitted[0], name, "header declares C++ linkage")
                self.assertEqual(rows["gstnvdsseimeta::" + name]["abi_symbol"], emitted[0])

    def test_hardware_mapping_and_cache_sync_are_not_host_memory_workloads(self):
        rows = {r["id"]: r for r in generate()["interfaces"]}
        for name in (
            "NvBufSurfaceMap",
            "NvBufSurfaceUnMap",
            "NvBufSurfaceSyncForCpu",
            "NvBufSurfaceSyncForDevice",
            "NvBufSurfaceSyncGpuL2CacheForDevice",
        ):
            self.assertEqual(rows["nvbufsurface::" + name]["scope"], "gpu")

    def test_device_bound_interfaces_are_not_cpu_workloads(self):
        # DECISION-CPU-REFERENCE-PRECONDITIONS.md section 3: the object
        # encoder takes a GPU id (Apache deepstream_test4_app.c:985-988) and
        # NvDCF context/work methods run on the compute target that
        # NvMOT_Query reports (nvdstracker.h computeConfig).
        rows = {r["id"]: r for r in generate()["interfaces"]}
        for name in (
            "nvds_obj_enc_create_context",
            "nvds_obj_enc_destroy_context",
            "nvds_obj_enc_process",
            "nvds_obj_enc_finish",
        ):
            self.assertEqual(rows["nvds_batch_jpegenc::" + name]["scope"], "gpu")
        for name in (
            "NvMOT_Init",
            "NvMOT_DeInit",
            "NvMOT_Process",
            "NvMOT_RemoveStreams",
            "NvMOT_RetrieveMiscData",
            "NvMOT_UpdateParams",
        ):
            self.assertEqual(rows["nvmot_nvdcf::" + name]["scope"], "gpu")
        self.assertEqual(rows["nvmot_nvdcf::NvMOT_Query"]["scope"], "cpu")
        self.assertEqual(rows["nvmot_iou::NvMOT_Process"]["scope"], "cpu")

    def test_interfaces_without_a_valid_reference_are_listed_with_a_reason(self):
        # DECISION-CPU-REFERENCE-PRECONDITIONS.md section 4.
        rows = {r["id"]: r for r in generate()["interfaces"]}
        expected = {
            "nvds_meta::nvds_remove_user_meta_from_roi",
            "nvbufsurface::NvBufSurface2Raw",
            "nvbufsurface::Raw2NvBufSurface",
            "gst_helper::gst_nvquery_text_embedding_parse",
            "gst_helper::gst_nvquery_text_embedding_parse_request",
            "nvds_yml_parser::nvds_parse_alsasrc",
        }
        listed = {i for i, r in rows.items() if r["scope"] == "no_reference"}
        self.assertEqual(listed, expected)
        for name in expected:
            self.assertTrue(rows[name].get("reason"), name)

    def test_ids_are_unique_and_checked_in_inventory_matches_sources(self):
        generated = generate()
        ids = [r["id"] for r in generated["interfaces"]]
        self.assertEqual(len(ids), len(set(ids)))
        self.assertEqual(
            json.loads(Path(__file__).with_name("inventory.json").read_text()), generated
        )


if __name__ == "__main__":
    unittest.main()
