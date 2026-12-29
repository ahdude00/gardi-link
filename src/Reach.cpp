#include "Reach.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gardi {
namespace {

constexpr int kCorner = 12;       // piksel
constexpr int64_t kForget = 400;  // bu kadar dayanmazsa baştan sayılır (ms)

struct Shape {
    Act::What what;
    const char* word;
    int count;
    int low[4], high[4];
};
constexpr Shape kShapes[] = {
    {Act::Enter, "gir", 3, {-1, 0, 48}, {1, 65535, 960}},
    {Act::Move, "m", 2, {-32768, -32768}, {32767, 32767}},
    {Act::Button, "b", 2, {1, 0}, {5, 1}},
    {Act::Wheel, "t", 2, {-32768, -32768}, {32767, 32767}},
    {Act::Key, "k", 4, {0, 0, 0, 0}, {255, 255, 1, 1}},
    {Act::Leave, "cik", 0, {}, {}},
    {Act::Back, "don", 1, {0}, {65535}},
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
        if (at != line.size() || (s.what == Act::Enter && act.a == 0))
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
    const double out = side > 0 ? x - (b.r - 1) : b.l - x;
    if (out <= 0)
        return 0;
    for (const Box& o : m_screens) // yanında, bu yükseklikte bir ekran daha varsa kenar değildir
        if (y >= o.t && y < o.b && (side > 0 ? o.l >= b.r : o.r <= b.l))
            return 0;
    return out;
}

bool Desk::corner(double x, double y) const
{
    if (empty())
        return false;
    const Box& b = at(x, y);
    return y < b.t + kCorner || y >= b.b - kCorner;
}

int Desk::level(int y) const
{
    const int high = std::max(1, m_all.b - m_all.t - 1);
    return int(std::lround(std::clamp(double(y - m_all.t) / high, 0.0, 1.0) * 65535));
}

Spot Desk::entrance(int side, int level) const
{
    const double y = m_all.t + double(level) / 65535 * std::max(0, m_all.b - m_all.t - 1);
    return nearest(side > 0 ? m_all.r - 1 : m_all.l, y);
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
