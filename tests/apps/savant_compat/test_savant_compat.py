# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import asyncio
import unittest


class SavantFrameworkCompatibility(unittest.TestCase):
    def test_client_sink_result_uses_savant_rs_type(self):
        from savant.client.runner.sink import SinkResult
        from savant_rs.py.client.runner.sink import SinkResult as SavantRsSinkResult

        self.assertIs(SinkResult, SavantRsSinkResult)

    def test_sink_handles_messages_without_python_sequence_validator(self):
        from savant.client.runner.sink import AsyncSinkRunner
        from savant_rs.primitives import EndOfStream
        from savant_rs.py.utils.zeromq import ZeroMQMessage
        from savant_rs.utils.serialization import Message

        runner = object.__new__(AsyncSinkRunner)
        runner._log_provider = None
        runner._source = type("Source", (), {"terminate": lambda self: None})()
        message = ZeroMQMessage(
            topic=[1],
            message=Message.end_of_stream(EndOfStream("camera")),
        )
        result = runner._handle_message(message)

        self.assertEqual(result.eos.source_id, "camera")

    def test_sync_sink_handles_messages_without_python_sequence_validator(self):
        from savant.client import SinkBuilder
        from savant.client.runner.sink import SinkRunner
        from savant_rs.primitives import EndOfStream
        from savant_rs.py.utils.zeromq import ZeroMQMessage
        from savant_rs.utils.serialization import Message

        runner = SinkBuilder().with_socket("router+bind:ipc:///tmp/savant_compat-sync-test").build()
        self.assertIsInstance(runner, SinkRunner)
        message = ZeroMQMessage(
            topic=[1],
            message=Message.end_of_stream(EndOfStream("camera")),
        )
        result = runner._handle_message(message)

        self.assertEqual(result.eos.source_id, "camera")
        runner._source.terminate()

    def test_metadata_parser_serializes_byte_attributes_as_json_arrays(self):
        from savant.api.parser import parse_attribute_value
        from savant_rs.primitives import AttributeValue

        value = AttributeValue.bytes_from_list(dims=[4, 1], blob=[0, 1, 2, 3], confidence=None)

        self.assertEqual(parse_attribute_value(value), [0, 1, 2, 3])

    def test_kafka_adapter_starts_an_event_loop_on_python_314(self):
        from adapters.python.shared.kafka_redis import run_kafka_redis_adapter

        class Config:
            pass

        class Adapter:
            instance = None

            def __init__(self, config):
                self.error = None
                self.ran = False
                Adapter.instance = self

            async def run(self):
                self.ran = True
                self.loop = asyncio.get_running_loop()

        run_kafka_redis_adapter("compatibility test", Adapter, Config)

        self.assertTrue(Adapter.instance.ran)
        self.assertTrue(Adapter.instance.loop.is_closed())

    def test_grayscale_model_input_accepts_one_offset(self):
        from omegaconf import OmegaConf
        from savant.base.model import ModelColorFormat, ModelInput

        config = OmegaConf.merge(
            OmegaConf.structured(ModelInput),
            {
                "shape": [1, 64, 200],
                "color_format": ModelColorFormat.GRAY,
                "offsets": [127.5],
            },
        )

        self.assertEqual(config.shape, (1, 64, 200))
        self.assertEqual(config.offsets, (127.5,))


if __name__ == "__main__":
    unittest.main()
