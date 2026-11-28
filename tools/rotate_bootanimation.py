#!/usr/bin/env python3
"""Pre-rotate a trimmed Android boot animation and its complete canvas."""

from __future__ import annotations

import argparse
import re
import subprocess
import tempfile
import zipfile
from pathlib import Path


TRIM_LINE = re.compile(r"^(\d+)x(\d+)\+(-?\d+)\+(-?\d+)$")


def rotate_trim(
    text: str,
    canvas_width: int,
    canvas_height: int,
    direction: str,
) -> str:
    output: list[str] = []
    for raw_line in text.splitlines():
        match = TRIM_LINE.fullmatch(raw_line.strip())
        if match is None:
            raise ValueError(f"invalid trim line: {raw_line!r}")
        width, height, x, y = (int(value) for value in match.groups())
        rotated_width, rotated_height = height, width
        if direction == "clockwise":
            # Rotate the rectangle with the complete source canvas. Rotating
            # only around each trim's center breaks frames which contain both
            # the centered G and the lower "Powered by Android" artwork.
            rotated_x = canvas_height - y - height
            rotated_y = x
        else:
            rotated_x = y
            rotated_y = canvas_width - x - width
        if not (
            0 <= rotated_x
            and 0 <= rotated_y
            and rotated_x + rotated_width <= canvas_height
            and rotated_y + rotated_height <= canvas_width
        ):
            raise ValueError(
                "rotated trim leaves canvas: "
                f"{rotated_width}x{rotated_height}+{rotated_x}+{rotated_y}"
            )
        output.append(
            f"{rotated_width}x{rotated_height}+{rotated_x}+{rotated_y}"
        )
    return "\n".join(output) + "\n"


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument(
        "--direction",
        choices=("clockwise", "counterclockwise"),
        required=True,
    )
    args = parser.parse_args()

    degrees = "90" if args.direction == "clockwise" else "-90"
    with zipfile.ZipFile(args.source, "r") as source_zip:
        desc = source_zip.read("desc.txt").decode("utf-8")
        first_line = desc.splitlines()[0].split()
        if len(first_line) < 2:
            raise ValueError("invalid boot-animation canvas description")
        source_canvas_width, source_canvas_height = (
            int(first_line[0]),
            int(first_line[1]),
        )
        desc_lines = desc.splitlines()
        first_line[0] = str(source_canvas_height)
        first_line[1] = str(source_canvas_width)
        desc_lines[0] = " ".join(first_line)
        rotated_desc = "\n".join(desc_lines) + "\n"

        args.output.parent.mkdir(parents=True, exist_ok=True)
        # Stage beside the destination so the final replace remains atomic even
        # when the Android source checkout and /tmp are on different filesystems.
        with tempfile.TemporaryDirectory(
            prefix=".tb132fu-bootanimation-", dir=args.output.parent
        ) as temp_dir:
            temp_root = Path(temp_dir)
            staged_output = temp_root / "bootanimation.zip"
            with zipfile.ZipFile(
                staged_output, "w", compression=zipfile.ZIP_STORED
            ) as output_zip:
                # BootAnimation::preloadZip() appends frames in ZIP iteration
                # order and does not sort their names. The retained Pixel ZIP
                # has a scrambled central-directory order, so preserving it
                # makes playback jump backward and forward through the frame
                # sequence. Emit a canonical filename order here.
                for info in sorted(
                    source_zip.infolist(), key=lambda item: item.filename
                ):
                    data = source_zip.read(info.filename)
                    if info.filename == "desc.txt":
                        data = rotated_desc.encode("utf-8")
                    elif info.filename.endswith("/trim.txt"):
                        data = rotate_trim(
                            data.decode("utf-8"),
                            source_canvas_width,
                            source_canvas_height,
                            args.direction,
                        ).encode("utf-8")
                    elif info.filename.endswith(".png"):
                        source_frame = temp_root / "source.png"
                        rotated_frame = temp_root / "rotated.png"
                        source_frame.write_bytes(data)
                        subprocess.run(
                            [
                                "magick",
                                str(source_frame),
                                "-rotate",
                                degrees,
                                "-strip",
                                str(rotated_frame),
                            ],
                            check=True,
                        )
                        data = rotated_frame.read_bytes()

                    output_info = zipfile.ZipInfo(
                        info.filename, date_time=info.date_time
                    )
                    output_info.compress_type = zipfile.ZIP_STORED
                    output_info.external_attr = info.external_attr
                    output_info.create_system = info.create_system
                    output_zip.writestr(output_info, data)
            staged_output.replace(args.output)


if __name__ == "__main__":
    main()
