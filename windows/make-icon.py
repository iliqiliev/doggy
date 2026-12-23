#!/usr/bin/env python
# License: GPLv3

# Makes the icon of kitty.exe from the PNG logos, ICO files can contain PNG images
# Usage: make-icon.py output.ico image.png...

import struct
import sys


def main() -> None:
    dest, images = sys.argv[1], [open(x, 'rb').read() for x in sys.argv[2:]]
    header = struct.pack('<HHH', 0, 1, len(images))
    offset = len(header) + 16 * len(images)
    entries, data = b'', b''
    for png in images:
        width, height = struct.unpack('>II', png[16:24])
        # 0 means 256 in the directory entries
        entries += struct.pack('<BBBBHHII', width % 256, height % 256, 0, 0, 1, 32, len(png), offset + len(data))
        data += png
    with open(dest, 'wb') as f:
        f.write(header + entries + data)


if __name__ == '__main__':
    main()
