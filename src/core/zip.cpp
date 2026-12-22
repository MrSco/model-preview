#include "zip.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace {

[[noreturn]] void Fail(const char* msg) { throw std::runtime_error(msg); }

uint16_t U16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
uint64_t U64(const uint8_t* p) { return uint64_t(U32(p)) | (uint64_t(U32(p + 4)) << 32); }

// ---------------------------------------------------------------- inflate (RFC 1951)

struct Bits {
    const uint8_t* p;
    const uint8_t* end;
    uint64_t buf = 0;
    int cnt = 0;
    size_t padded = 0;  // zero bytes fed past the end of input

    void refill() {
        while (cnt <= 56) {
            uint64_t b = 0;
            if (p < end) b = *p++;
            else if (++padded > 64) Fail("deflate stream truncated");
            buf |= b << cnt;
            cnt += 8;
        }
    }
    uint32_t get(int n) {
        if (n == 0) return 0;
        if (cnt < n) refill();
        uint32_t v = uint32_t(buf & ((1ull << n) - 1));
        buf >>= n;
        cnt -= n;
        return v;
    }
};

constexpr int kFastBits = 10;

struct Huff {
    uint16_t count[16];
    uint16_t sym[320];
    uint16_t fast[1 << kFastBits];

    void build(const uint8_t* len, int n) {
        std::memset(count, 0, sizeof(count));
        for (int i = 0; i < n; i++) count[len[i]]++;
        count[0] = 0;
        int left = 1;
        for (int l = 1; l <= 15; l++) {
            left = (left << 1) - count[l];
            if (left < 0) Fail("bad huffman code");
        }
        uint16_t offs[16];
        offs[1] = 0;
        for (int l = 1; l < 15; l++) offs[l + 1] = uint16_t(offs[l] + count[l]);
        for (int i = 0; i < n; i++)
            if (len[i]) sym[offs[len[i]]++] = uint16_t(i);

        std::memset(fast, 0, sizeof(fast));
        uint32_t code = 0;
        int idx = 0;
        for (int l = 1; l <= 15; l++) {
            for (int k = 0; k < count[l]; k++, idx++) {
                if (l <= kFastBits) {
                    uint32_t r = 0;
                    for (int b = 0; b < l; b++) r |= ((code >> b) & 1u) << (l - 1 - b);
                    for (uint32_t j = r; j < (1u << kFastBits); j += 1u << l)
                        fast[j] = uint16_t((l << 9) | sym[idx]);
                }
                code++;
            }
            code <<= 1;
        }
    }

