package main

import (
	"fmt"
	"slices"
)

func sortedCopy(xs []int64) []int64 {
	out := slices.Clone(xs)
	slices.Sort(out)
	return out
}

func main() {
	const n = 1000000
	const rounds = 5
	var data []int64
	var state int64 = 1
	for i := 0; i < n; i++ {
		high := (state * 48271) % 2147483647
		state = (high * 48271) % 2147483647
		data = append(data, high*2097152+state%2097152-2251799813685248)
	}

	var check int64
	for round := 0; round < rounds; round++ {
		sorted := sortedCopy(data)
		check += sorted[round*199999] % 1000003
	}
	sorted := sortedCopy(data)
	fmt.Printf("sort(%d): first=%d mid=%d last=%d check=%d\n",
		n, sorted[0], sorted[n/2], sorted[n-1], check)
}
