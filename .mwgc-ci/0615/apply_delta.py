import base64, hashlib, json, lzma, pathlib, sys
root=pathlib.Path(sys.argv[1])
parts=pathlib.Path(__file__).parent
sha=lambda b: hashlib.sha256(b).hexdigest()
def tree_digest():
    files=sorted((p for p in root.rglob("*") if p.is_file()), key=lambda p: tuple(p.relative_to(root).as_posix().split("/")))
    manifest="".join(f"{sha(p.read_bytes())}  {p.relative_to(root).as_posix()}\n" for p in files)
    return len(files), sha(manifest.encode("utf-8"))
assert tree_digest()==(67,"025717b7905b7f70f2728c302f5fdd524dee003f48a375a74345d815c2efca4e"), "Exact 0.6.14 source tree mismatch"
delta=base64.b64decode("".join((parts/f"delta.part{i:02}").read_text().strip() for i in range(7)), validate=True)
assert sha(delta)=="e709e42a88e770e38c69409e44c9bd3ef0eb2fc83f18af9575254ed8839853f5", "Delta checksum mismatch"
changes=json.loads(lzma.decompress(delta))
assert len(changes)==18
for rel,(before,after,ops) in changes.items():
    f=root/rel
    data=f.read_bytes() if f.exists() else b""
    assert sha(data)==before, f"Baseline mismatch: {rel}"
    for start,end,replacement in reversed(ops):
        data=data[:start]+replacement.encode("utf-8")+data[end:]
    assert sha(data)==after, f"Output checksum mismatch: {rel}"
    f.parent.mkdir(parents=True, exist_ok=True)
    f.write_bytes(data)
    print(f"Verified {rel}: {after}")
assert tree_digest()==(72,"f0737d2b82ffb506c68d1c9760a67461359f8ad4d27809558272744c5f53a75c"), "Exact 0.6.15 source tree mismatch"
print("All 72 candidate source files are byte-identical to the local 0.6.15 source package.")
