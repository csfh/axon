fn sorted_copy(xs: &[i64]) -> Vec<i64> {
    let mut out = xs.to_vec();
    out.sort();
    out
}

fn main() {
    const N: usize = 1_000_000;
    const ROUNDS: usize = 5;
    let mut data = Vec::new();
    let mut state: i64 = 1;
    for _ in 0..N {
        let high = (state * 48271) % 2_147_483_647;
        state = (high * 48271) % 2_147_483_647;
        data.push(high * 2_097_152 + state % 2_097_152 - 2_251_799_813_685_248);
    }

    let mut check = 0;
    for round in 0..ROUNDS {
        let sorted = sorted_copy(&data);
        check += sorted[round * 199_999] % 1_000_003;
    }
    let sorted = sorted_copy(&data);
    println!(
        "sort({}): first={} mid={} last={} check={}",
        N,
        sorted[0],
        sorted[N / 2],
        sorted[N - 1],
        check
    );
}
