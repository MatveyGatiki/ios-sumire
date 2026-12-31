use dasp_sample::Sample;
use sumire_pcm::{Full, Output, SumireOutput, FADE_FRAMES, RATE};

fn unpack(b: [u8; 4]) -> [i16; 2] {
    [
        i16::from_le_bytes([b[0], b[1]]),
        i16::from_le_bytes([b[2], b[3]]),
    ]
}

#[test]
fn full_integer_domain_and_interleaving() {
    let mut q = SumireOutput::new();
    let (mut tx, mut rx) = q.split();
    tx.write(&[[0.0; 2]; FADE_FRAMES]).unwrap();
    assert_eq!(rx.render(&mut [[0; 4]; FADE_FRAMES], 1.0), FADE_FRAMES);
    for chunk in 0..256usize {
        let samples: [[f32; 2]; 256] = std::array::from_fn(|i| {
            let left = (chunk * 256 + i) as i16;
            [left.to_sample(), (!left).to_sample()]
        });
        tx.write(&samples).unwrap();
        let mut result = [[0; 4]; 256];
        assert_eq!(rx.render(&mut result, 1.0), 256);
        for (i, b) in result.into_iter().enumerate() {
            let left = (chunk * 256 + i) as i16;
            assert_eq!(unpack(b), [left, !left]);
        }
    }
}

#[test]
fn bounded_overflow_and_partial_underflow() {
    let mut q = Output::<5>::new();
    let (mut tx, mut rx) = q.split();
    tx.write(&[[1.0, -1.0]; 3]).unwrap();
    assert_eq!(tx.write(&[[-1.0, 1.0]; 2]), Err(Full));
    tx.write(&[[0.0, 1.0]]).unwrap();
    assert_eq!(tx.write(&[[0.0, 0.0]]), Err(Full));
    let mut b = [[255; 4]; 6];
    assert_eq!(rx.render(&mut b, 1.0), 4);
    assert_eq!(unpack(b[3])[0], 0);
    assert!(unpack(b[3])[1] > 0);
    assert_eq!(b[4..], [[0; 4]; 2]);
    tx.write(&[[1.0, -1.0]; 4]).unwrap();
    let mut new = [[255; 4]; 4];
    assert_eq!(rx.render(&mut new, 1.0), 4);
    assert_eq!(new[0], b[0]);
}

#[test]
fn mute_clipping_and_level_across_periods() {
    let mut q = SumireOutput::new();
    let (mut tx, mut rx) = q.split();
    tx.write(&[[1.0, -1.0]; 1024]).unwrap();
    let mut b = [[0; 4]; 240];
    for piece in b.chunks_mut(16) {
        assert_eq!(rx.render(piece, 1.0), 16);
    }
    for w in b.windows(2) {
        assert!(unpack(w[0])[0] < unpack(w[1])[0]);
    }
    assert_eq!(unpack(b[239]), [32767, -32768]);
    assert_eq!(rx.render(&mut b, 0.5), 240);
    assert_eq!(unpack(b[239]), [130, -130]);
    for v in [0.0, -0.5, 1.01, f32::NAN, f32::INFINITY] {
        assert_eq!(rx.render(&mut b[..64], v), 64);
        assert_eq!(b[..64], [[0; 4]; 64]);
    }
    tx.write(&[[8.0, -8.0]; 16]).unwrap();
    tx.write(&[[1.0, f32::INFINITY], [f32::NAN, 0.5]]).unwrap();
    assert_eq!(rx.render(&mut b, 1.0), 240);
    assert_eq!(unpack(b[239]), [32767, -32768]);
    rx.render(&mut b, 1.0);
    assert_eq!(b, [[0; 4]; 240]);
}

#[test]
fn reopen_flushes_old_stream() {
    let mut q = SumireOutput::new();
    q.split().0.write(&[[0.75; 2]; 4096]).unwrap();
    let (mut tx, mut rx) = q.split();
    let mut dst = [[9; 4]; 2];
    tx.write(&[[-0.5, 0.25]]).unwrap();
    assert_eq!(rx.render(&mut dst, 1.0), 1);
    assert!(unpack(dst[0])[0] < 0);
    assert_eq!(dst[1], [0; 4]);
}

#[test]
fn producer_and_consumer_use_different_block_sizes() {
    let mut q = SumireOutput::new();
    let (mut tx, mut rx) = q.split();
    const COUNT: usize = RATE * 10;
    std::thread::scope(|scope| {
        let sender = scope.spawn(move || {
            let mut pos = 0;
            let mut data = [[0.0; 2]; 512];
            while pos < COUNT {
                let n = (COUNT - pos).min(data.len());
                for (offset, frame) in data[..n].iter_mut().enumerate() {
                    let x = ((pos + offset) % 1000 + 1) as f32 / 1024.0;
                    *frame = [x, -x];
                }
                if tx.write(&data[..n]).is_ok() {
                    pos += n;
                } else {
                    std::thread::yield_now();
                }
            }
        });
        let mut total = 0;
        let mut out = [[255; 4]; 240];
        let mut stable = 0;
        while total < COUNT {
            let n = rx.render(&mut out, 1.0);
            for &frame in &out[..n] {
                let [l, r] = unpack(frame);
                assert_eq!(l, -r);
                if stable >= FADE_FRAMES {
                    assert_eq!(l, ((total % 1000 + 1) * 32) as i16);
                }
                total += 1;
                stable += 1;
            }
            if n < out.len() {
                assert!(out[n..].iter().all(|b| *b == [0; 4]));
                stable = 0;
                std::thread::yield_now();
            }
        }
        sender.join().unwrap();
        assert_eq!(total, COUNT);
    });
}
