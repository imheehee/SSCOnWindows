// SPDX-License-Identifier: MIT
use aptx_native::encoder::{Config, Encoder};
use aptx_native::frame_blocks::total_blocks;
use std::slice;

const SAMPLES: usize = 1200;
const PAYLOAD: usize = 656;

#[no_mangle]
pub extern "C" fn ssc_adaptive_create() -> *mut Encoder {
    Box::into_raw(Box::new(Encoder::new(Config {
        vendor_frame: true,
        ..Config::default()
    })))
}

#[no_mangle]
pub unsafe extern "C" fn ssc_adaptive_destroy(handle: *mut Encoder) {
    if !handle.is_null() {
        drop(Box::from_raw(handle));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ssc_adaptive_encode(
    handle: *mut Encoder, pcm: *const i32, samples: usize, output: *mut u8, capacity: usize,
) -> usize {
    if handle.is_null() || pcm.is_null() || output.is_null() || samples != SAMPLES || capacity < PAYLOAD {
        return 0;
    }
    let mut left = [0; SAMPLES];
    let mut right = [0; SAMPLES];
    for (i, channels) in slice::from_raw_parts(pcm, samples * 2).chunks_exact(2).enumerate() {
        left[i] = channels[0];
        right[i] = channels[1];
    }
    let packets = (*handle).encode(&left, &right);
    let [packet] = packets.as_slice() else { return 0 };
    if packet.payload.len() != PAYLOAD || !matches!(total_blocks(&packet.payload), Ok(150)) {
        return 0;
    }
    slice::from_raw_parts_mut(output, PAYLOAD).copy_from_slice(&packet.payload);
    PAYLOAD
}

#[cfg(test)]
#[test]
fn encodes_stereo_frames_through_c_abi() {
    let handle = ssc_adaptive_create();
    let mut output = [0; PAYLOAD];
    let mut pcm = [0; SAMPLES * 2];
    unsafe {
        assert_eq!(ssc_adaptive_encode(handle, pcm.as_ptr(), SAMPLES, output.as_mut_ptr(), PAYLOAD - 1), 0);
        assert_eq!(ssc_adaptive_encode(handle, pcm.as_ptr(), SAMPLES, output.as_mut_ptr(), PAYLOAD), PAYLOAD);
        let silence = output;
        for i in 0..SAMPLES {
            pcm[2 * i] = ((i as f64 * std::f64::consts::TAU / 48.0).sin() * 500_000_000.0) as i32;
        }
        assert_eq!(ssc_adaptive_encode(handle, pcm.as_ptr(), SAMPLES, output.as_mut_ptr(), PAYLOAD), PAYLOAD);
        assert_ne!(output, silence);
        let mut seed = 12345u32;
        for frame in 0..100 {
            for sample in &mut pcm {
                seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                *sample = if frame % 4 == 0 { 0 } else { (seed as i32) >> (frame % 16) };
            }
            assert_eq!(ssc_adaptive_encode(handle, pcm.as_ptr(), SAMPLES, output.as_mut_ptr(), PAYLOAD), PAYLOAD, "frame {frame}");
        }
        ssc_adaptive_destroy(handle);
    }
}
