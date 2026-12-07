#include "ProcessCore.h"

namespace
{
    struct NtUnicodeString
    {
        USHORT Length;
        USHORT MaximumLength;
        PWSTR  Buffer;
    };

    struct NtThreadRecord
    {
        LARGE_INTEGER KernelTime, UserTime, CreateTime;
        ULONG  WaitTime;
        PVOID  StartAddress;
        HANDLE UniqueProcess;
        HANDLE UniqueThread;
        LONG   Priority;
        LONG   BasePriority;
        ULONG  ContextSwitches;
        ULONG  ThreadState;
        ULONG  WaitReason;
    };

    struct NtProcessRecord
    {
        ULONG NextEntryOffset;
        ULONG NumberOfThreads;
        LARGE_INTEGER WorkingSetPrivateSize;
        ULONG HardFaultCount;
        ULONG NumberOfThreadsHighWatermark;
        ULONGLONG CycleTime;
        LARGE_INTEGER CreateTime, UserTime, KernelTime;
        NtUnicodeString ImageName;
        LONG   BasePriority;
        HANDLE UniqueProcessId;
        HANDLE InheritedFromUniqueProcessId;
        ULONG  HandleCount;
        ULONG  SessionId;
        ULONG_PTR UniqueProcessKey;
        SIZE_T PeakVirtualSize, VirtualSize;
        ULONG  PageFaultCount;
        SIZE_T PeakWorkingSetSize, WorkingSetSize;
        SIZE_T QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage;
        SIZE_T QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage;
        SIZE_T PagefileUsage, PeakPagefileUsage, PrivatePageCount;
        LARGE_INTEGER ReadOperationCount, WriteOperationCount, OtherOperationCount;
        LARGE_INTEGER ReadTransferCount, WriteTransferCount, OtherTransferCount;
        NtThreadRecord Threads[1];
    };

    using NtQueryFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    const LONG kLengthMismatch = static_cast<LONG>(0xC0000004);

    template <class Action>
    bool UseHandle(HANDLE h, Action action)
    {
        if (!h) return false;
        bool ok = action(h);
        DWORD error = ok ? ERROR_SUCCESS : GetLastError();
        CloseHandle(h);
        SetLastError(error);
        return ok;
    }
}

bool QueryProcesses(std::vector<ProcessInfo>& result)
{
    static NtQueryFn query = reinterpret_cast<NtQueryFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (!query) return false;

    std::vector<BYTE> buffer(1 << 20);
    LONG status;
    for (;;)
    {
        ULONG needed = 0;
        status = query(5, buffer.data(), static_cast<ULONG>(buffer.size()), &needed);
        if (status != kLengthMismatch) break;
        buffer.resize(buffer.size() * 2);
    }
    if (status < 0) return false;

    result.clear();
    const BYTE* position = buffer.data();
    for (;;)
    {
        auto record = reinterpret_cast<const NtProcessRecord*>(position);
        ProcessInfo p;
        p.pid = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(record->UniqueProcessId));
        p.parentPid = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(record->InheritedFromUniqueProcessId));
        p.handles = record->HandleCount;
        p.basePriority = record->BasePriority;
        p.workingSet = record->WorkingSetSize;
        p.createTime = record->CreateTime.QuadPart;
        p.cpuTime = record->KernelTime.QuadPart + record->UserTime.QuadPart;
        if (record->ImageName.Buffer)
            p.name.assign(record->ImageName.Buffer, record->ImageName.Length / sizeof(wchar_t));
        else
            p.name = p.pid == 0 ? L"System Idle Process" : L"(без назви)";

        for (ULONG i = 0; i < record->NumberOfThreads; ++i)
        {
            const NtThreadRecord& source = record->Threads[i];
            ThreadInfo t;
            t.tid = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(source.UniqueThread));
            t.priority = source.Priority;
            t.basePriority = source.BasePriority;
            t.state = source.ThreadState;
            t.waitReason = source.WaitReason;
            t.contextSwitches = source.ContextSwitches;
            t.cpuTime = source.KernelTime.QuadPart + source.UserTime.QuadPart;
            p.threads.push_back(t);
        }
        result.push_back(std::move(p));

        if (record->NextEntryOffset == 0) break;
        position += record->NextEntryOffset;
    }
    return true;
}

std::wstring ThreadStateText(ULONG state)
{
    static const wchar_t* names[] = {
        L"Ініціалізація", L"Готовий", L"Виконується", L"Наступний на виконання",
        L"Завершений", L"Очікує", L"Перехідний", L"Відкладено готовий" };
    return state < 8 ? names[state] : L"Невідомо";
}

