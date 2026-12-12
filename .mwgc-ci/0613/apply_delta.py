import base64, hashlib, json, lzma, pathlib, sys
root=pathlib.Path(sys.argv[1])
parts=pathlib.Path(__file__).parent
sha=lambda b: hashlib.sha256(b).hexdigest()
delta=base64.b64decode("".join((parts / f"delta.part{i:02}").read_text().strip() for i in range(6)), validate=True)
assert sha(delta)=="f499c69a4af0212d17043d179a15814672e5f3b7dfc07e7cffcb82b89ede5f08", "Delta checksum mismatch"
for rel,(before,after,ops) in json.loads(lzma.decompress(delta)).items():
    f=root/rel
    data=f.read_bytes() if f.exists() else b""
    assert sha(data)==before, f"Baseline mismatch: {rel}"
    for start,end,replacement in reversed(ops):
        data=data[:start]+replacement.encode("utf-8")+data[end:]
    assert sha(data)==after, f"Output checksum mismatch: {rel}"
    f.parent.mkdir(parents=True, exist_ok=True)
    f.write_bytes(data)
    print(f"Verified {rel}: {after}")
print("All changed source files match the tested 0.6.13 source.")
