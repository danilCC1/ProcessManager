#include "ProcessCore.h"
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <map>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

enum Command
{
    ID_SEARCH = 100, ID_AUTO, ID_PROCESSES, ID_THREADS,
    ID_REFRESH = 200, ID_RUN, ID_SAVE, ID_ADMIN, ID_EXIT, ID_ABOUT,
    ID_P_KILL, ID_P_SUSPEND, ID_P_RESUME, ID_P_INFO,
    ID_T_KILL, ID_T_SUSPEND, ID_T_RESUME,
    ID_P_PRIORITY = 300,
    ID_T_PRIORITY = 320,
    ID_CORE = 400,
    ID_CORE_NONE = 464
};

const DWORD kPriorityClasses[] = {
    IDLE_PRIORITY_CLASS, BELOW_NORMAL_PRIORITY_CLASS, NORMAL_PRIORITY_CLASS,
    ABOVE_NORMAL_PRIORITY_CLASS, HIGH_PRIORITY_CLASS, REALTIME_PRIORITY_CLASS };
const wchar_t* kPriorityNames[] = {
    L"Низький", L"Нижче середнього", L"Звичайний",
    L"Вище середнього", L"Високий", L"Реального часу" };
const int kThreadPriorities[] = {
    THREAD_PRIORITY_IDLE, THREAD_PRIORITY_LOWEST, THREAD_PRIORITY_BELOW_NORMAL,
    THREAD_PRIORITY_NORMAL, THREAD_PRIORITY_ABOVE_NORMAL, THREAD_PRIORITY_HIGHEST,
    THREAD_PRIORITY_TIME_CRITICAL };
const wchar_t* kThreadPriorityNames[] = {
    L"Простій (Idle)", L"Найнижчий", L"Нижче звичайного", L"Звичайний",
    L"Вище звичайного", L"Найвищий", L"Критичний за часом" };

HWND g_main, g_searchLabel, g_search, g_auto, g_processList, g_threadLabel, g_threadList, g_status;
HFONT g_font;
std::vector<ProcessInfo> g_all;
std::vector<ProcessInfo> g_visible;
std::map<DWORD, std::pair<ULONGLONG, ULONGLONG>> g_previous;
ULONGLONG g_previousTick = 0;
DWORD g_selectedPid = 0;
bool g_hasSelection = false;
bool g_updating = false;
DWORD g_selectedTid = 0;
bool g_hasThread = false;
bool g_menuOpen = false;
int g_sortColumn = 0;
bool g_sortAscending = true;

std::wstring Format(const wchar_t* format, double value)
{
    wchar_t buffer[64];
    swprintf_s(buffer, format, value);
    return buffer;
}

std::wstring TimeText(ULONGLONG time100ns)
{
    ULONGLONG ms = time100ns / 10000;
    wchar_t buffer[64];
    swprintf_s(buffer, L"%llu:%02llu:%02llu.%03llu",
        ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
    return buffer;
}

std::wstring Lower(std::wstring text)
{
    for (wchar_t& c : text) c = static_cast<wchar_t>(towlower(c));
    return text;
}

bool IsElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

void ShowError(const wchar_t* action)
{
    DWORD error = GetLastError();
    wchar_t* message = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, 0, reinterpret_cast<LPWSTR>(&message), 0, nullptr);
    std::wstring text = std::wstring(action) + L"\n\nКод помилки " + std::to_wstring(error) + L": "
        + (message ? message : L"невідома помилка");
    if (error == ERROR_ACCESS_DENIED)
        text += IsElevated()
            ? L"\nЦей процес захищений Windows: керувати ним не можна навіть адміністратору."
            : L"\nСпробуйте: Файл -> Перезапустити з правами адміністратора."
              L"\nДеякі системні процеси захищені навіть від адміністратора.";
    if (message) LocalFree(message);
    MessageBoxW(g_main, text.c_str(), L"Помилка", MB_ICONERROR);
}

