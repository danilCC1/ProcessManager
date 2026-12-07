#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <vector>

struct ThreadInfo
{
    DWORD     tid = 0;
    LONG      basePriority = 0;
    LONG      priority = 0;
    ULONG     state = 0;
    ULONG     waitReason = 0;
    ULONG     contextSwitches = 0;
    ULONGLONG cpuTime = 0;
};

struct ProcessInfo
{
    DWORD        pid = 0;
    DWORD        parentPid = 0;
    DWORD        handles = 0;
    LONG         basePriority = 0;
    std::wstring name;
    SIZE_T       workingSet = 0;
    ULONGLONG    createTime = 0;
    ULONGLONG    cpuTime = 0;
    double       cpuPercent = 0.0;
    std::vector<ThreadInfo> threads;
};

bool QueryProcesses(std::vector<ProcessInfo>& result);

std::wstring ProcessStateText(const ProcessInfo& p);
std::wstring ThreadStateText(ULONG state);
std::wstring WaitReasonText(const ThreadInfo& t);
std::wstring PriorityClassText(DWORD pid);
std::wstring ProcessPath(DWORD pid);

bool KillProcess(DWORD pid);
bool SuspendOrResumeProcess(const ProcessInfo& p, bool suspend);
bool SetProcessPriority(DWORD pid, DWORD priorityClass);
bool GetProcessCores(DWORD pid, DWORD_PTR& processMask, DWORD_PTR& systemMask);
bool SetProcessCores(DWORD pid, DWORD_PTR mask);

bool SuspendOrResumeThread(DWORD tid, bool suspend);
bool KillThread(DWORD tid);
bool ChangeThreadPriority(DWORD tid, int priority);

bool EnableDebugPrivilege();
