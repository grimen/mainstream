# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Portable codec contract from the public nvImageCodec 0.8 Python API."""

import importlib
import os
import pathlib
import struct
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))

nic = importlib.import_module("nvidia.nvimgcodec")


FIXTURE = pathlib.Path(__file__).parents[1] / "libs/nvimgcodec/rgb_32x24.jpg"
VA_FIXTURE = FIXTURE.with_name("va_red_64x64.jpg")


def test_codestream_and_batch():
    source = nic.CodeStream(FIXTURE.read_bytes())
    assert (source.width, source.height, source.codec_name) == (32, 24, "jpeg")
    assert source.size == len(FIXTURE.read_bytes())
    assert source.tobytes() == FIXTURE.read_bytes()

    decoder = nic.Decoder(
        device_id=-1,
        max_num_cpu_threads=1,
        backends=[nic.Backend(nic.BackendKind.CPU_ONLY)],
        options="libjpeg_turbo_decoder:fast_idct=0",
    )
    decoded = decoder.decode([source, nic.CodeStream(b"bad")])
    assert len(decoded) == 2
    assert decoded[0].shape == (24, 32, 3)
    assert decoded[1] is None
    assert decoder.device_id == -1
    assert nic.Decoder(options=":fast_idct=1 :fancy_upsampling=0").decode(source).shape == (
        24,
        32,
        3,
    )


def test_encode_params_and_output_stream():
    image = nic.Decoder().read(FIXTURE)
    params = nic.EncodeParams(quality_type=nic.QualityType.QUALITY, quality_value=82)
    stream = nic.Encoder(device_id=-1).encode(image, ".jpg", params=params)
    assert isinstance(stream, nic.CodeStream)
    assert stream.tobytes()[:2] == b"\xff\xd8"
    assert (stream.width, stream.height) == (32, 24)
    assert nic.Decoder().decode(stream).shape == image.shape

    reusable = nic.CodeStream()
    assert nic.Encoder().encode(image, "jpeg", code_stream_s=reusable, params=params) is reusable
    assert reusable.tobytes()[:2] == b"\xff\xd8"

    advanced = nic.EncodeParams(
        quality_type=nic.QualityType.QUALITY,
        quality_value=75,
        chroma_subsampling=nic.ChromaSubsampling.CSS_444,
        jpeg_encode_params=nic.JpegEncodeParams(progressive=True, optimized_huffman=True),
    )
    progressive = nic.Encoder().encode(image, "jpeg", params=advanced)
    assert b"\xff\xc2" in progressive.tobytes(), "progressive JPEG has SOF2"
    assert nic.Decoder().decode(progressive).shape == image.shape


def test_region_and_image_reuse():
    source = nic.CodeStream(FIXTURE)
    decoder = nic.Decoder()
    region = nic.Region(3, 4, 11, 17)
    sub = source.get_sub_code_stream(region=region)
    image = decoder.decode(sub)
    assert image.shape == (8, 13, 3)
    assert image.__array_interface__["shape"] == image.shape

    target = nic.Image(1, 1, bytes(3))
    assert decoder.decode(source, image=target) is target
    assert target.shape == (24, 32, 3)

    padded = decoder.decode(
        source.get_sub_code_stream(region=nic.Region(-1, -2, 2, 2, out_of_bounds_sample=17))
    )
    assert padded.shape == (3, 4, 3)
    assert bytes(padded._buf[:3]) == b"\x11\x11\x11"

    gray = nic.Decoder().decode(source, params=nic.DecodeParams(color_spec=nic.ColorSpec.GRAY))
    assert gray.shape == (24, 32, 1)
    assert gray.color_spec == nic.ColorSpec.GRAY


def test_exif_orientation():
    source = FIXTURE.read_bytes()
    tiff = (
        b"II*\x00\x08\x00\x00\x00"
        + struct.pack("<HHHIH", 1, 0x0112, 3, 1, 6)
        + b"\x00\x00"
        + struct.pack("<I", 0)
    )
    payload = b"Exif\x00\x00" + tiff
    with_orientation = (
        source[:2] + b"\xff\xe1" + struct.pack(">H", len(payload) + 2) + payload + source[2:]
    )
    decoder = nic.Decoder()
    plain = decoder.decode(with_orientation, params=nic.DecodeParams(apply_exif_orientation=False))
    turned = decoder.decode(with_orientation)
    assert plain.shape == (24, 32, 3)
    assert turned.shape == (32, 24, 3)
    assert bytes(turned._buf[:3]) == bytes(plain._buf[(23 * 32) * 3 :][:3])


def test_unsupported_portable_settings():
    for construct in (
        lambda: nic.Decoder(device_id=0),
        lambda: nic.Decoder(unknown_option=True),
        lambda: nic.Decoder(options="unknown:setting=1"),
        lambda: nic.Encoder(backends=[nic.Backend(nic.BackendKind.GPU_ONLY)]),
        lambda: nic.Encoder(options="libjpeg_turbo_decoder:fast_idct=1"),
    ):
        try:
            construct()
        except (nic.NvImageCodecException, TypeError, ValueError):
            pass
        else:
            raise AssertionError("unsupported setting was silently ignored")


