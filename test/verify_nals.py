"""比较两个 Annex-B 文件的 NAL 载荷是否逐字节一致（忽略 start code 长度差异）。"""
import sys


def nals(path):
    d = open(path, "rb").read()
    starts, i, n = [], 0, len(d)
    while i + 2 < n:
        if d[i] == 0 and d[i + 1] == 0 and d[i + 2] == 1:
            starts.append(i)
            i += 3
        else:
            i += 1
    out = []
    for k, s in enumerate(starts):
        h = s + 3
        e = starts[k + 1] if k + 1 < len(starts) else n
        while e > h and d[e - 1] == 0:
            e -= 1
        out.append(d[h:e])
    return out


a, b = nals(sys.argv[1]), nals(sys.argv[2])
print(f"nal count: {len(a)} vs {len(b)}")
same_size = [len(x) for x in a] == [len(x) for x in b]
print(f"payload sizes identical: {same_size}")
print(f"payload bytes identical: {a == b}")
if not same_size:
    for i, (x, y) in enumerate(zip(a, b)):
        if len(x) != len(y):
            print(f"  first size mismatch at nal {i}: {len(x)} vs {len(y)}")
            break
