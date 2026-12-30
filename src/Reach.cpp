#include "Reach.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gardi {
namespace {

constexpr int kCorner = 12;       // piksel
constexpr int64_t kForget = 400;  // bu kadar dayanmazsa baştan sayılır (ms)

bool upright(int side) { return side == 1 || side == -1; } // dik kenar: sol ya da sağ
int part(double at, int from, int to) { return int(std::lround(std::clamp((at - from) / std::max(1, to - from - 1), 0.0, 1.0) * 65535)); }
double whole(int level, int from, int to) { return from + double(level) / 65535 * std::max(0, to - from - 1); }

struct Shape {
    Act::What what;
    const char* word;
    int count;
    int low[4], high[4];
};
constexpr Shape kShapes[] = {
    {Act::Enter, "gir", 3, {-2, 0, 48}, {2, 65535, 960}},
    {Act::Move, "m", 2, {-32768, -32768}, {32767, 32767}},
    {Act::Button, "b", 2, {1, 0}, {5, 1}},
    {Act::Wheel, "t", 2, {-32768, -32768}, {32767, 32767}},
    {Act::Key, "k", 4, {0, 0, 0, 0}, {255, 255, 1, 1}},
    {Act::Leave, "cik", 0, {}, {}},
    {Act::Back, "don", 1, {0}, {65535}},
    {Act::Screen, "ekran", 3, {1, 1, 48}, {65535, 65535, 960}},
    {Act::Who, "kim", 1, {0}, {255}},
    {Act::Clip, "pano", 0, {}, {}},
    {Act::Window, "pencere", 0, {}, {}},
    {Act::At, "yer", 2, {0, 0}, {65535, 65535}},
    {Act::Monitor, "monitor", 3, {1, 0, 0}, {255, 65535, 65535}},
};

} // namespace

std::optional<Act> readAct(const std::string& line)
{
    if (line.size() > 64)
        return std::nullopt;
    const size_t end = std::min(line.find(' '), line.size());
    for (const Shape& s : kShapes) {
        if (line.compare(0, end, s.word) != 0)
            continue;
        Act act;
        act.what = s.what;
        int* const to[] = {&act.a, &act.b, &act.c, &act.d};
        size_t at = end;
        for (int i = 0; i < s.count; ++i) {
            if (at >= line.size() || line[at] != ' ')
                return std::nullopt;
            const size_t from = ++at;
            at = std::min(line.find(' ', from), line.size());
            const std::string word = line.substr(from, at - from);
            const size_t digits = word.size() > 1 && word[0] == '-' ? 1 : 0;
            if (word.empty() || word.size() > 7 || word.find_first_not_of("0123456789", digits) != std::string::npos)
                return std::nullopt;
            *to[i] = std::atoi(word.c_str());
            if (*to[i] < s.low[i] || *to[i] > s.high[i])
                return std::nullopt;
        }
        if (at != line.size())
            return std::nullopt;
        return act;
    }
    return std::nullopt;
}

std::string write(const Act& act)
{
    for (const Shape& s : kShapes) {
        if (s.what != act.what)
            continue;
        std::string out = s.word;
        const int from[] = {act.a, act.b, act.c, act.d};
        for (int i = 0; i < s.count; ++i)
            out += ' ' + std::to_string(std::clamp(from[i], s.low[i], s.high[i]));
        return out;
    }
    return {};
}

Desk::Desk(std::vector<Box> screens)
    : m_screens(std::move(screens))
{
    if (m_screens.empty())
        return;
    m_all = m_screens[0];
    for (const Box& b : m_screens)
        m_all = {std::min(m_all.l, b.l), std::min(m_all.t, b.t), std::max(m_all.r, b.r), std::max(m_all.b, b.b)};
}

const Box& Desk::at(double x, double y) const
{
    const Box* best = &m_screens[0];
    double least = -1;
    for (const Box& b : m_screens) {
        const double dx = std::max({b.l - x, x - (b.r - 1), 0.0}), dy = std::max({b.t - y, y - (b.b - 1), 0.0}), far = dx * dx + dy * dy;
        if (least < 0 || far < least) {
            least = far;
            best = &b;
        }
    }
    return *best;
}

Spot Desk::nearest(double x, double y) const
{
    if (empty())
        return {int(x), int(y)};
    const Box& b = at(x, y);
    return {std::clamp(int(std::lround(x)), b.l, b.r - 1), std::clamp(int(std::lround(y)), b.t, b.b - 1)};
}

