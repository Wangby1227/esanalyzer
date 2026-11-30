"""把 Annex-B 码流转成 AVCC（4 字节长度前缀），用来测 --avcc 和 --export-es 回环。"""
import sys


def split_annexb(data):
    nals, starts, i, n = [], [], 0, len(data)
    while i + 2 < n:
        if data[i] == 0 and data[i + 1] == 0 and data[i + 2] == 1:
            starts.append(i)
            i += 3
        else:
            i += 1
    for k, s in enumerate(starts):
        hdr = s + 3
        e = starts[k + 1] if k + 1 < len(starts) else n
        while e > hdr and data[e - 1] == 0:   # 去掉 trailing zero
            e -= 1
        if e > hdr:
            nals.append(data[hdr:e])
    return nals


src, dst = sys.argv[1], sys.argv[2]
nals = split_annexb(open(src, "rb").read())
out = bytearray()
for nal in nals:
    out += len(nal).to_bytes(4, "big")
    out += nal
open(dst, "wb").write(out)
print(f"{len(nals)} NALs -> {len(out)} bytes")
