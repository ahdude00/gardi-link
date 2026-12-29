#include "Disk.h"

#include <chrono>

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace gardi {

    File::File(const fs::path& p, bool write, bool keep)
    {
#ifdef _WIN32
        // Okurken başkasını engellemez: açık bir belge de gönderilebilsin
        const HANDLE h = CreateFileW(longPath(p).c_str(), write ? GENERIC_WRITE : GENERIC_READ, write ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     write ? (keep ? OPEN_EXISTING : CREATE_ALWAYS) : OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return;
        const int fd = _open_osfhandle(intptr_t(h), write ? 0 : _O_RDONLY);
        f = fd < 0 ? nullptr : _fdopen(fd, write ? "wb" : "rb");
        if (fd < 0)
            CloseHandle(h);
        else if (!f)
            _close(fd);
        if (f && keep)
            _fseeki64(f, 0, SEEK_END);
#else
        f = std::fopen(p.c_str(), write ? (keep ? "ab" : "wb") : "rb");
#endif
    }

int64_t millis(fs::file_time_type t)
{
    // C++17'de file_time_type'ın başlangıcı belli değildir: şimdiki ana uzaklığıyla çevrilir
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch() + (t - fs::file_time_type::clock::now())).count();
}
fs::file_time_type fileTime(int64_t ms)
{
    using namespace std::chrono;
    return fs::file_time_type::clock::now() + duration_cast<fs::file_time_type::duration>(milliseconds(ms) - system_clock::now().time_since_epoch());
}
bool sameTime(int64_t a, int64_t b) { return a - b <= 2 && b - a <= 2; }

bool moveTo(const fs::path& from, const fs::path& to)
{
#ifdef _WIN32
    return MoveFileExW(longPath(from).c_str(), longPath(to).c_str(), 0) != 0;
#else
#ifdef RENAME_NOREPLACE
    if (::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0)
        return true;
    if (errno != EINVAL && errno != ENOSYS)
        return false;
#endif
    std::error_code e;
    if (fs::symlink_status(to, e).type() != fs::file_type::not_found)
        return false;
    fs::rename(from, to, e);
    return !e;
#endif
}

void hide(const fs::path& p)
{
#ifdef _WIN32
    SetFileAttributesW(longPath(p).c_str(), FILE_ATTRIBUTE_HIDDEN);
#else
    (void)p;
#endif
}

std::string numbered(const std::string& name, int n, bool dir)
{
    if (n < 2)
        return name;
    size_t dot = dir ? std::string::npos : name.rfind('.');
    if (dot == std::string::npos || dot == 0)
        dot = name.size();
    if (dot > 4 && dot < name.size() && name.compare(dot - 4, 4, ".tar") == 0)
        dot -= 4;
    return name.substr(0, dot) + " (" + std::to_string(n) + ")" + name.substr(dot);
}

} // namespace gardi
