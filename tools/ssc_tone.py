#!/usr/bin/env python3
"""Generate a loopback test WAV and measure a PCM WAV recording."""
import argparse
import math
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    create = commands.add_parser("generate")
    create.add_argument("wav", type=Path)
    create.add_argument("--rate", choices=(44100, 48000), type=int, required=True)
    analyze = commands.add_parser("measure")
    analyze.add_argument("wav", type=Path)
    commands.add_parser("self-test")
    args = parser.parse_args()
    if args.command == "generate":
        generate(args.wav, args.rate)
    elif args.command == "measure":
        rate, frequency, duration = measure(args.wav)
        print(f"WAV={rate} Hz | tone={frequency:.2f} Hz (expected 1000 Hz) | active={duration:.3f} s (expected 10 s)")
    else:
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
