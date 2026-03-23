#!/usr/bin/env python3
"""
Huffman encoding simulator for bucket-ID distributions.
Input: bucket IDs and their weights (counts or probabilities).
Output: code assignment (binary codes and bit lengths) and stats.
"""

import heapq
import sys
from collections import defaultdict


def _is_leaf(node):
    """Node is (sym, w, left, right); leaf iff left is None and right is None."""
    _, _, left, right = node
    return left is None and right is None


def build_huffman_tree(weights):
    """weights: list of (symbol, weight). Returns (root, symbol -> (code_bits, length))."""
    if not weights:
        return None, {}
    if len(weights) == 1:
        sym, w = weights[0]
        return (sym, w, None, None), {sym: (0, 1)}

    # Min-heap: (weight, tie_breaker, node_id, node).
    # When weights tie, merge internal nodes first (tie_breaker=0) so the single
    # heaviest symbol can get the 1-bit code; leaves use tie_breaker=1.
    heap = []
    for i, (sym, w) in enumerate(weights):
        node = (sym, w, None, None)
        heapq.heappush(heap, (w, 1, i, node))  # 1 = leaf

    node_id = len(weights)
    while len(heap) > 1:
        w1, _, _, left = heapq.heappop(heap)
        w2, _, _, right = heapq.heappop(heap)
        # Internal node: (None, combined_weight, left, right)
        combined = (None, w1 + w2, left, right)
        heapq.heappush(heap, (w1 + w2, 0, node_id, combined))  # 0 = internal
        node_id += 1

    _, _, _, root = heapq.heappop(heap)

    # Walk tree to assign codes. (symbol, weight, left, right)
    codes = {}

    def walk(node, code_bits, length):
        sym, w, left, right = node
        if left is None and right is None:
            codes[sym] = (code_bits, length)
            return
        if left is not None:
            walk(left, (code_bits << 1) | 0, length + 1)
        if right is not None:
            walk(right, (code_bits << 1) | 1, length + 1)

    walk(root, 0, 0)
    return root, codes


def format_code(code_bits, length):
    """Format code as binary string with leading zeros."""
    if length == 0:
        return ""
    s = bin(code_bits)[2:]
    return s.zfill(length)


def run_simulation(weights):
    """weights: list of (bucket_id, weight). Print encoding and stats."""
    total = sum(w for _, w in weights)
    if total == 0:
        print("Total weight is 0.")
        return

    root, codes = build_huffman_tree(weights)
    n = len(weights)

    print("Huffman encoding")
    print("=" * 60)
    print(f"{'Bucket':>8} {'Weight':>10} {'Frac':>8} {'Code':>12} {'Len':>4} {'Bits contrib':>12}")
    print("-" * 60)

    weighted_bits = 0.0
    for sym, w in sorted(weights, key=lambda x: -x[1]):
        code_bits, length = codes[sym]
        code_str = format_code(code_bits, length)
        frac = w / total
        contrib = frac * length
        weighted_bits += contrib
        print(f"{sym:>8} {w:>10} {frac:>7.2%} {code_str:>12} {length:>4} {contrib:>11.3f}")

    print("-" * 60)
    from math import log2
    entropy = -sum((w / total) * log2(w / total) for _, w in weights)
    print(f"Total symbols: {n}, Total weight: {total}")
    print(f"Entropy (bits/symbol): {entropy:.3f}")
    print(f"Avg code length (bits/symbol): {weighted_bits:.3f}")
    print(f"Efficiency (entropy/avg len): {entropy / weighted_bits:.3f}" if weighted_bits else "")
    print()
    return codes


def parse_distribution(s):
    """Parse 'id1:w1 id2:w2 ...' or 'lo-hi:weight' ranges into [(id, weight), ...]."""
    weights = []
    for part in s.split():
        part = part.strip()
        if ":" in part:
            a, b = part.split(":", 1)
        elif "," in part:
            a, b = part.split(",", 1)
        else:
            continue
        try:
            w = float(b.strip())
            if w <= 0:
                continue
            a = a.strip()
            if "-" in a and a.split("-")[0].strip().isdigit() and a.split("-")[1].strip().isdigit():
                lo, hi = a.split("-", 1)
                lo, hi = int(lo.strip()), int(hi.strip())
                for bid in range(lo, hi + 1):
                    weights.append((bid, w))
            else:
                bid = int(a)
                weights.append((bid, w))
        except ValueError:
            continue
    return weights


def main():
    if len(sys.argv) > 1:
        # Distribution from command line: "1:100 2:50 3:25 ..."
        s = " ".join(sys.argv[1:])
        weights = parse_distribution(s)
        if not weights:
            print("Usage: huffman_sim.py [id1:weight1 id2:weight2 ...]")
            print("   Or run with no args for built-in examples.")
            sys.exit(1)
    else:
        # Built-in examples
        print("No distribution given. Running examples.\n")
        examples = [
            ("Single dominant + 5 equal", [(0, 88), (1, 2.4), (2, 2.4), (3, 2.4), (4, 2.4), (5, 2.4)]),
            ("Two tiers: 1 then 4 equal", [(0, 70), (1, 10), (2, 10), (3, 5), (4, 5)]),
            ("Linear decay (8x growth style)", [(i, 8 ** (5 - i)) for i in range(6)]),
        ]
        for name, weights in examples:
            print(f"--- {name} ---")
            run_simulation(weights)
    if len(sys.argv) > 1:
        run_simulation(weights)


if __name__ == "__main__":
    main()
