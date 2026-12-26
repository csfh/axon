fn radix_sort(xs: &[i64]) -> Vec<i64> {
    let mut from = xs.to_vec();
    let mut to = vec![0i64; xs.len()];
    for shift in (0..32).step_by(8) {
        let mut at = [0usize; 256];
        for &x in &from {
            at[((x >> shift) & 255) as usize] += 1;
        }
        let mut sum = 0;
        for slot in at.iter_mut() {
            let count = *slot;
            *slot = sum;
            sum += count;
        }
        for &x in &from {
            let b = ((x >> shift) & 255) as usize;
            to[at[b]] = x;
            at[b] += 1;
        }
        std::mem::swap(&mut from, &mut to);
    }
    from
}

fn main() {
    const N: usize = 200_000;
    const ROUNDS: usize = 10;
    let mut data = Vec::new();
    let mut state: i64 = 1;
    for _ in 0..N {
        state = (state * 48271) % 2_147_483_647;
        data.push(state);
    }

    let mut check = 0;
    for round in 0..ROUNDS {
        check += radix_sort(&data)[round * 19_999];
    }
    let sorted = radix_sort(&data);
    println!(
        "radix({}): first={} mid={} last={} check={}",
        N,
        sorted[0],
        sorted[N / 2],
        sorted[N - 1],
        check
    );
}
