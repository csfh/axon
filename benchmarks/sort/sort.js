// A Float64Array holds these numbers exactly, and its sort needs no comparison function.
const N = 1000000;
const ROUNDS = 5;
const data = new Float64Array(N);
let state = 1;
for (let i = 0; i < N; i++) {
  const high = (state * 48271) % 2147483647;
  state = (high * 48271) % 2147483647;
  data[i] = high * 2097152 + (state % 2097152) - 2251799813685248;
}

let check = 0;
for (let round = 0; round < ROUNDS; round++) {
  const sorted = data.slice().sort();
  check += sorted[round * 199999] % 1000003;
}
const sorted = data.slice().sort();
console.log(
  `sort(${N}): first=${sorted[0]} mid=${sorted[Math.trunc(N / 2)]} last=${sorted[N - 1]} check=${check}`
);
