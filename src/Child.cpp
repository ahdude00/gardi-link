#include "Child.h"

#include <windows.h>

#include <vector>

namespace gardi {
namespace {
void shut(HANDLE& h)
{
    if (h)
        CloseHandle(h);
    h = nullptr;
}
} // namespace

bool Child::start(const std::filesystem::path& exe, const std::wstring& arguments, std::function<void(const std::string&)> onLine, std::function<void()> onGone)
{
    stop();
    m_stopping = false;
    m_onLine = std::move(onLine);
    m_onGone = std::move(onGone);

    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE childIn = nullptr, childOut = nullptr, out = nullptr;
    if (!CreatePipe(&childIn, &m_in, &inherit, 0) || !CreatePipe(&out, &childOut, &inherit, 0)) {
        shut(childIn);
        shut(m_in);
        return false;
    }
    SetHandleInformation(m_in, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);

    // Yalnızca bu iki uç geçer, başka hiçbir tutamacımız değil
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> buffer(size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = childIn;
    si.StartupInfo.hStdOutput = childOut;
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    HANDLE pass[] = {childIn, childOut};
    bool ok = InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)
        && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof pass, nullptr, nullptr);

    PROCESS_INFORMATION pi{};
    std::wstring line = L"\"" + exe.wstring() + L"\" " + arguments;
    ok = ok
        && CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, nullptr,
                          exe.parent_path().c_str(), &si.StartupInfo, &pi);
    if (si.lpAttributeList)
        DeleteProcThreadAttributeList(si.lpAttributeList);
    shut(childIn);
    shut(childOut);
    if (!ok) {
        shut(m_in);
        shut(out);
        return false;
    }
    m_job = CreateJobObjectW(nullptr, nullptr); // biz çökersek de o kapanır
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    AssignProcessToJobObject(m_job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    m_process = pi.hProcess;
    m_reader = std::thread([this, out] { read(out); });
    return true;
}

void Child::read(void* out)
{
    std::string buffer;
    char chunk[4096];
    DWORD n = 0;
    while (ReadFile(out, chunk, sizeof chunk, &n, nullptr) && n > 0) {
        buffer.append(chunk, n);
        for (size_t end; (end = buffer.find('\n')) != std::string::npos; buffer.erase(0, end + 1)) {
            std::string line = buffer.substr(0, end);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty() && line.size() <= kMaxLine)
                m_onLine(line);
        }
        if (buffer.size() > kMaxLine)
            buffer.clear();
    }
    CloseHandle(out);
    if (!m_stopping)
        m_onGone();
}

bool Child::send(const std::string& line)
{
    if (line.size() > kMaxLine || line.find('\n') != std::string::npos)
        return false;
    const std::lock_guard<std::mutex> hold(m_lock);
    if (!m_in)
        return false;
    const std::string whole = line + "\n";
    DWORD n = 0;
    return WriteFile(m_in, whole.data(), DWORD(whole.size()), &n, nullptr) && n == whole.size();
}

void Child::stop()
{
    m_stopping = true;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        shut(m_in);
    }
    if (m_process) {
        if (WaitForSingleObject(m_process, 3000) != WAIT_OBJECT_0)
            TerminateProcess(m_process, 1);
        WaitForSingleObject(m_process, 2000);
    }
    if (m_reader.joinable())
        m_reader.join();
    shut(m_process);
    shut(m_job);
}

} // namespace gardi
