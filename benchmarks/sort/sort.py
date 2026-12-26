import math


def main() -> None:
    n = 1_000_000
    rounds = 5
    data = []
    state = 1
    for _ in range(n):
        high = (state * 48271) % 2147483647
        state = (high * 48271) % 2147483647
        data.append(high * 2097152 + state % 2097152 - 2251799813685248)

    check = 0
    for i in range(rounds):
        # fmod keeps the sign of the number, as % does in the other languages.
        check += int(math.fmod(sorted(data)[i * 199999], 1000003))
    out = sorted(data)
    print(f"sort({n}): first={out[0]} mid={out[n // 2]} last={out[n - 1]} check={check}")


if __name__ == "__main__":
    main()
