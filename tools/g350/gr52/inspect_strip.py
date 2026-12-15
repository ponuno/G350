"""Summarize a GR52 strip ZIP without extracting its files or requiring Pillow."""

import argparse
from pathlib import Path
import re
from zipfile import ZipFile


def read_one(archive, name):
    hits = [entry for entry in archive.infolist()
            if entry.filename.replace("\\", "/").split("/")[-1] == name]
    if len(hits) != 1 or hits[0].file_size > 16 * 1024 * 1024:
        raise ValueError(f"Expected one {name} up to 16 MiB per archive")
    return archive.read(hits[0])


def inspect(path):
    with ZipFile(path) as archive:
        lines = read_one(archive, "index.txt").decode().splitlines()
        draws = read_one(archive, "draws.txt").decode().splitlines()
        ppm = read_one(archive, "pairs.ppm")
    pairs = [line for line in lines if line.startswith("pair=")]
    header = f"P6\n320 {90 * len(pairs)}\n255\n".encode()
    if not pairs or not ppm.startswith(header) or len(ppm) != len(header) + len(pairs) * 90 * 960:
        raise ValueError("Strip dimensions or byte length disagree with index.txt")
    high = sum(any(int(i) >= 64 for i in re.findall(r">(\d+)", line)) for line in draws)
    print(f"{path.name}  {lines[0].split()[0]}  draws={len(draws)}  draws with index >=64: {high}")
    nulls = [re.findall(r" s[0-9]+=([0-9A-F]{8})/null", line) for line in draws]
    null_draws = sum(any(addr != "00000000" for addr in row) for row in nulls)
    local_draws = sum(any(int(i) >= 256 for i in re.findall(r"/([0-9]+)>", line)) for line in draws)
    print(f"Draws with nonzero address bound to null: {null_draws}  with local images: {local_draws}")
    for line in lines:
        if " limit_misses=" in line:
            print(line)
    print("pair draw  EDRAM -> destination   distinct RGB (src/dst)   last PS before resolve")
    shaders = {}
    for line in draws:
        fields = dict(item.split("=", 1) for item in line.split() if "=" in item)
        shaders[fields["draw"]] = fields["ps"]
    for i, line in enumerate(pairs):
        fields = dict(item.split("=", 1) for item in line.split() if "=" in item)
        if int(fields["pair"]) != i:
            raise ValueError("Unexpected pair order")
        start = len(header) + i * 90 * 960
        colors = []
        for side in (0, 480):
            pixels = set()
            for row in range(start + side, start + side + 90 * 960, 960):
                pixels.update(ppm[j:j+3] for j in range(row, row + 480, 3))
            colors.append("black" if pixels == {bytes(3)} else str(len(pixels)))
        dest = line.split(" -> ")[1].split()[0]
        print(f"{i:02}  {fields['draws']:>5}  {fields['edram']:>5} -> {dest}        "
              f"{colors[0]:>5} / {colors[1]:<5}       {shaders.get(fields['draws'], '-')}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archives", type=Path, nargs="+")
    for archive_path in parser.parse_args().archives:
        inspect(archive_path)
