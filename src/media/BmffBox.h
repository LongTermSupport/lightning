#pragma once

#include <QByteArray>

#include <cstring>

namespace lightning::bmff {

struct Box {
    qsizetype offset = 0;
    qsizetype payload = 0;
    qsizetype size = 0;
    bool ok = false;
};

inline quint32 be32(const QByteArray &bytes, qsizetype at)
{
    const auto u8 = [&bytes](qsizetype i) {
        return quint32(static_cast<unsigned char>(bytes.at(i)));
    };
    return (u8(at) << 24) | (u8(at + 1) << 16) | (u8(at + 2) << 8) | u8(at + 3);
}

inline quint64 be64(const QByteArray &bytes, qsizetype at)
{
    return (quint64(be32(bytes, at)) << 32) | quint64(be32(bytes, at + 4));
}

// Size 0 runs to `limit`; size 1 carries a 64-bit largesize after the type.
// Every extent is checked before it is returned.
inline bool readBox(const QByteArray &bytes, qsizetype offset, qsizetype limit,
                    Box &out)
{
    if (offset < 0 || limit > bytes.size() || offset + 8 > limit)
        return false;
    quint64 size = be32(bytes, offset);
    qsizetype header = 8;
    if (size == 1) {
        if (offset + 16 > limit)
            return false;
        size = be64(bytes, offset + 8);
        header = 16;
    } else if (size == 0) {
        size = quint64(limit - offset);
    }
    if (size < quint64(header) || quint64(offset) + size > quint64(limit))
        return false;
    out.offset = offset;
    out.payload = offset + header;
    out.size = qsizetype(size);
    out.ok = true;
    return true;
}

inline bool typeIs(const QByteArray &bytes, const Box &box, const char *type)
{
    if (!box.ok || box.offset + 8 > bytes.size())
        return false;
    return std::memcmp(bytes.constData() + box.offset + 4, type, 4) == 0;
}

// An ftyp box needs a declared 32/64-bit size of at least the 16 bytes that
// hold size, type, major brand and minor version. Size 0 would make the
// declared extent the rest of the file, where a brand in the media data could
// be mistaken for a container brand, so it is refused here.
inline bool validFtyp(const QByteArray &bytes, Box &out)
{
    if (bytes.size() < 16 || be32(bytes, 0) == 0)
        return false;
    if (!readBox(bytes, 0, bytes.size(), out))
        return false;
    return typeIs(bytes, out, "ftyp") && out.size >= 16;
}

inline bool ftypHasBrand(const QByteArray &bytes, const char *brand)
{
    Box ftyp;
    if (!validFtyp(bytes, ftyp))
        return false;
    if (std::memcmp(bytes.constData() + ftyp.payload, brand, 4) == 0)
        return true;
    const qsizetype end = ftyp.offset + ftyp.size;
    for (qsizetype at = ftyp.payload + 8; at + 4 <= end; at += 4) {
        if (std::memcmp(bytes.constData() + at, brand, 4) == 0)
            return true;
    }
    return false;
}

}
