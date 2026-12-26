def radix_sort(xs: list[int]) -> list[int]:
    source = xs[:]
    to = [0] * len(xs)
    for shift in range(0, 32, 8):
        at = [0] * 256
        for x in source:
            at[(x >> shift) & 255] += 1
        total = 0
        for i in range(256):
            count = at[i]
            at[i] = total
            total += count
        for x in source:
            b = (x >> shift) & 255
            to[at[b]] = x
            at[b] += 1
        source, to = to, source
    return source


def main() -> None:
    n = 200_000
    rounds = 10
    data = []
    state = 1
    for _ in range(n):
        state = (state * 48271) % 2147483647
        data.append(state)

    check = 0
    for i in range(rounds):
        check += radix_sort(data)[i * 19999]
    out = radix_sort(data)
    print(f"radix({n}): first={out[0]} mid={out[n // 2]} last={out[n - 1]} check={check}")


if __name__ == "__main__":
    main()