bool Confirm(const std::wstring& question)
{
    return MessageBoxW(g_main, question.c_str(), L"Підтвердження",
        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

ProcessInfo* SelectedProcess()
{
    if (!g_hasSelection) return nullptr;
    for (ProcessInfo& p : g_all)
        if (p.pid == g_selectedPid) return &p;
    return nullptr;
}

bool SelectedThread(DWORD& tid)
{
    ProcessInfo* p = SelectedProcess();
    if (!p) return false;
    if (!g_hasThread)
    {
        int row = ListView_GetNextItem(g_threadList, -1, LVNI_SELECTED);
        LVITEMW item{};
        item.mask = LVIF_PARAM;
        item.iItem = row;
        if (row < 0 || !ListView_GetItem(g_threadList, &item)) return false;
        g_selectedTid = static_cast<DWORD>(item.lParam);
        g_hasThread = true;
    }
    for (const ThreadInfo& t : p->threads)
        if (t.tid == g_selectedTid) { tid = t.tid; return true; }
    return false;
}

void AddColumns(HWND list, const std::vector<std::pair<const wchar_t*, int>>& columns)
{
    for (int i = 0; i < static_cast<int>(columns.size()); ++i)
    {
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.pszText = const_cast<LPWSTR>(columns[i].first);
        column.cx = columns[i].second;
        ListView_InsertColumn(list, i, &column);
    }
}

void FillList(HWND list, const std::vector<std::pair<DWORD, std::vector<std::wstring>>>& rows,
              bool hasSelection, DWORD selected)
{
    g_updating = true;
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    while (ListView_GetItemCount(list) > static_cast<int>(rows.size()))
        ListView_DeleteItem(list, ListView_GetItemCount(list) - 1);

    for (int r = 0; r < static_cast<int>(rows.size()); ++r)
    {
        LVITEMW item{};
        item.iItem = r;
        if (r >= ListView_GetItemCount(list))
        {
            item.mask = LVIF_TEXT;
            item.pszText = const_cast<LPWSTR>(L"");
            ListView_InsertItem(list, &item);
        }
        item.mask = LVIF_PARAM | LVIF_STATE;
        item.lParam = rows[r].first;
        item.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        item.state = (hasSelection && rows[r].first == selected) ? (LVIS_SELECTED | LVIS_FOCUSED) : 0;
        ListView_SetItem(list, &item);

        for (int c = 0; c < static_cast<int>(rows[r].second.size()); ++c)
        {
            wchar_t old[512] = L"";
            ListView_GetItemText(list, r, c, old, 512);
            if (rows[r].second[c] != old)
                ListView_SetItemText(list, r, c, const_cast<LPWSTR>(rows[r].second[c].c_str()));
        }
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, FALSE);
    g_updating = false;
}

void UpdateThreadLabel()
{
    ProcessInfo* p = SelectedProcess();
    DWORD tid = 0;
    bool had = SelectedThread(tid);
    std::wstring title = p
        ? L"Потоки процесу " + p->name + L" (PID " + std::to_wstring(p->pid) + L"): " + std::to_wstring(p->threads.size())
        : L"Виберіть процес, щоб побачити його потоки";
    if (had) title += L"    |    Вибраний потік: TID " + std::to_wstring(tid);
    SetWindowTextW(g_threadLabel, title.c_str());
}

void ShowThreads()
{
    DWORD tid = 0;
    bool had = SelectedThread(tid);
    if (!had) g_hasThread = false;
    std::vector<std::pair<DWORD, std::vector<std::wstring>>> rows;
    ProcessInfo* p = SelectedProcess();
    if (p)
    {
        for (const ThreadInfo& t : p->threads)
            rows.push_back({ t.tid, {
                std::to_wstring(t.tid), ThreadStateText(t.state), WaitReasonText(t),
                std::to_wstring(t.basePriority), std::to_wstring(t.priority),
                std::to_wstring(t.contextSwitches), TimeText(t.cpuTime) } });
    }
    FillList(g_threadList, rows, had, tid);
    UpdateThreadLabel();
}

void ShowProcesses()
{
    wchar_t text[256] = L"";
    GetWindowTextW(g_search, text, 256);
    std::wstring filter = Lower(text);

    g_visible.clear();
    for (const ProcessInfo& p : g_all)
        if (filter.empty() || Lower(p.name).find(filter) != std::wstring::npos
            || std::to_wstring(p.pid).find(filter) != std::wstring::npos)
            g_visible.push_back(p);

    std::stable_sort(g_visible.begin(), g_visible.end(),
        [](const ProcessInfo& a, const ProcessInfo& b) {
            const ProcessInfo& x = g_sortAscending ? a : b;
            const ProcessInfo& y = g_sortAscending ? b : a;
            switch (g_sortColumn)
            {
            case 1:  return Lower(x.name) < Lower(y.name);
            case 2:  return x.parentPid < y.parentPid;
            case 3:  return ProcessStateText(x) < ProcessStateText(y);
            case 4:  return x.basePriority < y.basePriority;
            case 5:  return x.threads.size() < y.threads.size();
            case 6:  return x.handles < y.handles;
            case 7:  return x.workingSet < y.workingSet;
            case 8:  return x.cpuPercent < y.cpuPercent;
            case 9:  return x.cpuTime < y.cpuTime;
            default: return x.pid < y.pid;
            }
        });

    std::vector<std::pair<DWORD, std::vector<std::wstring>>> rows;
    for (const ProcessInfo& p : g_visible)
        rows.push_back({ p.pid, {
            std::to_wstring(p.pid), p.name, std::to_wstring(p.parentPid), ProcessStateText(p),
            PriorityClassText(p.pid), std::to_wstring(p.threads.size()), std::to_wstring(p.handles),
            Format(L"%.1f", p.workingSet / 1048576.0), Format(L"%.1f", p.cpuPercent), TimeText(p.cpuTime) } });
    FillList(g_processList, rows, g_hasSelection, g_selectedPid);
}

void Refresh()
{
    std::vector<ProcessInfo> fresh;
    if (!QueryProcesses(fresh))
    {
        SetWindowTextW(g_status, L"Не вдалося отримати список процесів");
        return;
    }
    ULONGLONG tick = GetTickCount64();
    DWORD cores = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    double elapsed = static_cast<double>(tick - g_previousTick) * 10000.0 * cores;
    std::map<DWORD, std::pair<ULONGLONG, ULONGLONG>> current;
    size_t threadCount = 0;
    double load = 0;
    for (ProcessInfo& p : fresh)
    {
        auto old = g_previous.find(p.pid);
        if (g_previousTick && elapsed > 0 && old != g_previous.end()
            && old->second.first == p.createTime && p.cpuTime >= old->second.second)
            p.cpuPercent = std::min(100.0, (p.cpuTime - old->second.second) * 100.0 / elapsed);
        current[p.pid] = { p.createTime, p.cpuTime };
        threadCount += p.threads.size();
        if (p.pid != 0) load += p.cpuPercent;
    }
    g_previous.swap(current);
    g_previousTick = tick;
    g_all.swap(fresh);
    if (!SelectedProcess()) g_hasSelection = false;

    ShowProcesses();
    ShowThreads();

    MEMORYSTATUSEX memory{ sizeof(memory) };
    GlobalMemoryStatusEx(&memory);
    std::wstring status = L"Процесів: " + std::to_wstring(g_all.size())
        + L"    Потоків: " + std::to_wstring(threadCount)
        + L"    Логічних ядер: " + std::to_wstring(cores)
        + L"    Завантаження CPU: " + Format(L"%.1f%%", std::min(100.0, load))
        + L"    Пам'ять: " + std::to_wstring(memory.dwMemoryLoad) + L"%";
    SetWindowTextW(g_status, status.c_str());
}

std::wstring ChooseFile(bool save)
{
    wchar_t path[MAX_PATH] = L"";
    if (save) wcscpy_s(path, L"report.txt");
    OPENFILENAMEW dialog{ sizeof(dialog) };
    dialog.hwndOwner = g_main;
    dialog.lpstrFile = path;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter = save ? L"Текстові файли (*.txt)\0*.txt\0" : L"Програми (*.exe)\0*.exe\0";
    dialog.lpstrDefExt = save ? L"txt" : L"exe";
    dialog.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    BOOL ok = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    return ok ? path : L"";
}

void RunProgram()
{
    std::wstring path = ChooseFile(false);
    if (path.empty()) return;
    std::wstring commandLine = L"\"" + path + L"\"";
    STARTUPINFOW startup{ sizeof(startup) };
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path.c_str(), &commandLine[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
    {
        ShowError(L"Не вдалося запустити програму.");
        return;
    }
    g_selectedPid = process.dwProcessId;
    g_hasSelection = true;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    SetWindowTextW(g_search, L"");
    Refresh();
}

void SaveReport()
{
    std::wstring path = ChooseFile(true);
    if (path.empty()) return;
    SYSTEMTIME now;
    GetLocalTime(&now);
    wchar_t date[64];
    swprintf_s(date, L"%02d.%02d.%04d %02d:%02d:%02d",
        now.wDay, now.wMonth, now.wYear, now.wHour, now.wMinute, now.wSecond);

    std::wstring report = std::wstring(L"Звіт про стан процесів і потоків\r\nДата: ") + date + L"\r\n\r\n";
    for (const ProcessInfo& p : g_visible)
    {
        report += L"PID " + std::to_wstring(p.pid) + L" | " + p.name + L" | " + ProcessStateText(p)
            + L" | потоків: " + std::to_wstring(p.threads.size())
            + L" | пам'ять: " + Format(L"%.1f МБ", p.workingSet / 1048576.0)
            + L" | час CPU: " + TimeText(p.cpuTime) + L"\r\n";
        for (const ThreadInfo& t : p.threads)
            report += L"    TID " + std::to_wstring(t.tid) + L" | " + ThreadStateText(t.state)
                + L" | причина очікування: " + WaitReasonText(t)
                + L" | пріоритет: " + std::to_wstring(t.priority) + L"\r\n";
    }

    int size = WideCharToMultiByte(CP_UTF8, 0, report.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, report.c_str(), -1, &utf8[0], size, nullptr, nullptr);
    utf8.resize(size - 1);
    utf8.insert(0, "\xEF\xBB\xBF");

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { ShowError(L"Не вдалося створити файл."); return; }
    DWORD written = 0;
    if (!WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr))
        ShowError(L"Не вдалося записати звіт.");
    else
        MessageBoxW(g_main, L"Звіт збережено.", L"Готово", MB_ICONINFORMATION);
    CloseHandle(file);
}

void RestartAsAdmin()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g_main, L"runas", path, nullptr, nullptr, SW_SHOWNORMAL)) > 32)
        DestroyWindow(g_main);
}

