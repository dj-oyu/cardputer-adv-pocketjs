"""Compare the JPEG IDCT's actual PIE instructions with its integer definition."""

from pathlib import Path
import random
import re

from piesim import Sim, extract_asm, load16, s16, store16


source = Path(__file__).resolve().parents[2] / "main/text/pjpg_detail.c"
asm = extract_asm(source, "void idct_pie_dot(")


def read_matrix(name):
    body = re.search(rf"\b{name}\[BLOCK\]\[BLOCK\] = \{{(.*?)\}};", source.read_text(), re.S)[1]
    values = list(map(int, re.findall(r"-?\d+", body)))
    assert len(values) == 64
    return [values[i:i + 8] for i in range(0, 64, 8)]


basis = read_matrix("basis")
columns = read_matrix("basis_columns")
assert columns == [list(col) for col in zip(*basis)]


def dot(vectors, weights):
    return [(sum(sample * weight for sample, weight in zip(lane, weights)) + 128) >> 8
            for lane in zip(*vectors)]


def pie_dot(vectors, weights):
    mem = bytearray([0x5A] * 192)
    store16(mem, 0, [x for vector in vectors for x in vector])
    store16(mem, 130, weights)
    store16(mem, 146, [128])
    before = bytes(mem)
    sim = Sim(mem)
    sim.run(asm, {"vectors": 0, "weights": 130, "rounding": 146,
                  "taps": 8, "shift": 8, "out": 160})
    assert mem[:160] == before[:160] and mem[176:] == before[176:]
    assert sim.ar["vectors"] == 128 and sim.ar["weights"] == 146
    return [s16(x) for x in load16(mem, 160, 8)]


def pixel(value):
    return max(0, min(255, value + 128))


rng = random.Random(319)
blocks = [[[value] * 8 for _ in range(8)] for value in [-8192, 0, 8192]]
blocks += [[[8192 if x * y % 3 else -8192 for x in range(8)] for y in range(8)]]
for trial in range(1024):
    amp = [16, 2048, 8192][trial % 3]
    density = [0.1, 0.5, 1][trial // 3 % 3]
    blocks.append([[rng.randint(-amp, amp) if rng.random() < density else 0
                    for _ in range(8)] for _ in range(8)])

saturated = 0
for block in blocks:
    horizontal = [pie_dot(basis, row) for row in block]
    assert horizontal == [dot(basis, row) for row in block]
    for weights in columns:
        expected = dot(horizontal, weights)
        saturated += sum(value < -32768 or value > 32767 for value in expected)
        assert list(map(pixel, pie_dot(horizontal, weights))) == list(map(pixel, expected))

assert saturated
print(f"EPUB JPEG PIE IDCT: {len(blocks)} blocks and {saturated} clipped lanes matched")
