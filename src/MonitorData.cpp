#include "Monitor.h"

#include <algorithm>
#include <cstring>

namespace gardi::monitor {
namespace {

int hexDigit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

} // namespace

std::string inputName(int code)
{
    switch (code) {
    case 0x01: return "VGA 1";
    case 0x02: return "VGA 2";
    case 0x03: return "DVI 1";
    case 0x04: return "DVI 2";
    case 0x0F: return "DisplayPort 1";
    case 0x10: return "DisplayPort 2";
    case 0x11: return "HDMI 1";
    case 0x12: return "HDMI 2";
    case 0x1B: return "USB-C";
    default: return "Giriş " + std::to_string(code);
    }
}

std::vector<int> usualInputs() { return {0x0F, 0x10, 0x11, 0x12, 0x1B, 0x03, 0x01}; }

std::vector<int> readInputs(const std::string& s)
{
    std::vector<int> out;
    std::string lower = s;
    for (char& c : lower)
        c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
    size_t at = lower.find("vcp(");
    if (at == std::string::npos)
        return out;
    int depth = 1, last = -1; // depth 1: ayarların kendisi, 2: bir ayarın değerleri
    for (at += 4; at < lower.size() && depth > 0;) {
        size_t end = at;
        while (end < lower.size() && hexDigit(lower[end]) >= 0)
            ++end;
        if (end == at) {
            depth += lower[at] == '(' ? 1 : lower[at] == ')' ? -1 : 0;
            ++at;
            continue;
        }
        while (at < end) { // iki hane bir koddur; bazı monitörler aralarına boşluk koymaz
            int code = hexDigit(lower[at++]);
            if (at < end)
                code = code * 16 + hexDigit(lower[at++]);
            if (depth == 1)
                last = code;
            else if (depth == 2 && last == 0x60)
                out.push_back(code);
        }
    }
    std::vector<int> once;
    for (const int x : out)
        if (x > 0 && x <= 0xFF && std::find(once.begin(), once.end(), x) == once.end())
            once.push_back(x);
    return once;
}

std::optional<Brand> readBrand(const std::string& path)
{
    const size_t at = path.find("DISPLAY#");
    if (at == std::string::npos || path.size() < at + 15)
        return std::nullopt;
    const std::string id = path.substr(at + 8, 7);
    Brand b;
    for (int i = 0; i < 3; ++i) {
        if (id[size_t(i)] < 'A' || id[size_t(i)] > 'Z')
            return std::nullopt;
        b.maker = b.maker * 32 + (id[size_t(i)] - 'A' + 1);
    }
    for (int i = 3; i < 7; ++i) {
        const int d = hexDigit(id[size_t(i)]);
        if (d < 0)
            return std::nullopt;
        b.model = b.model * 16 + d;
    }
    return b;
}

} // namespace gardi::monitor
