#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import http.client
import json
import unittest

from kvs_local import KvsLocalServer


class KvsLocalTest(unittest.TestCase):
    def test_control_plane_and_chunked_media_round_trip(self):
        server = KvsLocalServer()
        server.start()
        try:
            connection = http.client.HTTPConnection("127.0.0.1", server.port, timeout=5)

            def call(target, operation, payload):
                connection.request(
                    "POST",
                    target,
                    body=json.dumps(payload),
                    headers={"X-Amz-Target": f"KinesisVideo_20170930.{operation}"},
                )
                response = connection.getresponse()
                body = response.read()
                self.assertEqual(response.status, 200, body)
                return json.loads(body)

            created = call("/createStream", "CreateStream", {"StreamName": "video"})
            self.assertIn("video", created["StreamARN"])
            described = call("/describeStream", "DescribeStream", {"StreamName": "video"})
            self.assertEqual(described["StreamInfo"]["Status"], "ACTIVE")
            endpoint = call(
                "/getDataEndpoint",
                "GetDataEndpoint",
                {"StreamName": "video", "APIName": "GET_MEDIA"},
            )
            self.assertEqual(endpoint["DataEndpoint"], server.endpoint)

            def ebml(identifier, payload):
                identifier_bytes = identifier.to_bytes((identifier.bit_length() + 7) // 8, "big")
                return identifier_bytes + bytes([0x80 | len(payload)]) + payload

            header = ebml(0x1A45DFA3, ebml(0x4286, b"\x01"))
            cluster = ebml(0x1F43B675, ebml(0xE7, (1234500).to_bytes(4, "big")))
            payload = header + ebml(0x18538067, cluster)
            put_connection = http.client.HTTPConnection("127.0.0.1", server.port, timeout=5)
            put_connection.request(
                "POST",
                "/putMedia",
                body=iter([payload[:5], payload[5:]]),
                headers={
                    "X-Amzn-Stream-Name": "video",
                    "X-Amzn-Producer-Start-Timestamp": "1234.5",
                },
                encode_chunked=True,
            )
            put_response = put_connection.getresponse()
            acknowledgements = put_response.read().decode()
            self.assertEqual(put_response.status, 200)
            self.assertIn('"PERSISTED"', acknowledgements)
            self.assertIn('"FragmentTimecode":1234500', acknowledgements)
            self.assertTrue(server.put_finished("video"))

            get_connection = http.client.HTTPConnection("127.0.0.1", server.port, timeout=5)
            get_connection.request(
                "POST",
                "/getMedia",
                body=json.dumps(
                    {
                        "StreamName": "video",
                        "StartSelector": {"StartSelectorType": "EARLIEST"},
                    }
                ),
            )
            get_response = get_connection.getresponse()
            self.assertEqual(get_response.status, 200)
            media = get_response.read()
            self.assertIn(payload, media)
            self.assertIn(b"AWS_KINESISVIDEO_FRAGMENT_NUMBER", media)
            self.assertIn(b"AWS_KINESISVIDEO_PRODUCER_TIMESTAMP", media)
            self.assertIn(b"1234.5", media)
            connection.close()
            put_connection.close()
            get_connection.close()
        finally:
            server.stop()

    def test_jpeg_artifacts_must_decode(self):
        import importlib.util
        import sys
        import tempfile
        from pathlib import Path

        if importlib.util.find_spec("cv2") is None:
            self.skipTest("OpenCV is unavailable")
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "savant_compat"))
        from output_oracle import validate_result

        with tempfile.TemporaryDirectory() as directory:
            Path(directory, "bad.jpeg").write_bytes(b"not a jpeg")
            with self.assertRaisesRegex(AssertionError, "does not decode"):
                validate_result(
                    {"min_frames": 0, "artifacts": ["bad.jpeg"]},
                    True,
                    "application output",
                    {"work": directory, "frames": []},
                )

    def test_native_allocator_errors_fail(self):
        import sys
        from pathlib import Path

        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "savant_compat"))
        from output_oracle import validate_result

        with self.assertRaisesRegex(AssertionError, "native allocator"):
            validate_result(
                {"min_frames": 0},
                True,
                "double free or corruption (!prev)",
                {"work": ".", "frames": []},
            )


if __name__ == "__main__":
    unittest.main()
