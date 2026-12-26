function radixSort(xs) {
  let from = xs.slice();
  let to = new Float64Array(xs.length);
  for (let shift = 0; shift < 32; shift += 8) {
    const at = new Int32Array(256);
    for (let i = 0; i < from.length; i++) {
      at[(from[i] >> shift) & 255]++;
    }
    let sum = 0;
    for (let i = 0; i < 256; i++) {
      const count = at[i];
      at[i] = sum;
      sum += count;
    }
    for (let i = 0; i < from.length; i++) {
      to[at[(from[i] >> shift) & 255]++] = from[i];
    }
    [from, to] = [to, from];
  }
  return from;
}

const N = 200000;
const ROUNDS = 10;
const data = new Float64Array(N);
let state = 1;
for (let i = 0; i < N; i++) {
  state = (state * 48271) % 2147483647;
  data[i] = state;
}

let check = 0;
for (let round = 0; round < ROUNDS; round++) {
  check += radixSort(data)[round * 19999];
}
const sorted = radixSort(data);
console.log(
  `radix(${N}): first=${sorted[0]} mid=${sorted[Math.trunc(N / 2)]} last=${sorted[N - 1]} check=${check}`
);
