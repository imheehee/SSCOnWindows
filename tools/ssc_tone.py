#!/usr/bin/env python3
"""Generate a loopback test WAV and measure a PCM WAV recording."""
import argparse
import math
import hashlib
import os
import subprocess
import struct
import tempfile
import wave
from pathlib import Path

FREQUENCY = 1000
SECONDS = 10


def generate(path, rate):
    silence = bytes(rate)  # 0.5 seconds of mono PCM16
    tone = bytearray()
    for index in range(rate * SECONDS):
        # Short fades avoid clicks while keeping the duration measurable.
        gain = min(1, index / (rate * .01), (rate * SECONDS - index) / (rate * .01))
        tone.extend(struct.pack("<h", round(3276 * gain * math.sin(math.tau * FREQUENCY * index / rate))))
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, rate, 0, "NONE", "not compressed"))
        output.writeframes(silence + tone + silence)


def measure(path):
    with wave.open(str(path), "rb") as recording:
        channels, width, rate, frames, *_ = recording.getparams()
        if width not in (2, 3, 4):
            raise ValueError("16/24/32-bit integer PCM WAV required")
        if not frames or not rate:
            raise ValueError("empty WAV")
        frame_bytes = channels * width
        data = recording.readframes(frames)
    samples = [int.from_bytes(data[i:i + width], "little", signed=True)
               for i in range(0, len(data), frame_bytes)]
    step = max(1, rate // 100)
    windows = [sum(x*x for x in samples[start:start + step]) / step
               for start in range(0, len(samples), step)]
    peak = max(windows, default=0)
    active = [i for i, energy in enumerate(windows) if peak and energy >= peak * .04]
    if not active:
        raise ValueError("no test signal found")
    start, end = active[0] * step, min(len(samples), (active[-1] + 1) * step)
    # Hysteresis prevents low-level microphone noise around zero from adding crossings.
    threshold = math.sqrt(peak) * .15
    armed = False
    crossings = []
    for index in range(start, end):
        sample = samples[index]
        if sample <= -threshold:
            armed = True
        elif armed and sample >= threshold:
            crossings.append(index)
            armed = False
    if len(crossings) < 2:
        raise ValueError("insufficient tone crossings")
    return rate, (len(crossings) - 1) * rate / (crossings[-1] - crossings[0]), (end - start) / rate


def probe_wsl(output, decoder, bits=24, kbps=192):
    """Use the installed helper directly, independently of the daemon and Bluetooth."""
    assets = Path.home() / "ssc/openssc/build_blob"
    helper = assets / "ssc_blob_helper"
    blob = Path(os.environ.get("SSCENC_BLOB_SO", Path.home() / "ssc/blob/libScalable_Encoder.so"))
    shims = os.environ.get("SSC_SHIM_DIR", str(assets))
    output.mkdir(parents=True, exist_ok=True)
    print("Encoder SHA-256:", hashlib.sha256(blob.read_bytes()).hexdigest(), flush=True)
    frame_samples = 864
    for rate in (44100, 48000):
        count = math.ceil((SECONDS + 1) * rate / frame_samples)
        pcm = bytearray()
        for frame in range(count):
            pcm.extend(struct.pack("<I", frame_samples))
            for sample in range(frame * frame_samples, (frame + 1) * frame_samples):
                time = sample / rate - .5
                gain = max(0, min(1, time / .01, (SECONDS - time) / .01))
                value = round((1 << 29) * .1 * gain * math.sin(math.tau * FREQUENCY * time))
                if bits == 16:
                    value = round(value / 16384) * 16384
                pcm.extend(struct.pack("<ii", value, value))
        command = ["/usr/bin/qemu-aarch64", "-L", "/usr/aarch64-linux-gnu",
                   "-E", f"LD_LIBRARY_PATH={shims}", str(helper), str(blob),
                   str(rate), "2", str(bits), str(kbps * 1000)]
        result = subprocess.run(command, input=pcm, stdout=subprocess.PIPE,
                                timeout=45, check=True).stdout
        stream = extract_helper_frames(result, count, kbps)
        encoded = output / f"init-{rate}.ssc"
        encoded.write_bytes(stream)
        print(f"init={rate} Hz / 2 ch / {bits} bit | frames={count} × 864 | {kbps} kbps / {PROBE_PRESETS[kbps][1]} bytes", flush=True)
        for decode_rate in (44100, 48000):
            raw = output / f"init-{rate}-decode-{decode_rate}.s16le"
            wav = raw.with_suffix(".wav")
            subprocess.run([str(decoder.resolve()), str(encoded), str(raw), str(decode_rate)],
                           timeout=30, check=True)
            data = raw.read_bytes()
            if len(data) != count * frame_samples * 4:
                raise ValueError(f"decoder returned {len(data)} bytes, expected {count * frame_samples * 4}")
            with wave.open(str(wav), "wb") as recording:
                recording.setparams((2, 2, decode_rate, 0, "NONE", "not compressed"))
                recording.writeframes(data)
            _, hz, seconds = measure(wav)
            print(f"init={rate} Hz | reference decode={decode_rate} Hz | tone={hz:.2f} Hz | active={seconds:.3f} s")


# Low-rate SSC wire formats. The isolated 250 kbps probe does not enable it
# in the app's base-rate preset list or assert headset compatibility.
PROBE_PRESETS = {192: (0x13, 484), 229: (0x14, 576), 250: (0x05, 616), 256: (0x16, 630)}


def extract_helper_frames(result, count, kbps=192):
    code, expected = PROBE_PRESETS[kbps]
    if len(result) < 4 or struct.unpack_from("<i", result)[0] != 0:
        raise ValueError("SSC helper initialization failed")
    offset = 4
    stream = bytearray()
    for index in range(count):
        if offset + 4 > len(result):
            raise ValueError(f"missing SSC frame {index + 1}")
        size = struct.unpack_from("<i", result, offset)[0]
        offset += 4
        frame = result[offset:offset + size]
        if size != expected or len(frame) != expected or frame[0] != 0xff or (frame[3] & 0x1f) != code:
            raise ValueError(f"unexpected SSC frame {index + 1}: size={size}, header={frame[:4].hex()}")
        stream.extend(struct.pack("<H", size))
        stream.extend(frame)
        offset += size
    if offset != len(result):
        raise ValueError("unexpected bytes after SSC frames")
    return stream


def inspect_stream(path, decoder):
    meta = dict(line.split("=", 1) for line in (path / "format.txt").read_text().splitlines())
    rate = int(meta["encoder_rate"])
    channels = int(meta["encoder_channels"])
    full_scale = int(meta["encoder_full_scale"])

    def metrics(name, fmt, scale):
        data = (path / name).read_bytes()
        samples = [value / scale for (value,) in struct.iter_unpack(fmt, data)]
        if not samples:
            print(f"{name}: no samples")
            return
        finite = [value for value in samples if math.isfinite(value)]
        if not finite:
            print(f"{name}: no finite samples")
            return
        rms = math.sqrt(sum(value * value for value in finite) / len(finite))
        peak = max(abs(value) for value in finite)
        clips = sum(abs(value) >= 1 for value in finite)
        quiet = sorted(abs(value) for value in finite)
        p10 = quiet[len(quiet) // 10]
        print(f"{name}: samples={len(samples)} invalid={len(samples)-len(finite)} "
              f"RMS={rms:.8f} peak={peak:.8f} full_scale={clips} abs_P10={p10:.8f}")

    bits = int(meta["capture_bits"])
    print(f"Capture {meta['capture_rate']} Hz / {meta['capture_channels']} ch / {bits} bit; "
          f"encoder {rate} Hz / {channels} ch; attempts={meta['encoder_frames']}")
    metrics("capture.pcm", "<f" if bits == 32 else "<h", 1 if bits == 32 else 32768)
    metrics("before-gain.s32le", "<i", full_scale)
    metrics("encoder-input.s32le", "<i", full_scale)
    subprocess.run([str(decoder.resolve()), str(path / "encoded.ssc"),
                    str(path / "reference-decoded.s16le"), str(rate)], check=True, timeout=30)
    metrics("reference-decoded.s16le", "<h", 32768)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    create = commands.add_parser("generate")
    create.add_argument("wav", type=Path)
    create.add_argument("--rate", choices=(44100, 48000), type=int, required=True)
    analyze = commands.add_parser("measure")
    analyze.add_argument("wav", type=Path)
    probe = commands.add_parser("probe-wsl", help="compare the installed encoder at both rates with a reference decoder")
    probe.add_argument("output", type=Path)
    probe.add_argument("--decoder", type=Path, required=True)
    probe.add_argument("--bits", type=int, choices=(16, 24), default=24)
    probe.add_argument("--kbps", type=int, choices=tuple(PROBE_PRESETS), default=192)
    inspect = commands.add_parser("inspect-stream", help="analyze an opt-in Windows SSC stream capture")
    inspect.add_argument("directory", type=Path)
    inspect.add_argument("--decoder", type=Path, required=True)
    commands.add_parser("self-test")
    args = parser.parse_args()
    if args.command == "generate":
        generate(args.wav, args.rate)
    elif args.command == "measure":
        rate, frequency, duration = measure(args.wav)
        print(f"WAV={rate} Hz | tone={frequency:.2f} Hz (expected 1000 Hz) | active={duration:.3f} s (expected 10 s)")
    elif args.command == "probe-wsl":
        probe_wsl(args.output, args.decoder, args.bits, args.kbps)
    elif args.command == "inspect-stream":
        inspect_stream(args.directory, args.decoder)
    else:
        frame = b"\xff\xee\x0d\xf3" + bytes(480)
        encoded = bytes(4) + struct.pack("<i", len(frame)) + frame
        assert extract_helper_frames(encoded, 1) == struct.pack("<H", len(frame)) + frame
        for bitrate, (code, size) in PROBE_PRESETS.items():
            frame = bytes([255, 0xee if code >= 0x10 else 0xe0, 0, code]) + bytes(size - 4)
            assert extract_helper_frames(bytes(4) + struct.pack("<i", size) + frame, 1, bitrate) == struct.pack("<H", size) + frame
        try:
            extract_helper_frames(encoded[:-1], 1)
        except ValueError:
            pass
        else:
            raise AssertionError("truncated SSC frame accepted")
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "tone.wav"
            for rate in (44100, 48000):
                generate(path, rate)
                measured_rate, frequency, duration = measure(path)
                assert measured_rate == rate and abs(frequency - 1000) < .1 and abs(duration - 10) < .03
            # Simulate a recording played at the wrong sample clock.
            generate(path, 48000)
            with wave.open(str(path), "rb") as original:
                data = original.readframes(original.getnframes())
            with wave.open(str(path), "wb") as wrong:
                wrong.setparams((1, 2, 44100, 0, "NONE", "not compressed"))
                wrong.writeframes(data)
            _, frequency, duration = measure(path)
            assert abs(frequency - 918.75) < .1 and abs(duration - 10 * 48000 / 44100) < .03
            print("SSC tone self-test passed")


if __name__ == "__main__":
    main()
