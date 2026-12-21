#!/usr/bin/env python3
"""Publish a results directory to pastila.nl, or import a published one.

  ./publish.py [results/<arch>-<host>]   upload; prints the URL (default: the only/newest
                                               results/<arch>-<host> dir of this machine)
  ./publish.py get URL [--into results]  download and extract into results/<arch>-<host>/

Same storage protocol as pastila.py (github.com/ClickHouse/pastila): the payload is a tar
of the directory, gzip-compressed, encrypted with AES-CTR when the `cryptography` module is
available (key in the URL's #anchor, never sent to the server), base64-encoded, and
INSERTed with its sipHash128. Without `cryptography` the paste is uploaded unencrypted.
Python standard library only otherwise.
"""
import base64
import gzip
import io
import json
import os
import re
import socket
import sys
import tarfile
import urllib.request

ENDPOINT = "https://uzg8q0g12h.eu-central-1.aws.clickhouse.cloud/?user=paste"
ROOT = os.path.dirname(os.path.abspath(__file__))
LIMIT = 10 * 1024 * 1024  # server-side CHECK length(content) < 10 MiB


# Adapted from `sipHash128` in Pastila, with explicit 64-bit arithmetic.
# Copyright 2016-2024 ClickHouse, Inc. Apache License 2.0 (licenses/Apache-2.0.txt).
def sip_hash128(m: bytes) -> str:
    mask = (1 << 64) - 1

    def rotl(v, i, b):
        v[i] = ((v[i] << b) & mask) | ((v[i] & mask) >> (64 - b))

    def compress(v):
        v[0] = (v[0] + v[1]) & mask
        v[2] = (v[2] + v[3]) & mask
        rotl(v, 1, 13)
        rotl(v, 3, 16)
        v[1] ^= v[0]
        v[3] ^= v[2]
        rotl(v, 0, 32)
        v[2] = (v[2] + v[1]) & mask
        v[0] = (v[0] + v[3]) & mask
        rotl(v, 1, 17)
        rotl(v, 3, 21)
        v[1] ^= v[2]
        v[3] ^= v[0]
        rotl(v, 2, 32)

    v = [0x736f6d6570736575, 0x646f72616e646f6d, 0x6c7967656e657261, 0x7465646279746573]
    off = 0
    while off < len(m) - 7:
        w = int.from_bytes(m[off:off + 8], "little")
        v[3] ^= w
        compress(v)
        compress(v)
        v[0] ^= w
        off += 8
    buf = bytearray(8)
    buf[:len(m) - off] = m[off:]
    buf[7] = len(m) & 0xFF
    w = int.from_bytes(buf, "little")
    v[3] ^= w
    compress(v)
    compress(v)
    v[0] ^= w
    v[2] ^= 0xFF
    for _ in range(4):
        compress(v)
    h = ((v[0] ^ v[1]) & mask) + (((v[2] ^ v[3]) & mask) << 64)
    s = "{:032x}".format(h)
    return "".join(s[i:i + 2] for i in range(30, -2, -2))


def post(body: str) -> bytes:
    req = urllib.request.Request(ENDPOINT, data=body.encode(), method="POST")
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def aes_ctr(data: bytes, key: bytes) -> bytes:
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    c = Cipher(algorithms.AES(key), modes.CTR(b"\x00" * 16)).encryptor()
    return c.update(data) + c.finalize()


def default_dir():
    arch = os.uname().machine
    cands = [os.path.join(ROOT, "results", f"{arch}-{socket.gethostname().split('.')[0]}")]
    cands += sorted((d for d in __import__("glob").glob(os.path.join(ROOT, "results", f"{arch}-*"))
                     if os.path.isdir(d) and not d.endswith(("-quick", "-qemu"))), key=os.path.getmtime, reverse=True)
    for d in cands:
        if os.path.isdir(d):
            return d
    sys.exit(f"no results/{arch}-<host> directory; run ./run-check.sh and ./run-bench.sh first")


