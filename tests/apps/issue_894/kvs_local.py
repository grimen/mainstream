# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import json
import os
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


def _ebml_size(size):
    for length in range(1, 9):
        if size <= (1 << (7 * length)) - 2:
            return (size | (1 << (7 * length))).to_bytes(length, "big")
    raise ValueError("EBML element is too large")


def _ebml_element(identifier, payload):
    return (
        identifier.to_bytes((identifier.bit_length() + 7) // 8, "big")
        + _ebml_size(len(payload))
        + payload
    )


def _simple_tag(name, value):
    return _ebml_element(
        0x67C8,
        _ebml_element(0x45A3, name.encode()) + _ebml_element(0x4487, value.encode()),
    )


def _service_tags(fragment_number, producer_timestamp):
    tags = [
        _simple_tag("AWS_KINESISVIDEO_FRAGMENT_NUMBER", str(fragment_number)),
        _simple_tag("AWS_KINESISVIDEO_PRODUCER_TIMESTAMP", str(producer_timestamp)),
        _simple_tag("AWS_KINESISVIDEO_SERVER_TIMESTAMP", str(time.time())),
        _simple_tag("AWS_KINESISVIDEO_MILLIS_BEHIND_NOW", "0"),
    ]
    return _ebml_element(0x1254C367, _ebml_element(0x7373, b"".join(tags)))


def _ebml_header(media):
    if not media.startswith(b"\x1a\x45\xdf\xa3"):
        raise ValueError("PutMedia payload has no EBML header")
    offset = 4
    first = media[offset]
    length = 1
    while not first & (1 << (8 - length)):
        length += 1
    size = first & ((1 << (8 - length)) - 1)
    for value in media[offset + 1 : offset + length]:
        size = (size << 8) | value
    end = offset + length + size
    return media[:end]


def _read_vint(media, offset, identifier=False):
    first = media[offset]
    length = 1
    while not first & (1 << (8 - length)):
        length += 1
    value = first if identifier else first & ((1 << (8 - length)) - 1)
    for byte in media[offset + 1 : offset + length]:
        value = (value << 8) | byte
    return value, length


def _read_element(media, offset, limit):
    identifier, id_length = _read_vint(media, offset, identifier=True)
    size, size_length = _read_vint(media, offset + id_length)
    payload = offset + id_length + size_length
    unknown = size == (1 << (7 * size_length)) - 1
    end = limit if unknown else payload + size
    return identifier, payload, end


def _cluster_timestamp(media):
    header_end = len(_ebml_header(media))
    segment_id, offset, segment_end = _read_element(media, header_end, len(media))
    if segment_id != 0x18538067:
        raise ValueError("PutMedia payload has no Matroska segment")
    while offset < segment_end:
        identifier, payload, end = _read_element(media, offset, segment_end)
        if identifier == 0x1F43B675:
            cluster_offset = payload
            while cluster_offset < end:
                child_id, child_payload, child_end = _read_element(media, cluster_offset, end)
                if child_id == 0xE7:
                    return int.from_bytes(media[child_payload:child_end], "big") / 1000
                cluster_offset = child_end
        offset = end
    raise ValueError("PutMedia payload has no cluster timestamp")


class KvsLocalServer:
    def __init__(self):
        self._condition = threading.Condition()
        self._media = {}
        self._put_finished = set()
        self._put_failed = set()
        self._connections = set()
        self._stopped = False
        self._httpd = None
        self._thread = None

    @property
    def port(self):
        return self._httpd.server_port

    @property
    def endpoint(self):
        return f"http://127.0.0.1:{self.port}"

    def start(self):
        owner = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def setup(self):
                super().setup()
                with owner._condition:
                    owner._connections.add(self.connection)

            def finish(self):
                with owner._condition:
                    owner._connections.discard(self.connection)
                super().finish()

            def log_message(self, *args):
                pass

            def handle_error(self, request, client_address):
                error = sys.exc_info()[1]
                if isinstance(error, (BrokenPipeError, ConnectionResetError, TimeoutError)):
                    return
                super().handle_error(request, client_address)

            def send_error(self, *args):
                try:
                    super().send_error(*args)
                except (BrokenPipeError, ConnectionResetError):
                    pass

            def json_body(self):
                length = int(self.headers.get("Content-Length", "0"))
                return json.loads(self.rfile.read(length) or b"{}")

            def json_response(self, value):
                body = json.dumps(value).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def write_chunk(self, body):
                self.wfile.write(f"{len(body):X}\r\n".encode())
                self.wfile.write(body + b"\r\n")
                self.wfile.flush()

            def read_chunked(self):
                while True:
                    line = self.rfile.readline()
                    if not line:
                        raise ConnectionError("truncated chunked PutMedia request")
                    size = int(line.split(b";", 1)[0], 16)
                    if size == 0:
                        while self.rfile.readline() not in (b"", b"\r\n"):
                            pass
                        return
                    body = self.rfile.read(size)
                    self.rfile.read(2)
                    yield body

            def put_media(self):
                name = self.headers.get("X-Amzn-Stream-Name", "video")
                producer_timestamp = float(
                    self.headers.get("X-Amzn-Producer-Start-Timestamp", time.time())
                )
                upload = bytearray()
                acknowledged = False
                capture = os.environ.get("KVS_CAPTURE_PATH")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                try:
                    chunks = self.read_chunked()
                    if "chunked" not in self.headers.get("Transfer-Encoding", "").lower():
                        length = int(self.headers.get("Content-Length", "0"))
                        chunks = iter([self.rfile.read(length)])
                    for body in chunks:
                        upload.extend(body)
                        if capture:
                            Path(capture).write_bytes(upload)
                        if not acknowledged:
                            try:
                                cluster_timestamp = _cluster_timestamp(upload)
                            except (IndexError, ValueError):
                                continue
                            if cluster_timestamp:
                                producer_timestamp = cluster_timestamp
                            for event_type in ("PERSISTED",):
                                ack = (
                                    json.dumps(
                                        {
                                            "EventType": event_type,
                                            "FragmentNumber": "1",
                                            "FragmentTimecode": round(producer_timestamp * 1000),
                                        },
                                        separators=(",", ":"),
                                    ).encode()
                                    + b"\r\n"
                                )
                                self.write_chunk(ack)
                            acknowledged = True
                    if not acknowledged:
                        raise ValueError("PutMedia payload has no timestamped fragment")
                    fragment = _ebml_header(upload)
                    media = bytes(upload) + _service_tags(1, producer_timestamp) + fragment
                    with owner._condition:
                        owner._media[name] = media
                        owner._put_finished.add(name)
                        owner._condition.notify_all()
                    self.write_chunk(b"")
                except Exception:
                    with owner._condition:
                        owner._put_failed.add(name)
                        owner._condition.notify_all()
                    try:
                        self.write_chunk(b"")
                    except (BrokenPipeError, ConnectionResetError):
                        pass

            def get_media(self):
                request = self.json_body()
                name = request.get("StreamName", "video")
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                try:
                    with owner._condition:
                        while (
                            name not in owner._put_finished
                            and name not in owner._put_failed
                            and not owner._stopped
                        ):
                            owner._condition.wait(timeout=1)
                        body = bytes(owner._media.get(name, ()))
                    if body:
                        self.write_chunk(body)
                    self.write_chunk(b"")
                except (BrokenPipeError, ConnectionResetError):
                    return

            def do_POST(self):
                path = self.path.lower()
                if path == "/createstream":
                    request = self.json_body()
                    name = request["StreamName"]
                    with owner._condition:
                        owner._media.setdefault(name, bytearray())
                    self.json_response(
                        {"StreamARN": f"arn:aws:kinesisvideo:local:000000000000:stream/{name}/1"}
                    )
                elif path == "/describestream":
                    request = self.json_body()
                    name = request["StreamName"]
                    self.json_response(
                        {
                            "StreamInfo": {
                                "StreamName": name,
                                "StreamARN": f"arn:aws:kinesisvideo:local:000000000000:stream/{name}/1",
                                "Status": "ACTIVE",
                                "CreationTime": 0.0,
                                "RetentionPeriodHours": 24,
                                "Version": "1",
                            }
                        }
                    )
                elif path == "/getdataendpoint":
                    self.json_response({"DataEndpoint": owner.endpoint})
                elif path == "/putmedia":
                    self.put_media()
                elif path == "/getmedia":
                    self.get_media()
                else:
                    self.send_error(404)

        self._httpd = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self._httpd.daemon_threads = True
        self._thread = threading.Thread(target=self._httpd.serve_forever, daemon=True)
        self._thread.start()

    def put_finished(self, name):
        with self._condition:
            return name in self._put_finished

    def media_size(self, name):
        with self._condition:
            return len(self._media.get(name, ()))

    def stop(self):
        with self._condition:
            self._stopped = True
            connections = list(self._connections)
            self._condition.notify_all()
        for connection in connections:
            try:
                connection.shutdown(socket.SHUT_RDWR)
                connection.close()
            except OSError:
                pass
        if self._httpd is not None:
            self._httpd.shutdown()
            self._httpd.server_close()
        if self._thread is not None:
            self._thread.join(timeout=5)