void FillCoresMenu(HMENU menu)
{
    while (GetMenuItemCount(menu) > 0) DeleteMenu(menu, 0, MF_BYPOSITION);
    DWORD_PTR processMask = 0, systemMask = 0;
    ProcessInfo* p = SelectedProcess();
    if (p && GetProcessCores(p->pid, processMask, systemMask))
    {
        for (int i = 0; i < static_cast<int>(sizeof(DWORD_PTR) * 8); ++i)
        {
            DWORD_PTR bit = static_cast<DWORD_PTR>(1) << i;
            if (systemMask & bit)
                AppendMenuW(menu, MF_STRING | ((processMask & bit) ? MF_CHECKED : 0), ID_CORE + i,
                    (L"Ядро " + std::to_wstring(i)).c_str());
        }
    }
    if (GetMenuItemCount(menu) == 0)
        AppendMenuW(menu, MF_STRING | MF_GRAYED, ID_CORE_NONE, L"Виберіть доступний процес");
}

HMENU ProcessMenu()
{
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_P_INFO, L"Властивості процесу");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_P_SUSPEND, L"Призупинити");
    AppendMenuW(menu, MF_STRING, ID_P_RESUME, L"Відновити");
    AppendMenuW(menu, MF_STRING, ID_P_KILL, L"Завершити\tDel");

    HMENU priority = CreatePopupMenu();
    for (int i = 0; i < 6; ++i) AppendMenuW(priority, MF_STRING, ID_P_PRIORITY + i, kPriorityNames[i]);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(priority), L"Пріоритет");

    HMENU cores = CreatePopupMenu();
    AppendMenuW(cores, MF_STRING | MF_GRAYED, ID_CORE_NONE, L"Виберіть доступний процес");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(cores), L"Прив'язка до ядер");
    return menu;
}

