#!/usr/bin/env python3
"""Create the original test tone with a locally installed libmp3lame runtime."""
import argparse
import ctypes
import math
from pathlib import Path


def generate(library, output, sample_count):
    lame = ctypes.CDLL(library)
    lame.lame_init.restype = ctypes.c_void_p
    for name in ("lame_set_in_samplerate", "lame_set_out_samplerate", "lame_set_num_channels", "lame_set_brate",
                 "lame_set_quality", "lame_set_bWriteVbrTag"):
        function = getattr(lame, name)
        function.argtypes = [ctypes.c_void_p, ctypes.c_int]
        function.restype = ctypes.c_int
    lame.lame_set_num_samples.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    lame.lame_set_num_samples.restype = ctypes.c_int
    lame.lame_init_params.argtypes = [ctypes.c_void_p]
    lame.lame_init_params.restype = ctypes.c_int
    lame.lame_encode_buffer_interleaved.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(ctypes.c_short), ctypes.c_int,
        ctypes.POINTER(ctypes.c_ubyte), ctypes.c_int]
    lame.lame_encode_buffer_interleaved.restype = ctypes.c_int
    lame.lame_encode_flush.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(ctypes.c_ubyte), ctypes.c_int]
    lame.lame_encode_flush.restype = ctypes.c_int
    lame.lame_get_lametag_frame.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(ctypes.c_ubyte), ctypes.c_size_t]
    lame.lame_get_lametag_frame.restype = ctypes.c_size_t
    lame.lame_close.argtypes = [ctypes.c_void_p]
    sample_rate = 48000
    samples = (ctypes.c_short * (sample_count * 2))()
    for index in range(sample_count):
        value = round(4096 * math.sin(2 * math.pi * 440 * index / sample_rate))
        samples[2 * index] = samples[2 * index + 1] = value
    encoder = lame.lame_init()
    if not encoder:
        raise RuntimeError("lame_init failed")
    try:
        for name, value in (("lame_set_in_samplerate", sample_rate),
                            ("lame_set_out_samplerate", sample_rate),
                            ("lame_set_num_channels", 2), ("lame_set_brate", 96),
                            ("lame_set_quality", 5), ("lame_set_bWriteVbrTag", 1),
                            ("lame_set_num_samples", sample_count)):
            if getattr(lame, name)(encoder, value) != 0:
                raise RuntimeError(name + " failed")
        if lame.lame_init_params(encoder) != 0:
            raise RuntimeError("lame_init_params failed")
        buffer = (ctypes.c_ubyte * (sample_count * 2 + 7200))()
        written = lame.lame_encode_buffer_interleaved(
            encoder, samples, sample_count, buffer, len(buffer))
        if written < 0:
            raise RuntimeError("lame_encode_buffer_interleaved failed")
        encoded = bytearray(buffer[:written])
        written = lame.lame_encode_flush(encoder, buffer, len(buffer))
        if written < 0:
            raise RuntimeError("lame_encode_flush failed")
        encoded.extend(buffer[:written])
        tag_size = lame.lame_get_lametag_frame(encoder, buffer, len(buffer))
        if not 0 < tag_size <= len(encoded):
            raise RuntimeError("missing Info/LAME tag")
        encoded[:tag_size] = buffer[:tag_size]
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(encoded)
        print(f"{output}: {len(encoded)} bytes, {sample_count} original PCM frames")
    finally:
        lame.lame_close(encoder)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", default="libmp3lame.so.0")
    parser.add_argument("--output", type=Path,
                        default=Path(__file__).with_name("sine-48k.mp3"))
    parser.add_argument("--frames", type=int, default=16320)
    args = parser.parse_args()
    if args.frames <= 0:
        parser.error("--frames must be positive")
    generate(args.library, args.output, args.frames)
