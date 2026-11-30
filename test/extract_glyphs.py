"""扫描 src/ 下所有字符串字面量里的非 ASCII 字符，输出给 ImGui 字体用的字符集。

手工维护字符表已经漏过两次（"帧""裸"），用这个脚本生成就不会漏。
"""
import glob
import re
import sys

chars = set()
files = sorted(glob.glob("src/**/*.cpp", recursive=True) +
               glob.glob("src/**/*.hpp", recursive=True))

literal = re.compile(r'"((?:[^"\\]|\\.)*)"')
for path in files:
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    for m in literal.finditer(text):
        for ch in m.group(1):
            if ord(ch) > 127:
                chars.add(ch)

out = "".join(sorted(chars))
print(f"// {len(chars)} chars from {len(files)} files")
print(out)

if len(sys.argv) > 1:
    with open(sys.argv[1], "w", encoding="utf-8") as fh:
        fh.write(out)
    print("written", sys.argv[1])