HMENU ThreadMenu()
{
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_T_SUSPEND, L"Призупинити");
    AppendMenuW(menu, MF_STRING, ID_T_RESUME, L"Відновити");
    AppendMenuW(menu, MF_STRING, ID_T_KILL, L"Завершити");
    HMENU priority = CreatePopupMenu();
    for (int i = 0; i < 7; ++i) AppendMenuW(priority, MF_STRING, ID_T_PRIORITY + i, kThreadPriorityNames[i]);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(priority), L"Пріоритет");
    return menu;
}

void BuildMainMenu()
{
    HMENU bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, ID_RUN, L"Запустити програму...");
    AppendMenuW(file, MF_STRING, ID_SAVE, L"Зберегти звіт...");
    AppendMenuW(file, MF_STRING, ID_REFRESH, L"Оновити\tF5");
    AppendMenuW(file, MF_STRING, ID_ADMIN, L"Перезапустити з правами адміністратора");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, ID_EXIT, L"Вихід");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"Файл");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(ProcessMenu()), L"Процес");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(ThreadMenu()), L"Потік");
    AppendMenuW(bar, MF_STRING, ID_ABOUT, L"Про програму");
    SetMenu(g_main, bar);
}

void ProcessCommand(int id)
{
    ProcessInfo* selected = SelectedProcess();
    if (!selected) { MessageBoxW(g_main, L"Спочатку виберіть процес.", L"Увага", MB_ICONINFORMATION); return; }
    ProcessInfo p = *selected;
    std::wstring who = p.name + L" (PID " + std::to_wstring(p.pid) + L")";

    if (id == ID_P_INFO)
    {
        std::wstring info = L"Назва: " + p.name + L"\nPID: " + std::to_wstring(p.pid)
            + L"\nБатьківський PID: " + std::to_wstring(p.parentPid)
            + L"\nСтан: " + ProcessStateText(p)
            + L"\nПріоритет: " + PriorityClassText(p.pid)
            + L"\nПотоків: " + std::to_wstring(p.threads.size())
            + L"\nДескрипторів: " + std::to_wstring(p.handles)
            + L"\nРобочий набір: " + Format(L"%.1f МБ", p.workingSet / 1048576.0)
            + L"\nЧас CPU: " + TimeText(p.cpuTime)
            + L"\nШлях: " + ProcessPath(p.pid);
        MessageBoxW(g_main, info.c_str(), L"Властивості процесу", MB_ICONINFORMATION);
        return;
    }
    if (p.pid == 0 || p.pid == 4)
    {
        MessageBoxW(g_main, L"Системними процесами керувати не можна.", L"Увага", MB_ICONWARNING);
        return;
    }

    if (id == ID_P_KILL)
    {
        if (!Confirm(L"Завершити процес " + who + L"?\nНезбережені дані буде втрачено. "
                     L"Завершення системного процесу може спричинити збій Windows.")) return;
        if (!KillProcess(p.pid)) ShowError(L"Не вдалося завершити процес.");
    }
    else if (id == ID_P_SUSPEND || id == ID_P_RESUME)
    {
        bool suspend = id == ID_P_SUSPEND;
        if (suspend && p.pid == GetCurrentProcessId())
        {
            MessageBoxW(g_main, L"Програма не може призупинити сама себе.", L"Увага", MB_ICONWARNING);
            return;
        }
        if (suspend && !Confirm(L"Призупинити процес " + who + L"?")) return;
        if (!SuspendOrResumeProcess(p, suspend)) ShowError(L"Операцію виконано не для всіх потоків.");
    }
    else if (id >= ID_P_PRIORITY && id < ID_P_PRIORITY + 6)
    {
        DWORD value = kPriorityClasses[id - ID_P_PRIORITY];
        if (value == REALTIME_PRIORITY_CLASS && !Confirm(L"Пріоритет реального часу може \"підвісити\" систему. Продовжити?")) return;
        if (!SetProcessPriority(p.pid, value)) ShowError(L"Не вдалося змінити пріоритет процесу.");
    }
    else if (id >= ID_CORE && id < ID_CORE + 64)
    {
        DWORD_PTR processMask = 0, systemMask = 0;
        if (!GetProcessCores(p.pid, processMask, systemMask)) { ShowError(L"Не вдалося отримати маску ядер."); return; }
        DWORD_PTR mask = processMask ^ (static_cast<DWORD_PTR>(1) << (id - ID_CORE));
        if (mask == 0) { MessageBoxW(g_main, L"Потрібно залишити хоча б одне ядро.", L"Увага", MB_ICONWARNING); return; }
        if (!SetProcessCores(p.pid, mask)) ShowError(L"Не вдалося змінити прив'язку до ядер.");
    }
    Refresh();
}

