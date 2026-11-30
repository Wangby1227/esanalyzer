"""从 Annex-B 流里删掉指定的 NAL（默认删一个 P 帧），用来验证 POC/丢帧检测。"""
import sys


def split(data):
    starts, i, n = [], 0, len(data)
    while i + 2 < n:
        if data[i] == 0 and data[i + 1] == 0 and data[i + 2] == 1:
            starts.append(i)
            i += 3
        else:
            i += 1
    out = []
    for k, s in enumerate(starts):
        h = s + 3
        e = starts[k + 1] if k + 1 < len(starts) else n
        while e > h and data[e - 1] == 0:
            e -= 1
        out.append(data[h:e])
    return out


src, dst = sys.argv[1], sys.argv[2]
drop = int(sys.argv[3]) if len(sys.argv) > 3 else 10

nals = split(open(src, "rb").read())
print(f"{len(nals)} NALs, dropping index {drop} (type {nals[drop][0] & 0x1F}, {len(nals[drop])} bytes)")

out = bytearray()
for i, nal in enumerate(nals):
    if i == drop:
        continue
    out += b"\x00\x00\x00\x01"
    out += nal
open(dst, "wb").write(out)
print(f"-> {len(out)} bytes")