def test_explicit_va_backend_probe():
    keys = (
        "NVIMGCODEC_BACKEND",
        "NVIMGCODEC_DECODER_BACKEND",
        "NVIMGCODEC_ENCODER_BACKEND",
    )
    previous = {key: os.environ.get(key) for key in keys}
    try:
        os.environ["NVIMGCODEC_BACKEND"] = "va"
        os.environ.pop("NVIMGCODEC_DECODER_BACKEND", None)
        os.environ.pop("NVIMGCODEC_ENCODER_BACKEND", None)
        assert nic.backend() in ("vajpegdec", "none")
        selected_encoder = nic.encoder_backend()
        assert selected_encoder in ("vajpegenc", "none")
        assert nic.has_vajpegenc() == (selected_encoder == "vajpegenc")
        if selected_encoder == "none":
            image = nic.Image(64, 64, bytes(64 * 64 * 3))
            try:
                nic.Encoder().encode(image, "jpeg")
            except nic.NvImageCodecException as exc:
                assert "vajpegenc" in str(exc), str(exc)
            else:
                raise AssertionError("forced VA encode used a non-VA fallback")
    finally:
        for key, value in previous.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value


def test_independent_jpeg_backend_selection():
    keys = (
        "NVIMGCODEC_BACKEND",
        "NVIMGCODEC_DECODER_BACKEND",
        "NVIMGCODEC_ENCODER_BACKEND",
    )
    previous = {key: os.environ.get(key) for key in keys}
    try:
        os.environ["NVIMGCODEC_BACKEND"] = "va"
        os.environ["NVIMGCODEC_DECODER_BACKEND"] = "turbojpeg"
        os.environ["NVIMGCODEC_ENCODER_BACKEND"] = "turbojpeg"
        expected = "turbojpeg" if nic.has_turbojpeg() else "none"
        assert nic.decoder_backend() == expected
        assert nic.encoder_backend() == expected
        if nic.has_turbojpeg():
            image = nic.Decoder().read(VA_FIXTURE)
            encoded = nic.Encoder().encode(image, "jpeg")
            assert encoded.tobytes()[:2] == b"\xff\xd8"
            assert nic.Decoder().decode(encoded).shape == (64, 64, 3)

        os.environ["NVIMGCODEC_DECODER_BACKEND"] = "va"
        os.environ.pop("NVIMGCODEC_BACKEND", None)
        assert nic.decoder_backend() in ("vajpegdec", "none")
        assert nic.encoder_backend() == expected
        if nic.has_turbojpeg():
            image = nic.Image(64, 64, bytes(64 * 64 * 3))
            assert nic.Encoder().encode(image, "jpeg").tobytes()[:2] == b"\xff\xd8"
    finally:
        for key, value in previous.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value


def test_va_gate_fixture_host():
    """The exclusive VA gate uses the existing 64x64 4:2:0 JPEG contract fixture."""
    stream = nic.CodeStream(VA_FIXTURE)
    assert (stream.width, stream.height, stream.codec_name) == (64, 64, "jpeg")
    assert nic.Decoder().decode(stream).shape == (64, 64, 3)


def test_portable_non_jpeg_codecs():
    decoder = nic.Decoder()
    encoder = nic.Encoder()
    for extension, codec in (("jp2", "jpeg2k"), ("tiff", "tiff"), ("png", "png")):
        fixture = FIXTURE.with_suffix("." + extension)
        stream = nic.CodeStream(fixture)
        assert (stream.width, stream.height, stream.codec_name) == (32, 24, codec)
        assert stream.num_images == 1
        assert stream.num_channels == 3
        assert stream.precision == 8
        image = decoder.decode(stream)
        assert image.shape == (24, 32, 3)
        encoded = encoder.encode(image, "." + extension)
        assert isinstance(encoded, nic.CodeStream)
        assert encoded.codec_name == codec
        assert decoder.decode(encoded).shape == image.shape
        with tempfile.TemporaryDirectory() as directory:
            output = pathlib.Path(directory) / ("roundtrip." + extension)
            assert encoder.write(output, image) == str(output)
            assert decoder.read(output).shape == image.shape

    multipage = nic.CodeStream(FIXTURE.with_name("rgb_32x24_multi.tiff"))
    assert multipage.num_images == 2
    second = decoder.decode(multipage.get_sub_code_stream(image_idx=1))
    assert second.shape == (24, 32, 3)
    assert bytes(second._buf[:3]) == b"\xff\x00\x00"


if __name__ == "__main__":
    test_codestream_and_batch()
    test_encode_params_and_output_stream()
    test_region_and_image_reuse()
    test_exif_orientation()
    test_unsupported_portable_settings()
    test_explicit_va_backend_probe()
    test_independent_jpeg_backend_selection()
    test_va_gate_fixture_host()
    test_portable_non_jpeg_codecs()