void ThreadCommand(int id)
{
    DWORD tid = 0;
    ProcessInfo* p = SelectedProcess();
    if (!p || !SelectedThread(tid)) return;
    if (p->pid == 0 || p->pid == 4)
    {
        MessageBoxW(g_main, L"Системними потоками керувати не можна.", L"Увага", MB_ICONWARNING);
        return;
    }
    bool ownGuiThread = tid == GetCurrentThreadId();
    std::wstring who = L"потік " + std::to_wstring(tid);

    if (ownGuiThread && (id == ID_T_SUSPEND || id == ID_T_KILL))
    {
        MessageBoxW(g_main, L"Це головний потік самої програми.", L"Увага", MB_ICONWARNING);
        return;
    }
    if (id == ID_T_SUSPEND)
    {
        if (!SuspendOrResumeThread(tid, true)) ShowError(L"Не вдалося призупинити потік.");
    }
    else if (id == ID_T_RESUME)
    {
        if (!SuspendOrResumeThread(tid, false)) ShowError(L"Не вдалося відновити потік.");
    }
    else if (id == ID_T_KILL)
    {
        if (!Confirm(L"Примусово завершити " + who + L"?\nЦе може порушити роботу всього процесу.")) return;
        if (!KillThread(tid)) ShowError(L"Не вдалося завершити потік.");
    }
    else
    {
        if (!ChangeThreadPriority(tid, kThreadPriorities[id - ID_T_PRIORITY]))
            ShowError(L"Не вдалося змінити пріоритет потоку.");
    }
    Refresh();
}

