import struct, pathlib

root = pathlib.Path(r"F:\cstimer-shell\src")
frames = [16, 24, 32, 48, 64, 128, 256]
blobs = []
for s in frames:
    p = root / "icon_tmp" / f"{s}.png"
    blobs.append(p.read_bytes())

header = struct.pack("<HHH", 0, 1, len(frames))
entries = b""
offset = 6 + 16 * len(frames)
for s, blob in zip(frames, blobs):
    dim = 0 if s >= 256 else s
    entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(blob), offset)
    offset += len(blob)

(root / "app.ico").write_bytes(header + entries + b"".join(blobs))
print("app.ico bytes:", (root / "app.ico").stat().st_size)
