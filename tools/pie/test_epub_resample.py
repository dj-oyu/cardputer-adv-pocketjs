"""Run the JPEG scaler's PIE column sum and compare it to scalar RGB sums."""

from pathlib import Path
import random

from piesim import Sim, extract_asm, load16


source = Path(__file__).resolve().parents[2] / "main/text/epub_resample.c"
assembly = extract_asm(source, "void sum_mcu_pie(")
rng = random.Random(517)
stride = 16 * 3
cases = 0
for row_count in range(1, 17):
    for pattern in range(20):
        start = 16
        out = 16 + 16 * stride + 16
        pixels = bytes(255 if pattern == 0 else 0 if pattern == 1 else rng.randrange(256)
                       for _ in range(row_count * stride))
        memory = bytearray([0x5A] * (out + stride * 2 + 16))
        memory[start:start + len(pixels)] = pixels
        before = bytes(memory)
        machine = Sim(memory)
        machine.run(assembly, {"input": start, "rows": row_count, "output": out})
        assert load16(memory, out, stride) == [sum(pixels[i::stride]) for i in range(stride)]
        assert memory[:out] == before[:out] and memory[out + stride * 2:] == before[out + stride * 2:]
        assert machine.ar["input"] == start + len(pixels)
        cases += 1

print(f"EPUB PIE column sums matched for {cases} MCU spans")