HWND Create(const wchar_t* type, const wchar_t* text, DWORD style, int id)
{
    HWND control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
        g_main, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    return control;
}

int Scale(int value)
{
    return MulDiv(value, GetDpiForWindow(g_main), 96);
}

void Layout()
{
    RECT area;
    GetClientRect(g_main, &area);
    int w = area.right, h = area.bottom;
    int gap = Scale(8), row = Scale(24), status = Scale(24), button = Scale(110);
    MoveWindow(g_searchLabel, gap, gap + Scale(3), Scale(170), row, TRUE);
    MoveWindow(g_search, gap + Scale(175), gap, Scale(240), row, TRUE);
    MoveWindow(g_auto, gap + Scale(430), gap, Scale(220), row, TRUE);
    MoveWindow(GetDlgItem(g_main, ID_REFRESH), w - gap - button, gap, button, row, TRUE);
    int top = gap * 2 + row;
    int rest = std::max(0, h - top - status - row - gap * 3);
    int processHeight = rest * 6 / 10;
    MoveWindow(g_processList, gap, top, w - gap * 2, processHeight, TRUE);
    int y = top + processHeight + gap;
    MoveWindow(g_threadLabel, gap, y, w - gap * 2, row, TRUE);
    y += row;
    MoveWindow(g_threadList, gap, y, w - gap * 2, rest - processHeight, TRUE);
    MoveWindow(g_status, gap, h - status, w - gap * 2, status, TRUE);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_CREATE:
    {
        g_main = window;
        g_font = CreateFontW(-Scale(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_searchLabel = Create(L"STATIC", L"Пошук (назва/PID):", 0, 0);
        g_search = Create(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, ID_SEARCH);
        g_auto = Create(L"BUTTON", L"Автооновлення (2 с)", BS_AUTOCHECKBOX | WS_TABSTOP, ID_AUTO);
        Create(L"BUTTON", L"Оновити", BS_PUSHBUTTON | WS_TABSTOP, ID_REFRESH);
        DWORD listStyle = LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP;
        g_processList = Create(WC_LISTVIEWW, L"", listStyle, ID_PROCESSES);
        g_threadLabel = Create(L"STATIC", L"", 0, 0);
        g_threadList = Create(WC_LISTVIEWW, L"", listStyle, ID_THREADS);
        g_status = Create(L"STATIC", L"", 0, 0);
        for (HWND list : { g_processList, g_threadList })
            ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
        AddColumns(g_processList, { {L"PID", Scale(70)}, {L"Назва", Scale(220)}, {L"Батьк. PID", Scale(80)},
            {L"Стан", Scale(140)}, {L"Пріоритет", Scale(130)}, {L"Потоки", Scale(70)},
            {L"Дескриптори", Scale(120)}, {L"Пам'ять, МБ", Scale(100)}, {L"CPU, %", Scale(70)}, {L"Час CPU", Scale(110)} });
        AddColumns(g_threadList, { {L"TID", Scale(80)}, {L"Стан", Scale(170)}, {L"Причина очікування", Scale(240)},
            {L"Базовий пріоритет", Scale(165)}, {L"Поточний пріоритет", Scale(175)},
            {L"Перемикань контексту", Scale(190)}, {L"Час CPU", Scale(110)} });
        Button_SetCheck(g_auto, BST_CHECKED);
        BuildMainMenu();
        Refresh();
        SetTimer(window, 1, 2000, nullptr);
        return 0;
    }
    case WM_SIZE:
        Layout();
        return 0;
    case WM_GETMINMAXINFO:
    {
        auto info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize = { 800, 500 };
        return 0;
    }
    case WM_TIMER:
        if (!g_menuOpen && Button_GetCheck(g_auto) == BST_CHECKED && IsWindowEnabled(window)) Refresh();
        return 0;
    case WM_ENTERMENULOOP:
        g_menuOpen = true;
        return 0;
    case WM_EXITMENULOOP:
        g_menuOpen = false;
        return 0;
    case WM_INITMENUPOPUP:
    {
        HMENU menu = reinterpret_cast<HMENU>(wParam);
        UINT first = GetMenuItemID(menu, 0);
        if (first >= ID_CORE && first <= ID_CORE_NONE) FillCoresMenu(menu);
        if (first == ID_T_SUSPEND)
        {
            DWORD tid = 0;
            UINT state = MF_BYPOSITION | (SelectedThread(tid) ? MF_ENABLED : MF_GRAYED);
            for (int i = 0; i < GetMenuItemCount(menu); ++i) EnableMenuItem(menu, i, state);
        }
        return 0;
    }
    case WM_NOTIFY:
    {
        auto header = reinterpret_cast<NMHDR*>(lParam);
        if (header->idFrom == ID_PROCESSES && header->code == LVN_ITEMCHANGED && !g_updating)
        {
            auto change = reinterpret_cast<NMLISTVIEW*>(lParam);
            if ((change->uChanged & LVIF_STATE) && (change->uNewState & LVIS_SELECTED))
            {
                g_selectedPid = static_cast<DWORD>(change->lParam);
                g_hasSelection = true;
                ShowThreads();
            }
        }
        else if (header->idFrom == ID_THREADS && header->code == LVN_ITEMCHANGED && !g_updating)
        {
            auto change = reinterpret_cast<NMLISTVIEW*>(lParam);
            if ((change->uChanged & LVIF_STATE) && (change->uNewState & LVIS_SELECTED))
            {
                g_selectedTid = static_cast<DWORD>(change->lParam);
                g_hasThread = true;
                UpdateThreadLabel();
            }
        }
        else if (header->idFrom == ID_THREADS && (header->code == NM_CLICK || header->code == NM_RCLICK))
        {
            LVHITTESTINFO hit{};
            hit.pt = reinterpret_cast<NMITEMACTIVATE*>(lParam)->ptAction;
            if (ListView_SubItemHitTest(g_threadList, &hit) >= 0)
            {
                LVITEMW item{};
                item.mask = LVIF_PARAM;
                item.iItem = hit.iItem;
                if (ListView_GetItem(g_threadList, &item))
                {
                    g_selectedTid = static_cast<DWORD>(item.lParam);
                    g_hasThread = true;
                    ListView_SetItemState(g_threadList, hit.iItem, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                    UpdateThreadLabel();
                }
            }
        }
        else if (header->idFrom == ID_PROCESSES && header->code == LVN_COLUMNCLICK)
        {
            int column = reinterpret_cast<NMLISTVIEW*>(lParam)->iSubItem;
            g_sortAscending = column == g_sortColumn ? !g_sortAscending : true;
            g_sortColumn = column;
            ShowProcesses();
        }
        return 0;
    }
    case WM_CONTEXTMENU:
    {
        HWND source = reinterpret_cast<HWND>(wParam);
        if (source != g_processList && source != g_threadList) break;
        POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (point.x == -1 && point.y == -1) GetCursorPos(&point);
        HMENU menu = source == g_processList ? ProcessMenu() : ThreadMenu();
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
        DestroyMenu(menu);
        return 0;
    }
    case WM_COMMAND:
    {
        int id = LOWORD(wParam);
        if (id == ID_SEARCH) { if (HIWORD(wParam) == EN_CHANGE && g_processList) ShowProcesses(); }
        else if (id == ID_REFRESH) Refresh();
        else if (id == ID_RUN) RunProgram();
        else if (id == ID_SAVE) SaveReport();
        else if (id == ID_ADMIN) RestartAsAdmin();
        else if (id == ID_EXIT) DestroyWindow(window);
        else if (id == ID_ABOUT)
            MessageBoxW(window, L"Програма дослідження стану процесів і потоків та керування ними.\n"
                L"Курсова робота. C++, WinAPI.", L"Про програму", MB_ICONINFORMATION);
        else if ((id >= ID_P_KILL && id <= ID_P_INFO) || (id >= ID_P_PRIORITY && id < ID_P_PRIORITY + 6)
                 || (id >= ID_CORE && id < ID_CORE + 64)) ProcessCommand(id);
        else if ((id >= ID_T_KILL && id <= ID_T_RESUME) || (id >= ID_T_PRIORITY && id < ID_T_PRIORITY + 7))
            ThreadCommand(id);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(window, 1);
        DeleteObject(g_font);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    EnableDebugPrivilege();

    INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&controls);

    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    windowClass.lpszClassName = L"ProcessManagerWindow";
    RegisterClassW(&windowClass);

    HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"Диспетчер процесів і потоків",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1200, 750,
        nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    ShowWindow(window, show);

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        if (message.message == WM_KEYDOWN && message.wParam == VK_F5) { Refresh(); continue; }
        if (message.message == WM_KEYDOWN && message.wParam == VK_DELETE && message.hwnd == g_processList)
        {
            ProcessCommand(ID_P_KILL);
            continue;
        }
        if (IsDialogMessageW(window, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
