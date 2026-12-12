import struct
import sys

# rust-lld emits PT_GNU_STACK with p_align=0; give it the alignment GNU ld
# would emit so stack-alignment checks see a well-formed segment.
PT_GNU_STACK = 0x6474E551


def fail(message):
    print(f"PatchGnuStackAlign: {message}", file=sys.stderr)
    sys.exit(2)


path = sys.argv[1]
with open(path, "r+b") as f:
    head = f.read(16)
    if head[:4] == b"\x7fELF" and len(head) < 16:
        fail(f"{path}: truncated ELF identification")
    if len(head) < 16 or head[:4] != b"\x7fELF":
        sys.exit(0)
    ei_class, ei_data = head[4], head[5]
    if ei_data != 1:
        fail(f"{path}: big-endian ELF is not supported")
    def read_exact(count):
        data = f.read(count)
        if len(data) < count:
            fail(f"{path}: truncated ELF header")
        return data

    if ei_class == 2:
        f.seek(32)
        phoff = struct.unpack("<Q", read_exact(8))[0]
        f.seek(54)
        phentsize, phnum = struct.unpack("<HH", read_exact(4))
        align_offset, align_size, phdr_size = 48, 8, 56
    elif ei_class == 1:
        f.seek(28)
        phoff = struct.unpack("<I", read_exact(4))[0]
        f.seek(42)
        phentsize, phnum = struct.unpack("<HH", read_exact(4))
        align_offset, align_size, phdr_size = 28, 4, 32
    else:
        fail(f"{path}: unknown ELF class {ei_class}")
    if phnum == 0xFFFF:
        fail(f"{path}: extended program header count is not supported")
    if phentsize < phdr_size:
        fail(f"{path}: program header entry size {phentsize} too small")
    for i in range(phnum):
        offset = phoff + i * phentsize
        f.seek(offset)
        phdr = f.read(phdr_size)
        if len(phdr) < phdr_size:
            fail(f"{path}: truncated program header at index {i}")
        if struct.unpack_from("<I", phdr, 0)[0] == PT_GNU_STACK:
            f.seek(offset + align_offset)
            f.write(struct.pack("<Q" if align_size == 8 else "<I", 0x10))
            sys.exit(0)
    fail(f"{path}: no PT_GNU_STACK segment")
