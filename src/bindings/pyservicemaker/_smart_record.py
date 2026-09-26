# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Portable smart-record command receiver for the Service Maker cloud samples."""

from __future__ import annotations

import configparser
import json
import math
import threading
import warnings
from datetime import UTC, datetime
from pathlib import Path

from . import signal


class SmartRecordingAction(signal.Emitter):
    """Attach cloud start/stop commands to nvurisrcbin action signals.

    The Kafka dependency is loaded only for cloud recording. ``dispatch`` is
    also used by the contract test so its routing and signal ABI are checked
    without requiring an external broker.
    """

    def __init__(self, *, consume=True):
        self._consume_enabled = consume
        self._properties = {}
        self._sources = {}
        self._sensor_ids = {}
        self._thread = None
        self._stop = threading.Event()

    def set(self, properties=None):
        self._properties = dict(properties or {})
        config = Path(self._properties.get("msgconv-config-file") or "")
        if not config.is_file():
            config = (Path(__file__).resolve().parents[3] / "src/apps/sample_apps/"
                      "deepstream-test5/configs" / config.name)
        if config.is_file():
            parser = configparser.ConfigParser()
            parser.read(config)
            self._sensor_ids = {
                parser[section]["id"]: int(section[6:])
                for section in parser.sections()
                if section.startswith("sensor") and section[6:].isdigit()
                and parser.has_option(section, "id")
            }
        return self

    def attach(self, signal_name, source):
        if signal_name not in ("start-sr", "stop-sr"):
            raise ValueError(f"unsupported smart-record signal: {signal_name}")
        source = getattr(source, "gst", source)
        name = source.get_name()
        self._sources.setdefault(name, source)
        connection = str(self._properties.get("conn-str") or "")
        if (self._consume_enabled and self._thread is None
                and not connection.startswith(("file:", "mem:"))):
            try:
                from kafka import KafkaConsumer
            except ImportError:
                warnings.warn("kafka-python unavailable; cloud smart-record commands disabled",
                              RuntimeWarning, stacklevel=2)
            else:
                self._thread = threading.Thread(target=self._consume, args=(KafkaConsumer,),
                                                name="smart-record-kafka", daemon=True)
                self._thread.start()
        return self

    def dispatch(self, payload):
        """Apply one documented JSON smart-record command to its source."""
        if isinstance(payload, (bytes, str)):
            payload = json.loads(payload)
        if not isinstance(payload, dict):
            raise ValueError("smart-record command must be a JSON object")
        sensor_id = (payload.get("sensor") or {}).get("id")
        if sensor_id in self._sensor_ids:
            index = self._sensor_ids[sensor_id]
            source = list(self._sources.values())[index] if index < len(self._sources) else None
        elif sensor_id in self._sources:
            source = self._sources[sensor_id]
        elif sensor_id is None and len(self._sources) == 1:
            source = next(iter(self._sources.values()))
        else:
            source = None
        if source is None:
            raise ValueError(f"no smart-record source for sensor {sensor_id!r}")
        command = payload.get("command")
        if command == "stop-recording":
            source.emit("stop-sr", 0)
        elif command == "start-recording":
            preroll, duration = self._window(payload)
            source.emit("start-sr", None, preroll, duration, None)
        else:
            raise ValueError(f"unsupported smart-record command: {command!r}")

    @staticmethod
    def _window(payload):
        if "duration" in payload:
            duration = int(payload["duration"])
            if duration < 1:
                raise ValueError("recording duration must be positive")
            return 1, duration
        try:
            start = datetime.fromisoformat(payload["start"].replace("Z", "+00:00"))
            end = datetime.fromisoformat(payload["end"].replace("Z", "+00:00"))
        except (KeyError, TypeError, ValueError) as exc:
            raise ValueError("recording command needs ISO start/end or duration") from exc
        now = datetime.now(UTC)
        if start.tzinfo is None or end.tzinfo is None or end <= now or end <= start:
            raise ValueError("recording command has an invalid or expired UTC window")
        return max(1, min(20, math.ceil((now - start).total_seconds()))), max(
            1, math.ceil((end - now).total_seconds()))

    def _consume(self, consumer_type):
        connection = self._properties.get("conn-str", "localhost;9092").replace(";", ":")
        topics = [topic.strip() for topic in self._properties.get("topic-list", "sr-test").split(",")
                  if topic.strip()]
        consumer = consumer_type(*topics, bootstrap_servers=[connection],
                                 auto_offset_reset="latest", consumer_timeout_ms=500)
        try:
            while not self._stop.is_set():
                for record in consumer:
                    try:
                        self.dispatch(record.value)
                    except (ValueError, json.JSONDecodeError) as exc:
                        print(f"smart-record command rejected: {exc}", flush=True)
                    if self._stop.is_set():
                        break
        finally:
            consumer.close()

    def close(self):
        self._stop.set()
        if self._thread is not None and self._thread is not threading.current_thread():
            self._thread.join(timeout=2)
