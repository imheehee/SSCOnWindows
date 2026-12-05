// SPDX-License-Identifier: MIT
use aptx_native::encoder::{Config, Encoder};
use aptx_native::frame_blocks::total_blocks;
use std::slice;
use aptx_adaptive::{Config as R1Config, DecoderLevel, Profile, Stream};

const SAMPLES: usize = 1200;
const PAYLOAD: usize = 656;

pub enum Adaptive {
    R1(Box<Stream<aptx_adaptive::Encoder>>),
    R2(Box<Encoder>),
}

#[no_mangle]
pub extern "C" fn ssc_adaptive_create() -> *mut Adaptive {
    Box::into_raw(Box::new(Adaptive::R2(Box::new(Encoder::new(Config {
        vendor_frame: true,
        ..Config::default()
    })))))
}

#[no_mangle]
pub extern "C" fn ssc_adaptive_create_r1(mtu: usize) -> *mut Adaptive {
    let config = R1Config { profile: Profile::Hq, sample_rate: 48_000, channels: 2, level: DecoderLevel::R1 };
    match Stream::new(config, mtu.min(PAYLOAD)) {
        Ok(stream) => Box::into_raw(Box::new(Adaptive::R1(Box::new(stream)))),
        Err(_) => std::ptr::null_mut(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn ssc_adaptive_samples(handle: *const Adaptive) -> usize {
    match handle.as_ref() {
        Some(Adaptive::R1(stream)) => stream.samples_per_packet() / 2,
        Some(Adaptive::R2(_)) => SAMPLES,
        None => 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ssc_adaptive_destroy(handle: *mut Adaptive) {
    if !handle.is_null() {
        drop(Box::from_raw(handle));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ssc_adaptive_encode(
    handle: *mut Adaptive, pcm: *const i32, samples: usize, output: *mut u8, capacity: usize,
) -> usize {
    if handle.is_null() || pcm.is_null() || output.is_null() || samples != ssc_adaptive_samples(handle) || samples > SAMPLES {
        return 0;
    }
    let encoder = match &mut *handle {
        Adaptive::R1(stream) => {
            let mut right_justified = [0; SAMPLES * 2];
            for (dst, src) in right_justified.iter_mut().zip(slice::from_raw_parts(pcm, samples * 2)) {
                *dst = *src >> 8;
            }
            return stream.push(&right_justified[..samples * 2], slice::from_raw_parts_mut(output, capacity))
                .ok().flatten().unwrap_or(0);
        }
        Adaptive::R2(encoder) if capacity >= PAYLOAD => encoder,
        _ => return 0,
    };
    let mut left = [0; SAMPLES];
    let mut right = [0; SAMPLES];
    for (i, channels) in slice::from_raw_parts(pcm, samples * 2).chunks_exact(2).enumerate() {
        left[i] = channels[0];
        right[i] = channels[1];
    }
    let packets = encoder.encode(&left, &right);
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


#[cfg(test)]
#[test]
fn encodes_confirmed_r1_period_at_48khz() {
    let handle = ssc_adaptive_create_r1(656);
    assert!(!handle.is_null());
    unsafe {
        let samples = ssc_adaptive_samples(handle);
        assert_eq!(samples, 672);
        let mut output = [0; 656];
        let mut pcm = [0; 1344];
        for (i, x) in pcm.iter_mut().enumerate() {
            *x = ((i as f64 * std::f64::consts::TAU / 96.0).sin() * 500_000_000.0) as i32;
        }
        for _ in 0..100 {
            let n = ssc_adaptive_encode(handle, pcm.as_ptr(), samples, output.as_mut_ptr(), output.len());
            assert_eq!(n, 656);
        }
        ssc_adaptive_destroy(handle);
    }
}