std::wstring WaitReasonText(const ThreadInfo& t)
{
    if (t.state != 5) return L"-";
    switch (t.waitReason)
    {
    case 0: case 7:   return L"Виконавча підсистема";
    case 1: case 8:   return L"Вільна сторінка пам'яті";
    case 2: case 9:   return L"Завантаження сторінки";
    case 4: case 11:  return L"Затримка (Sleep)";
    case 5: case 12:  return L"Призупинений";
    case 6: case 13:  return L"Запит користувача";
    case 15:          return L"Черга";
    case 16:          return L"Отримання LPC";
    case 17:          return L"Відповідь LPC";
    case 18:          return L"Віртуальна пам'ять";
    case 31:          return L"Диспетчер (WrDispatchInt)";
    case 37:          return L"Alert за ідентифікатором потоку";
    default:          return L"Інша (" + std::to_wstring(t.waitReason) + L")";
    }
}

std::wstring ProcessStateText(const ProcessInfo& p)
{
    if (p.pid == 0) return L"Простій";
    if (p.threads.empty()) return L"Немає потоків";
    size_t suspended = 0;
    bool running = false, ready = false;
    for (const ThreadInfo& t : p.threads)
    {
        if (t.state == 5 && (t.waitReason == 5 || t.waitReason == 12)) ++suspended;
        if (t.state == 2) running = true;
        if (t.state == 1 || t.state == 3 || t.state == 7) ready = true;
    }
    if (suspended == p.threads.size()) return L"Призупинений";
    if (running) return L"Виконується";
    if (ready) return L"Готовий";
    return L"Очікує";
}

std::wstring PriorityClassText(DWORD pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"немає доступу";
    DWORD value = GetPriorityClass(h);
    CloseHandle(h);
    switch (value)
    {
    case IDLE_PRIORITY_CLASS:         return L"Низький";
    case BELOW_NORMAL_PRIORITY_CLASS: return L"Нижче середнього";
    case NORMAL_PRIORITY_CLASS:       return L"Звичайний";
    case ABOVE_NORMAL_PRIORITY_CLASS: return L"Вище середнього";
    case HIGH_PRIORITY_CLASS:         return L"Високий";
    case REALTIME_PRIORITY_CLASS:     return L"Реального часу";
    default:                          return L"-";
    }
}

std::wstring ProcessPath(DWORD pid)
{
    std::wstring path = L"немає доступу";
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h)
    {
        wchar_t buffer[1024];
        DWORD size = 1024;
        if (QueryFullProcessImageNameW(h, 0, buffer, &size)) path.assign(buffer, size);
        CloseHandle(h);
    }
    return path;
}

bool KillProcess(DWORD pid)
{
    return UseHandle(OpenProcess(PROCESS_TERMINATE, FALSE, pid),
        [](HANDLE h) { return TerminateProcess(h, 1) != 0; });
}

bool SuspendOrResumeThread(DWORD tid, bool suspend)
{
    return UseHandle(OpenThread(THREAD_SUSPEND_RESUME, FALSE, tid),
        [suspend](HANDLE h) {
            DWORD previous = suspend ? SuspendThread(h) : ResumeThread(h);
            return previous != static_cast<DWORD>(-1);
        });
}

bool SuspendOrResumeProcess(const ProcessInfo& p, bool suspend)
{
    bool allOk = true;
    DWORD error = ERROR_SUCCESS;
    for (const ThreadInfo& t : p.threads)
    {
        if (!SuspendOrResumeThread(t.tid, suspend))
        {
            allOk = false;
            error = GetLastError();
        }
    }
    SetLastError(error);
    return allOk;
}

bool SetProcessPriority(DWORD pid, DWORD priorityClass)
{
    return UseHandle(OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid),
        [priorityClass](HANDLE h) { return SetPriorityClass(h, priorityClass) != 0; });
}

bool GetProcessCores(DWORD pid, DWORD_PTR& processMask, DWORD_PTR& systemMask)
{
    return UseHandle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid),
        [&](HANDLE h) { return GetProcessAffinityMask(h, &processMask, &systemMask) != 0; });
}

bool SetProcessCores(DWORD pid, DWORD_PTR mask)
{
    return UseHandle(OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid),
        [mask](HANDLE h) { return SetProcessAffinityMask(h, mask) != 0; });
}

bool KillThread(DWORD tid)
{
    return UseHandle(OpenThread(THREAD_TERMINATE, FALSE, tid),
        [](HANDLE h) { return TerminateThread(h, 1) != 0; });
}

bool ChangeThreadPriority(DWORD tid, int priority)
{
    return UseHandle(OpenThread(THREAD_SET_INFORMATION, FALSE, tid),
        [priority](HANDLE h) { return SetThreadPriority(h, priority) != 0; });
}

bool EnableDebugPrivilege()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) return false;
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool ok = LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &privileges.Privileges[0].Luid)
        && AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr)
        && GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}
