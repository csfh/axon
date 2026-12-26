package main

import (
	"fmt"
	"slices"
)

func radixSort(xs []int64) []int64 {
	from := slices.Clone(xs)
	to := make([]int64, len(xs))
	for shift := 0; shift < 32; shift += 8 {
		var at [256]int
		for _, x := range from {
			at[(x>>shift)&255]++
		}
		sum := 0
		for i, count := range at {
			at[i] = sum
			sum += count
		}
		for _, x := range from {
			b := (x >> shift) & 255
			to[at[b]] = x
			at[b]++
		}
		from, to = to, from
	}
	return from
}

func main() {
	const n = 200000
	const rounds = 10
	var data []int64
	var state int64 = 1
	for i := 0; i < n; i++ {
		state = (state * 48271) % 2147483647
		data = append(data, state)
	}

	var check int64
	for round := 0; round < rounds; round++ {
		check += radixSort(data)[round*19999]
	}
	sorted := radixSort(data)
	fmt.Printf("radix(%d): first=%d mid=%d last=%d check=%d\n",
		n, sorted[0], sorted[n/2], sorted[n-1], check)
}
