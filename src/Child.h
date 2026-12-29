#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace gardi {

// Yanımızda çalışan yardımcı program (Misafir Gardi, Kumanda); yalnızca Windows. Aramızdaki tek yol onun giriş ve çıkışıdır,
// satır satır: adı olmadığı için başka hiçbir program araya giremez. Biz kapanınca, çöksek de, o da kapanır.
class Child {
public:
    ~Child() { stop(); }

    // onLine: onun söylediği, onGone: kendiliğinden kapandı (stop() ile değil). İkisi de arka plandaki iş parçacığından.
    bool start(const std::filesystem::path& exe, const std::wstring& arguments, std::function<void(const std::string&)> onLine, std::function<void()> onGone);
    void stop(); // girişini kapatır, kısa süre bekler, gitmezse sonlandırır; geri çağırmaların içinden çağrılamaz
    bool running() const { return m_process != nullptr; } // start/stop'u çağıran iş parçacığından
    bool send(const std::string& line); // her iş parçacığından

    static constexpr size_t kMaxLine = 8192;

private:
    void read(void* out);

    void *m_process = nullptr, *m_job = nullptr, *m_in = nullptr;
    std::mutex m_lock; // m_in
    std::thread m_reader;
    std::atomic<bool> m_stopping{false};
    std::function<void(const std::string&)> m_onLine;
    std::function<void()> m_onGone;
};

} // namespace gardi
