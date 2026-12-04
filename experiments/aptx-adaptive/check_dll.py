"""Load the built MSVC DLL and exercise the exports the Windows application uses."""
import ctypes as c
from pathlib import Path

dll = c.CDLL(str(Path(__file__).parent /
                "target/x86_64-pc-windows-msvc/release/ssc_aptx_adaptive.dll"))
dll.ssc_adaptive_create.restype = c.c_void_p
dll.ssc_adaptive_destroy.argtypes = [c.c_void_p]
dll.ssc_adaptive_destroy.restype = None
dll.ssc_adaptive_encode.argtypes = [c.c_void_p, c.POINTER(c.c_int32), c.c_size_t,
                                  c.POINTER(c.c_uint8), c.c_size_t]
dll.ssc_adaptive_encode.restype = c.c_size_t
handle = dll.ssc_adaptive_create()
assert handle
try:
    pcm = (c.c_int32 * 2400)()
    packet = (c.c_uint8 * 656)()
    assert dll.ssc_adaptive_encode(handle, pcm, 1200, packet, 655) == 0
    assert dll.ssc_adaptive_encode(handle, pcm, 1200, packet, len(packet)) == 656
finally:
    dll.ssc_adaptive_destroy(handle)


dll.ssc_adaptive_create_r1.argtypes = [c.c_size_t]
dll.ssc_adaptive_create_r1.restype = c.c_void_p
dll.ssc_adaptive_samples.argtypes = [c.c_void_p]
dll.ssc_adaptive_samples.restype = c.c_size_t
handle = dll.ssc_adaptive_create_r1(656)
assert handle
try:
    samples = dll.ssc_adaptive_samples(handle)
    assert samples == 672
    pcm = (c.c_int32 * (samples * 2))()
    assert dll.ssc_adaptive_encode(handle, pcm, samples, packet, 656) == 656
finally:
    dll.ssc_adaptive_destroy(handle)
