#include "Clip.h"

#include <algorithm>

namespace gardi {

Bytes packClip(const std::vector<ClipPart>& parts)
{
    Writer w;
    for (const ClipPart& p : parts)
        w.u8(p.kind).u32(uint32_t(p.data.size())).raw(p.data);
    return std::move(w.out);
}

std::optional<std::vector<ClipPart>> unpackClip(const Bytes& all)
{
    std::vector<ClipPart> parts;
    if (all.empty() || all.size() > kMaxClip)
        return std::nullopt;
    for (Reader r(all); r.left();) {
        const uint8_t kind = r.u8();
        const size_t n = r.u32();
        if (!r.ok || n == 0 || n > r.left())
            return std::nullopt;
        ClipPart p{ClipPart::Kind(kind), Bytes(r.data(), r.data() + n)};
        r = Reader(r.data() + n, r.left() - n);
        if (std::any_of(parts.begin(), parts.end(), [&](const ClipPart& o) { return o.kind == p.kind; }))
            return std::nullopt;
        static constexpr uint8_t png[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        switch (p.kind) {
        case ClipPart::Text:
            if (n % 2)
                return std::nullopt;
            break;
        case ClipPart::Html:
        case ClipPart::Rtf: break;
        case ClipPart::Dib:
            if (!soundDib(p.data))
                return std::nullopt;
            break;
        case ClipPart::Png:
            if (n < sizeof png || !std::equal(std::begin(png), std::end(png), p.data.begin()))
                return std::nullopt;
            break;
        default: continue; // yeni sürümün bildiği başka bir tür
        }
        parts.push_back(std::move(p));
    }
    if (parts.empty())
        return std::nullopt;
    return parts;
}

bool soundDib(const Bytes& dib)
{
    Reader r(dib);
    const uint64_t header = r.u32();
    const int64_t w = int32_t(r.u32()), h = int32_t(r.u32());
    const unsigned planes = r.u16(), bits = r.u16(), how = r.u32();
    const uint64_t given = r.u32();
    r.u64(); // çözünürlük
    const uint64_t used = r.u32();
    if (!r.ok || (header != 40 && header != 108 && header != 124) || dib.size() < header || planes != 1 || w <= 0 || w > 65535 || h == 0 || h > 65535 || h < -65535)
        return false;
    if (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32)
        return false;
    if (how != 0 && !(how == 3 && (bits == 16 || bits == 32))) // yalnızca sıkıştırılmamış (BI_RGB, BI_BITFIELDS)
        return false;
    if (used > 256)
        return false;
    const uint64_t masks = how == 3 && header == 40 ? 12 : 0;
    const uint64_t colors = (used ? used : bits <= 8 ? 1ull << bits : 0) * 4;
    const uint64_t pixels = (uint64_t(w) * bits + 31) / 32 * 4 * uint64_t(h < 0 ? -h : h);
    return given <= dib.size() && header + masks + colors + pixels <= dib.size();
}

} // namespace gardi