    int decode(Bits& b) const {
        if (b.cnt < 16) b.refill();
        uint16_t e = fast[b.buf & ((1u << kFastBits) - 1)];
        if (e) {
            int l = e >> 9;
            b.buf >>= l;
            b.cnt -= l;
            return e & 511;
        }
        int code = 0, first = 0, index = 0;
        for (int l = 1; l <= 15; l++) {
            code |= int((b.buf >> (l - 1)) & 1);
            int c = count[l];
            if (code - c < first) {
                b.buf >>= l;
                b.cnt -= l;
                return sym[index + (code - first)];
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        Fail("bad huffman symbol");
    }
};

const uint16_t kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                               35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                               3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

}  // namespace

std::vector<uint8_t> Inflate(const uint8_t* src, size_t n, size_t expectedSize, size_t maxSize) {
    Bits bits{src, src + n};
    // Deflate can't shrink data more than about 1032:1, so don't believe a claim beyond that.
    const size_t most = n < maxSize / 1040 ? n * 1040 + 1024 : maxSize;
    std::vector<uint8_t> out(std::min(expectedSize ? expectedSize : n * 4 + 1024, std::min(most, maxSize)));
    size_t pos = 0;
    auto ensure = [&](size_t extra) {  // extra is at most 65535
        if (extra <= out.size() - pos) return;
        if (extra > maxSize - pos) Fail("zip entry too large");
        const size_t need = pos + extra;
        out.resize(need > maxSize / 2 ? maxSize : need * 2);
    };

    auto lit = std::make_unique<Huff>();
    auto dist = std::make_unique<Huff>();

    bool last = false;
    while (!last) {
        last = bits.get(1) != 0;
        uint32_t type = bits.get(2);
        if (type == 0) {
            int r = bits.cnt & 7;
            bits.buf >>= r;
            bits.cnt -= r;
            uint32_t len = bits.get(16);
            uint32_t nlen = bits.get(16);
            if ((len ^ 0xFFFF) != nlen) Fail("bad stored block");
            ensure(len);
            while (len && bits.cnt >= 8) {
                out[pos++] = uint8_t(bits.get(8));
                len--;
            }
            if (size_t(bits.end - bits.p) < len) Fail("stored block truncated");
            std::memcpy(out.data() + pos, bits.p, len);
            bits.p += len;
            pos += len;
            continue;
        }
        if (type == 1) {
            uint8_t l[288];
            int i = 0;
            for (; i < 144; i++) l[i] = 8;
            for (; i < 256; i++) l[i] = 9;
            for (; i < 280; i++) l[i] = 7;
            for (; i < 288; i++) l[i] = 8;
            lit->build(l, 288);
            uint8_t d[30];
            std::memset(d, 5, sizeof(d));
            dist->build(d, 30);
        } else if (type == 2) {
            int hlit = int(bits.get(5)) + 257;
            int hdist = int(bits.get(5)) + 1;
            int hclen = int(bits.get(4)) + 4;
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t cl[19] = {};
            for (int i = 0; i < hclen; i++) cl[order[i]] = uint8_t(bits.get(3));
            Huff clh;
            clh.build(cl, 19);
            uint8_t lens[320] = {};
            int i = 0;
            while (i < hlit + hdist) {
                int s = clh.decode(bits);
                if (s < 16) {
                    lens[i++] = uint8_t(s);
                } else {
                    int rep;
                    uint8_t v = 0;
                    if (s == 16) {
                        if (i == 0) Fail("bad length repeat");
                        v = lens[i - 1];
                        rep = 3 + int(bits.get(2));
                    } else if (s == 17) {
                        rep = 3 + int(bits.get(3));
                    } else {
                        rep = 11 + int(bits.get(7));
                    }
                    if (i + rep > hlit + hdist) Fail("bad length repeat");
                    while (rep--) lens[i++] = v;
                }
            }
            if (lens[256] == 0) Fail("no end-of-block code");
            lit->build(lens, hlit);
            dist->build(lens + hlit, hdist);
        } else {
            Fail("bad block type");
        }

        for (;;) {
            int s = lit->decode(bits);
            if (s < 256) {
                ensure(1);
                out[pos++] = uint8_t(s);
            } else if (s == 256) {
                break;
            } else {
                s -= 257;
                if (s >= 29) Fail("bad length symbol");
                size_t len = kLenBase[s] + bits.get(kLenExtra[s]);
                int ds = dist->decode(bits);
                if (ds >= 30) Fail("bad distance symbol");
                size_t d = kDistBase[ds] + bits.get(kDistExtra[ds]);
                if (d > pos) Fail("distance too far back");
                ensure(len);
                uint8_t* o = out.data() + pos;
                const uint8_t* from = o - d;
                if (d >= len) {
                    std::memcpy(o, from, len);
                } else {
                    for (size_t k = 0; k < len; k++) o[k] = from[k];
                }
                pos += len;
            }
        }
    }
    out.resize(pos);
    return out;
}

// ---------------------------------------------------------------- zip

ZipArchive::ZipArchive(const uint8_t* data, size_t size) : data_(data), size_(size) {
    if (size < 22) Fail("not a zip");
    size_t lowest = size > 22 + 65535 ? size - 22 - 65535 : 0;
    size_t eocd = SIZE_MAX;
    for (size_t i = size - 22 + 1; i-- > lowest;) {
        if (U32(data + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    }
    if (eocd == SIZE_MAX) Fail("zip end record not found");

    uint64_t count = U16(data + eocd + 10);
    uint64_t cdSize = U32(data + eocd + 12);
    uint64_t cdOff = U32(data + eocd + 16);

    if (eocd >= 20 && U32(data + eocd - 20) == 0x07064b50) {
        uint64_t z64 = U64(data + eocd - 20 + 8);
        if (size >= 56 && z64 <= size - 56 && U32(data + z64) == 0x06064b50) {
            count = U64(data + z64 + 32);
            cdSize = U64(data + z64 + 40);
            cdOff = U64(data + z64 + 48);
        }
    }
    if (cdOff > size || cdSize > size - cdOff) Fail("bad central directory");

    const uint8_t* p = data + cdOff;
    const uint8_t* end = p + cdSize;
    entries_.reserve(size_t(count < 100000 ? count : 100000));
    while (end - p >= 46 && U32(p) == 0x02014b50) {
        Entry e;
        e.method = U16(p + 10);
        e.compSize = U32(p + 20);
        e.size = U32(p + 24);
        uint16_t nameLen = U16(p + 28), extraLen = U16(p + 30), commentLen = U16(p + 32);
        e.localOffset = U32(p + 42);
        if (end - p < 46 + nameLen + extraLen + commentLen) Fail("bad central directory entry");
        e.name.assign(reinterpret_cast<const char*>(p + 46), nameLen);

        const uint8_t* x = p + 46 + nameLen;
        const uint8_t* xe = x + extraLen;
        while (x + 4 <= xe) {
            uint16_t id = U16(x), len = U16(x + 2);
            const uint8_t* f = x + 4;
            if (xe - f < len) break;
            const uint8_t* fe = f + len;
            if (id == 0x0001) {
                if (e.size == 0xFFFFFFFF && f + 8 <= fe) { e.size = U64(f); f += 8; }
                if (e.compSize == 0xFFFFFFFF && f + 8 <= fe) { e.compSize = U64(f); f += 8; }
                if (e.localOffset == 0xFFFFFFFF && f + 8 <= fe) { e.localOffset = U64(f); f += 8; }
            }
            x = fe;
        }
        entries_.push_back(std::move(e));
        p += 46 + nameLen + extraLen + commentLen;
    }
}

static bool NameEq(std::string_view a, std::string_view b) {
    while (!a.empty() && (a[0] == '/' || a[0] == '\\')) a.remove_prefix(1);
    while (!b.empty() && (b[0] == '/' || b[0] == '\\')) b.remove_prefix(1);
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        char x = a[i], y = b[i];
        if (x == '\\') x = '/';
        if (y == '\\') y = '/';
        if (x >= 'A' && x <= 'Z') x = char(x + 32);
        if (y >= 'A' && y <= 'Z') y = char(y + 32);
        if (x != y) return false;
    }
    return true;
}

const ZipArchive::Entry* ZipArchive::find(std::string_view name) const {
    for (auto& e : entries_)
        if (NameEq(e.name, name)) return &e;
    return nullptr;
}

std::vector<uint8_t> ZipArchive::read(const Entry& e, uint64_t maxSize) const {
    if (size_ < 30 || e.localOffset > size_ - 30 || U32(data_ + e.localOffset) != 0x04034b50) Fail("bad local header");
    const uint8_t* h = data_ + e.localOffset;
    uint64_t start = e.localOffset + 30 + U16(h + 26) + U16(h + 28);
    if (start > size_ || e.compSize > size_ - start) Fail("zip entry out of range");
    if (e.size > maxSize) Fail("zip entry too large");
    const uint8_t* src = data_ + start;
    if (e.method == 0) {
        if (e.compSize > maxSize) Fail("zip entry too large");
        return std::vector<uint8_t>(src, src + e.compSize);
    }
    if (e.method == 8) return Inflate(src, size_t(e.compSize), size_t(e.size), size_t(maxSize));
    Fail("unsupported zip compression");
}