def upload(d):
    d = os.path.normpath(d)
    tag = os.path.basename(d)
    names = sorted(os.listdir(d))
    if not any(n.startswith("bench") for n in names):
        print(f"warning: {d} has no bench*.csv (benchmark not run yet?)", file=sys.stderr)
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w") as t:
        for n in names:
            if n.endswith((".csv", ".txt", ".stderr")):
                t.add(os.path.join(d, n), arcname=f"{tag}/{n}")
    data = gzip.compress(raw.getvalue(), compresslevel=9)
    anchor = ""
    try:
        key = os.urandom(16)
        data = aes_ctr(data, key)
        anchor = "#" + base64.b64encode(key).decode()
        encrypted = True
    except ImportError:
        print("note: python 'cryptography' not installed, uploading UNENCRYPTED "
              "(results contain hostname, CPU model, kernel; nothing else)", file=sys.stderr)
        encrypted = False
    content = base64.b64encode(data)
    if len(content) >= LIMIT:
        sys.exit(f"payload {len(content)} bytes exceeds pastila's 10 MiB limit")
    h = sip_hash128(content)
    payload = json.dumps({"fingerprint_hex": "cafebabe", "hash_hex": h, "content": content.decode(),
                          "is_encrypted": encrypted})
    post(f"INSERT INTO data (fingerprint_hex, hash_hex, content, is_encrypted) FORMAT JSONEachRow {payload}")
    url = f"https://pastila.nl/?cafebabe/{h}.gz{anchor}"
    print(f"{tag}: {len(names)} files, {len(content) // 1024} KiB uploaded", file=sys.stderr)
    print(url)


def download(url, into):
    m = re.match(r"^(?:https?://pastila\.nl/)?\??([a-f0-9]{8})/([a-f0-9]{32})((?:\.[a-z0-9]+)*)(?:#(.+))?$", url.strip())
    if not m:
        sys.exit("bad pastila URL")
    fp, h, ext, key = m.groups()
    j = json.loads(post(f"SELECT content, is_encrypted FROM data_view(fingerprint = '{fp}', hash = '{h}') FORMAT JSON"))
    if j.get("rows") != 1:
        sys.exit("paste not found")
    content, encrypted = j["data"][0]["content"], j["data"][0]["is_encrypted"]
    data = base64.b64decode(content)
    if encrypted:
        if not key:
            sys.exit("paste is encrypted but the URL has no #key")
        if key.endswith("GCM"):
            from cryptography.hazmat.primitives.ciphers.aead import AESGCM
            k = base64.b64decode(key[:-3])
            data = AESGCM(k).decrypt(k[:12], data, None)
        else:
            data = aes_ctr(data, base64.b64decode(key))
    if ".gz" in ext:
        data = gzip.decompress(data)
    with tarfile.open(fileobj=io.BytesIO(data), mode="r") as t:
        members = t.getmembers()
        for mem in members:
            p = os.path.normpath(mem.name)
            if not mem.isfile() or p.startswith("..") or os.path.isabs(p) or p.count(os.sep) != 1:
                sys.exit(f"refusing unexpected archive member {mem.name!r}")
            if not re.fullmatch(r"[A-Za-z0-9_.-]+", os.path.dirname(p) + os.path.basename(p)):
                sys.exit(f"refusing unexpected archive member {mem.name!r}")
        os.makedirs(into, exist_ok=True)
        for mem in members:
            dst = os.path.join(into, os.path.normpath(mem.name))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with t.extractfile(mem) as src, open(dst, "wb") as out:
                out.write(src.read())
    tags = sorted({os.path.dirname(os.path.normpath(m.name)) for m in members})
    print("imported:", ", ".join(os.path.join(into, x) for x in tags))


def main():
    a = sys.argv[1:]
    if a and a[0] == "get":
        if len(a) < 2:
            sys.exit(__doc__)
        into = a[a.index("--into") + 1] if "--into" in a else os.path.join(ROOT, "results")
        download(a[1], into)
    elif len(a) <= 1 and not (a and a[0].startswith("-")):
        upload(a[0] if a else default_dir())
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
