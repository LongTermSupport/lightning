import struct
import sys

# rust-lld emits PT_GNU_STACK with p_align=0; give it the alignment GNU ld
# would emit so stack-alignment checks see a well-formed segment.
PT_GNU_STACK = 0x6474E551

path = sys.argv[1]
with open(path, "r+b") as f:
    head = f.read(64)
    if len(head) < 64 or head[:4] != b"\x7fELF" or head[4] != 2 or head[5] != 1:
        sys.exit(0)
    phoff = struct.unpack_from("<Q", head, 32)[0]
    phentsize, phnum = struct.unpack_from("<HH", head, 54)
    for i in range(phnum):
        f.seek(phoff + i * phentsize)
        phdr = f.read(56)
        if len(phdr) < 56:
            break
        if struct.unpack_from("<I", phdr, 0)[0] == PT_GNU_STACK:
            f.seek(phoff + i * phentsize + 48)
            f.write(struct.pack("<Q", 0x10))
            break
