import sys
from collections import defaultdict

# 20-step matplotlib "coolwarm" colormap (blue -> red), matching
# [int(255 * v) for v in plt.get_cmap("coolwarm")(i / 19)[:3]] for i in range(20).
COOLWARM_20: tuple[tuple[int, int, int], ...] = (
    (58, 76, 192),
    (73, 98, 211),
    (90, 120, 227),
    (108, 142, 241),
    (126, 161, 249),
    (145, 179, 254),
    (163, 193, 254),
    (182, 206, 249),
    (198, 214, 241),
    (214, 219, 228),
    (227, 217, 211),
    (238, 207, 190),
    (244, 194, 170),
    (247, 177, 148),
    (245, 158, 127),
    (238, 135, 106),
    (229, 112, 87),
    (215, 84, 68),
    (198, 53, 52),
    (179, 3, 38),
)


def get_color_gradient(num_items: int) -> tuple[int, int, int]:
    idx = min(max(num_items - 1, 0), len(COOLWARM_20) - 1)
    return COOLWARM_20[idx]


def main() -> None:
    x = defaultdict(list)

    for line in sys.stdin:
        line_split = line.split()
        x[line_split[1]].append(line_split[0])

    for a, b in x.items():
        red, green, blue = get_color_gradient(len(b))
        print(f"{a}\t{','.join(b)}\t{len(b)}\t{red},{green},{blue}")


if __name__ == "__main__":
    main()