double Desk::beyond(int side, double x, double y) const
{
    if (empty())
        return 0;
    const Box& b = at(x, y);
    const double out = side == 1 ? x - (b.r - 1) : side == -1 ? b.l - x : side == 2 ? y - (b.b - 1) : b.t - y;
    if (out <= 0)
        return 0;
    for (const Box& o : m_screens) { // yanında, tam orada bir ekran daha varsa kenar değildir
        const bool level = upright(side) ? y >= o.t && y < o.b : x >= o.l && x < o.r;
        if (level && (side == 1 ? o.l >= b.r : side == -1 ? o.r <= b.l : side == 2 ? o.t >= b.b : o.b <= b.t))
            return 0;
    }
    return out;
}

bool Desk::corner(int side, double x, double y) const
{
    if (empty())
        return false;
    const Box& b = at(x, y);
    return upright(side) ? y < b.t + kCorner || y >= b.b - kCorner : x < b.l + kCorner || x >= b.r - kCorner;
}

int Desk::level(int side, Spot at) const { return upright(side) ? part(at.y, m_all.t, m_all.b) : part(at.x, m_all.l, m_all.r); }

Spot Desk::entrance(int side, int level) const
{
    if (side == 0)
        return nearest((m_all.l + m_all.r) / 2.0, (m_all.t + m_all.b) / 2.0);
    if (upright(side))
        return nearest(side > 0 ? m_all.r - 1 : m_all.l, whole(level, m_all.t, m_all.b));
    return nearest(whole(level, m_all.l, m_all.r), side > 0 ? m_all.b - 1 : m_all.t);
}

std::optional<int> Desk::cross(int side, double x, double y, const Box& other) const
{
    if (beyond(side, x, y) <= 0)
        return std::nullopt;
    const Box& b = at(x, y);
    const Spot in = nearest(x, y);
    const bool there = side == 1 ? other.l >= b.r : side == -1 ? other.r <= b.l : side == 2 ? other.t >= b.b : other.b <= b.t;
    if (!there || (upright(side) ? in.y < other.t || in.y >= other.b : in.x < other.l || in.x >= other.r))
        return std::nullopt;
    return upright(side) ? part(in.y, other.t, other.b) : part(in.x, other.l, other.r);
}

Spot Desk::back(int side, int level, const Box& other) const
{
    constexpr int kIn = 3; // kenardan biraz içeride: hemen yeniden geçmesin
    if (upright(side)) {
        Spot s = nearest(side > 0 ? other.l - 1 : other.r, whole(level, other.t, other.b));
        s.x -= side * kIn;
        return s;
    }
    Spot s = nearest(whole(level, other.l, other.r), side > 0 ? other.t - 1 : other.b);
    s.y -= side / 2 * kIn;
    return s;
}

Box Desk::snap(const Box& other) const
{
    if (empty())
        return other;
    const int w = other.r - other.l, h = other.b - other.t;
    // Kenar boyunca: en az bir parmak değsin; uçları ya da ortası yakınsa tam oraya
    const auto along = [](int at, int size, int from, int to) {
        const int touch = std::max(1, std::min(size, to - from) / 5), near = (to - from) / 14;
        at = std::clamp(at, from - size + touch, to - touch);
        int best = at, least = near + 1;
        for (const int mark : {from, to - size, from + (to - from - size) / 2})
            if (std::abs(at - mark) < least) {
                least = std::abs(at - mark);
                best = mark;
            }
        return best;
    };
    Box best = other;
    double least = -1;
    for (const Box& m : m_screens)
        for (const int side : {1, -1, 2, -2}) {
            const int l = side == 1 ? m.r : side == -1 ? m.l - w : along(other.l, w, m.l, m.r), t = side == 2 ? m.b : side == -2 ? m.t - h : along(other.t, h, m.t, m.b);
            const Box here{l, t, l + w, t + h};
            if (std::any_of(m_screens.begin(), m_screens.end(), [&](const Box& o) { return here.l < o.r && here.r > o.l && here.t < o.b && here.b > o.t; }))
                continue;
            const double dx = double(l) - other.l, dy = double(t) - other.t, far = dx * dx + dy * dy;
            if (least < 0 || far < least) {
                least = far;
                best = here;
            }
        }
    return best;
}

bool Push::add(double beyond, int64_t ms)
{
    if (m_sum <= 0 || ms - m_last > kForget) {
        m_sum = 0;
        m_from = ms;
    }
    m_last = ms;
    m_sum += beyond;
    if (m_sum < m_much || ms - m_from < m_least)
        return false;
    m_sum = 0;
    return true;
}

} // namespace gardi
