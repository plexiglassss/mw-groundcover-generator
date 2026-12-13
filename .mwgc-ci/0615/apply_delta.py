import base64, hashlib, json, lzma, pathlib, sys
root=pathlib.Path(sys.argv[1])
parts=pathlib.Path(__file__).parent
sha=lambda b: hashlib.sha256(b).hexdigest()
delta=base64.b64decode("".join((parts / f"delta.part{i:02}").read_text().strip() for i in range(5)), validate=True)
assert sha(delta)=="a9ce2e7a212eb8c3622dff7ac3c6aa3c5f29e269922472b1c085b0ea9bcae6a0", "Delta checksum mismatch"
files=json.loads(lzma.decompress(delta))
assert len(files)==15
for rel,(before,after,ops) in files.items():
    f=root/rel
    data=f.read_bytes() if f.exists() else b""
    assert sha(data)==before, f"Baseline mismatch: {rel}"
    for start,end,replacement in reversed(ops):
        data=data[:start]+replacement.encode("utf-8")+data[end:]
    assert sha(data)==after, f"Output checksum mismatch: {rel}"
    f.parent.mkdir(parents=True, exist_ok=True)
    f.write_bytes(data)
    print(f"Verified {rel}: {after}")
print("All 15 changed source files match the locally tested 0.6.15 source.")
