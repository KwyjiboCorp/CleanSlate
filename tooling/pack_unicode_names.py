"""Pack the Unicode Character Database's extracted/DerivedName.txt for the symbol picker."""
import argparse
from pathlib import Path


def write_number(output, number):
    while number >= 128:
        output.append((number & 127) | 128)
        number >>= 7
    output.append(number)


def pack(lines):
    output = bytearray()
    last_start = 0
    last_name = ""
    for line in lines:
        row = line.partition("#")[0].strip()
        if not row:
            continue
        points, name = (part.strip() for part in row.split(";"))
        start, _, end = points.partition("..")
        first = int(start, 16)
        last = int(end or start, 16)
        prefix = 0
        while prefix < min(len(name), len(last_name)) and name[prefix] == last_name[prefix]:
            prefix += 1
        tail = name[prefix:].encode("ascii")
        write_number(output, first - last_start)
        write_number(output, last - first)
        output.extend((prefix, len(tail)))
        output.extend(tail)
        last_start, last_name = first, name
    return output


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("derived_names", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.write_bytes(pack(args.derived_names.read_text(encoding="utf-8").splitlines()))
