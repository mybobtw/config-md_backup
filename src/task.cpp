// Windows 工作排程器（schtasks.exe）封裝實作
#include "task.h"
#define SECURITY_WIN32
#include <security.h>
#include <cwchar>
#include <cwctype>

#pragma comment(lib, "secur32.lib")

namespace cb {

const wchar_t* const kTaskName = L"config-md_backup";

namespace {

wstring OemToW(const std::string& s) {
    if (s.empty()) return wstring();
    int n = MultiByteToWideChar(CP_OEMCP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return wstring();
    wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_OEMCP, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}
wstring Trim(const wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) b--;
    return s.substr(a, b - a);
}
bool ValidName(const wstring& n) {   // 工作名稱只允許英數、底線、連字號、點
    if (n.empty() || n.size() > 100) return false;
    for (wchar_t c : n) if (!(iswalnum(c) && c < 128) && c != L'_' && c != L'-' && c != L'.') return false;
    return true;
}
const wchar_t* const kDayName[7] = { L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday" };
const wchar_t* const kDayZh[7] = { L"週日", L"週一", L"週二", L"週三", L"週四", L"週五", L"週六" };

bool Contains(const wstring& s, const wchar_t* sub) { return s.find(sub) != wstring::npos; }

}   // namespace

ProcResult RunProcess(const wstring& exe, const wstring& args, DWORD timeoutMs) {
    ProcResult r;
    if (exe.empty() || exe.find(L'"') != wstring::npos || args.find(L'\0') != wstring::npos) return r;
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
    HANDLE oR = nullptr, oW = nullptr, eR = nullptr, eW = nullptr;
    if (!CreatePipe(&oR, &oW, &sa, 0)) { r.startErr = GetLastError(); return r; }
    if (!CreatePipe(&eR, &eW, &sa, 0)) { r.startErr = GetLastError(); CloseHandle(oR); CloseHandle(oW); return r; }
    SetHandleInformation(oR, HANDLE_FLAG_INHERIT, 0); SetHandleInformation(eR, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{}; si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul != INVALID_HANDLE_VALUE ? nul : nullptr; si.hStdOutput = oW; si.hStdError = eW;
    wstring cmd = L"\"" + exe + L"\" " + args;
    vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(L'\0');
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (!ok) r.startErr = GetLastError();
    CloseHandle(oW); CloseHandle(eW); if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (ok) {
        r.started = true;
        std::string so, se;
        auto drain = [&](HANDLE h, std::string& dst) {
            for (;;) {
                DWORD avail = 0; if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) break;
                char b[4096]; DWORD n = 0;
                if (!ReadFile(h, b, static_cast<DWORD>(sizeof b) < avail ? static_cast<DWORD>(sizeof b) : avail, &n, nullptr) || n == 0) break;
                if (dst.size() < 4u * 1024 * 1024) dst.append(b, n);
            }
        };
        ULONGLONG t0 = GetTickCount64();
        for (;;) {
            DWORD w = WaitForSingleObject(pi.hProcess, 50);
            drain(oR, so); drain(eR, se);
            if (w == WAIT_OBJECT_0) break;
            if (GetTickCount64() - t0 > timeoutMs) { TerminateProcess(pi.hProcess, 1); r.timedOut = true; WaitForSingleObject(pi.hProcess, 2000); break; }
        }
        drain(oR, so); drain(eR, se);
        GetExitCodeProcess(pi.hProcess, &r.exitCode);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        r.out = OemToW(so); r.err = OemToW(se);
    }
    CloseHandle(oR); CloseHandle(eR);
    return r;
}

wstring XmlEscape(const wstring& s) {
    wstring o;
    for (wchar_t c : s) {
        switch (c) {
        case L'&': o += L"&amp;"; break;
        case L'<': o += L"&lt;"; break;
        case L'>': o += L"&gt;"; break;
        case L'"': o += L"&quot;"; break;
        case L'\'': o += L"&apos;"; break;
        default: if (c >= 0x20 || c == L'\t') o += c; break;   // 丟棄控制字元
        }
    }
    return o;
}

wstring SchtasksPath() {
    wchar_t d[MAX_PATH]; UINT n = GetSystemDirectoryW(d, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return wstring();
    return wstring(d) + L"\\schtasks.exe";
}

wstring CurrentUserId() {
    wchar_t b[256]; ULONG n = 256;
    if (GetUserNameExW(NameSamCompatible, b, &n)) return b;
    return wstring();
}

wstring TodayDate() {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[16]; swprintf_s(b, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    return b;
}

wstring BuildTaskXml(const TaskSpec& t) {
    wchar_t tm[16]; swprintf_s(tm, L"T%02d:%02d:00", t.sched.hh % 24, t.sched.mm % 60);
    wstring x = L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo>\r\n    <URI>\\" + XmlEscape(t.name) + L"</URI>\r\n    <Description>AI 工具設定檔備份（由 config-md_backup 建立；以已儲存的備份設定執行 --backup）</Description>\r\n  </RegistrationInfo>\r\n"
        L"  <Triggers>\r\n    <CalendarTrigger>\r\n      <StartBoundary>" + XmlEscape(t.startDate) + tm + L"</StartBoundary>\r\n      <Enabled>true</Enabled>\r\n";
    if (t.sched.mode == 1) {
        x += L"      <ScheduleByWeek>\r\n        <DaysOfWeek><";
        x += kDayName[(t.sched.weekday % 7 + 7) % 7];
        x += L" /></DaysOfWeek>\r\n        <WeeksInterval>1</WeeksInterval>\r\n      </ScheduleByWeek>\r\n";
    } else {
        x += L"      <ScheduleByDay><DaysInterval>1</DaysInterval></ScheduleByDay>\r\n";
    }
    x += L"    </CalendarTrigger>\r\n  </Triggers>\r\n"
         L"  <Principals>\r\n    <Principal id=\"Author\">\r\n";
    if (!t.userId.empty()) x += L"      <UserId>" + XmlEscape(t.userId) + L"</UserId>\r\n";
    x += L"      <LogonType>InteractiveToken</LogonType>\r\n      <RunLevel>LeastPrivilege</RunLevel>\r\n    </Principal>\r\n  </Principals>\r\n"
         L"  <Settings>\r\n"
         L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
         L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
         L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n"
         L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n"
         L"    <StartWhenAvailable>true</StartWhenAvailable>\r\n"
         L"    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\r\n"
         L"    <AllowStartOnDemand>true</AllowStartOnDemand>\r\n"
         L"    <Enabled>true</Enabled>\r\n    <Hidden>false</Hidden>\r\n"
         L"    <ExecutionTimeLimit>PT2H</ExecutionTimeLimit>\r\n    <Priority>7</Priority>\r\n"
         L"  </Settings>\r\n"
         L"  <Actions Context=\"Author\">\r\n    <Exec>\r\n"
         L"      <Command>" + XmlEscape(t.exePath) + L"</Command>\r\n"
         L"      <Arguments>--backup</Arguments>\r\n"
         L"      <WorkingDirectory>" + XmlEscape(t.workDir) + L"</WorkingDirectory>\r\n"
         L"    </Exec>\r\n  </Actions>\r\n</Task>\r\n";
    return x;
}

bool WriteTaskXmlFile(const wstring& path, const wstring& xml, DWORD& err) {
    std::string d = "\xFF\xFE";
    d.append(reinterpret_cast<const char*>(xml.data()), xml.size() * sizeof(wchar_t));
    return WriteFileAtomic(path, d.data(), d.size(), err);
}

bool ParseTaskXml(const wstring& xml, TaskStatus& st) {
    size_t a = xml.find(L"<StartBoundary>");
    if (a == wstring::npos) return false;
    a += 15; size_t b = xml.find(L'<', a);
    if (b == wstring::npos) return false;
    wstring v = Trim(xml.substr(a, b - a));    // YYYY-MM-DDTHH:MM:SS
    if (v.size() < 16 || v[10] != L'T' || v[13] != L':') return false;
    for (size_t i : { 11u, 12u, 14u, 15u }) if (!iswdigit(v[i])) return false;
    Sched s;
    s.hh = (v[11] - L'0') * 10 + (v[12] - L'0'); s.mm = (v[14] - L'0') * 10 + (v[15] - L'0');
    if (s.hh > 23 || s.mm > 59) return false;
    size_t w = xml.find(L"<ScheduleByWeek>");
    if (w != wstring::npos) {
        s.mode = 1;
        size_t e = xml.find(L"</ScheduleByWeek>", w);
        wstring seg = xml.substr(w, e == wstring::npos ? wstring::npos : e - w);
        for (int i = 0; i < 7; i++) if (seg.find(wstring(L"<") + kDayName[i]) != wstring::npos) { s.weekday = i; break; }
    }
    st.trigger = s; st.haveTrigger = true;
    return true;
}

wstring DescribeLastResult(const wstring& v) {
    wstring t = Trim(v);
    if (t.empty()) return t;
    wchar_t* end = nullptr; long long n = wcstoll(t.c_str(), &end, 0);
    if (end == t.c_str() || *end != 0) return t;
    if (n == 0) return L"0（成功）";
    if (n == 267011) return L"267011（尚未執行過）";
    wchar_t b[64]; swprintf_s(b, L"%lld（0x%llX）", n, static_cast<unsigned long long>(static_cast<uint32_t>(n)));
    return b;
}

wstring DescribeTrigger(const Sched& s) {
    wchar_t b[64]; swprintf_s(b, L"%02d:%02d", s.hh, s.mm);
    return (s.mode == 1 ? wstring(L"每週 ") + kDayZh[(s.weekday % 7 + 7) % 7] + L" " : wstring(L"每日 ")) + b;
}

void ParseTaskList(const wstring& text, TaskStatus& st) {
    vector<wstring> lines; size_t pos = 0;
    while (pos < text.size()) {
        size_t e = text.find(L'\n', pos); if (e == wstring::npos) e = text.size();
        wstring ln = Trim(text.substr(pos, e - pos)); pos = e + 1;
        if (!ln.empty()) lines.push_back(ln);
    }
    for (const wstring& ln : lines) {
        size_t c1 = ln.find(L':'), c2 = ln.find(L'：');
        size_t c = c1 < c2 ? c1 : c2;
        if (c == wstring::npos) continue;
        wstring k = ln.substr(0, c), v = Trim(ln.substr(c + 1));
        if (Contains(k, L"Next Run Time") || Contains(k, L"下次執行時間") || Contains(k, L"下一次執行時間")) { if (st.nextRun.empty()) st.nextRun = v; }
        else if (Contains(k, L"Last Run Time") || Contains(k, L"上次執行時間") || Contains(k, L"上一次執行時間")) { if (st.lastRunTime.empty()) st.lastRunTime = v; }
        else if (Contains(k, L"Last Result") || Contains(k, L"上次結果") || Contains(k, L"上一次結果")) { if (st.lastResult.empty()) st.lastResult = v; }
    }
    if (st.nextRun.empty() && st.lastResult.empty()) {   // 解析失敗：保留原始行供顯示
        wstring raw; size_t n = 0;
        for (const wstring& ln : lines) { if (++n > 8) break; if (!raw.empty()) raw += L" ｜ "; raw += ln; }
        st.raw = raw;
    }
}

int TaskExists(const wstring& name) {
    wstring sch = SchtasksPath();
    if (!ValidName(name) || sch.empty() || GetFileAttributesW(sch.c_str()) == INVALID_FILE_ATTRIBUTES) return -1;
    ProcResult x = RunProcess(sch, L"/Query /TN " + name);
    if (!x.started || x.timedOut) return -1;
    return x.exitCode == 0 ? 1 : 0;
}

TaskStatus QueryTask(const wstring& name) {
    TaskStatus st;
    wstring sch = SchtasksPath();
    if (!ValidName(name) || sch.empty() || GetFileAttributesW(sch.c_str()) == INVALID_FILE_ATTRIBUTES) { st.error = L"找不到 schtasks.exe"; return st; }
    ProcResult x = RunProcess(sch, L"/Query /TN " + name + L" /XML");
    if (!x.started) { st.error = L"無法執行 schtasks.exe：" + ErrText(x.startErr); return st; }
    if (x.timedOut) { st.error = L"schtasks.exe 逾時"; return st; }
    st.queried = true;
    if (x.exitCode != 0) { st.exists = false; return st; }   // 工作不存在（錯誤訊息為當地語系，不解析）
    st.exists = true;
    ParseTaskXml(x.out, st);
    ProcResult l = RunProcess(sch, L"/Query /TN " + name + L" /FO LIST /V");
    if (l.started && !l.timedOut && l.exitCode == 0) ParseTaskList(l.out, st);
    else st.error = L"無法取得下次執行時間／上次結果";
    return st;
}

static void LogProc(const std::function<void(const wstring&)>& log, const wchar_t* what, const ProcResult& r) {
    if (!log) return;
    if (!r.started) { log(wstring(L"[排程] ") + what + L" 失敗：無法執行 schtasks.exe（" + ErrText(r.startErr) + L"）"); return; }
    if (r.timedOut) { log(wstring(L"[排程] ") + what + L" 失敗：schtasks.exe 逾時（30 秒）"); return; }
    wstring m = Trim(r.err.empty() ? r.out : r.err);
    if (r.exitCode != 0) log(wstring(L"[排程] ") + what + L" 失敗（結束碼 " + std::to_wstring(r.exitCode) + L"）：" + m);
    else if (!m.empty()) log(wstring(L"[排程] ") + m);
}

bool CreateTask(const TaskSpec& t, const wstring& name, const std::function<void(const wstring&)>& log) {
    wstring sch = SchtasksPath();
    if (!ValidName(name) || sch.empty() || GetFileAttributesW(sch.c_str()) == INVALID_FILE_ATTRIBUTES) { if (log) log(L"[排程] 找不到 schtasks.exe"); return false; }
    if (t.exePath.find(L'"') != wstring::npos || t.exePath.empty()) { if (log) log(L"[排程] 程式路徑無效"); return false; }
    wchar_t tp[MAX_PATH]; DWORD n = GetTempPathW(MAX_PATH, tp);
    if (n == 0 || n >= MAX_PATH) { if (log) log(L"[排程] 無法取得暫存資料夾"); return false; }
    wstring tmp = wstring(tp) + L"config-md_backup_task_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()) + L".xml";
    DWORD e = 0;
    if (!WriteTaskXmlFile(tmp, BuildTaskXml(t), e)) { if (log) log(L"[排程] 無法寫入暫存的工作 XML：" + ErrText(e)); return false; }
    ProcResult r = RunProcess(sch, L"/Create /TN " + name + L" /XML \"" + tmp + L"\" /F");
    DeleteFileW(tmp.c_str());
    LogProc(log, L"建立／更新排程工作", r);
    if (!(r.started && !r.timedOut && r.exitCode == 0)) return false;
    if (TaskExists(name) != 1) { if (log) log(L"[排程] 建立後驗證失敗：schtasks /Query /TN " + name + L" 找不到工作"); return false; }   // 建立後立即驗證
    if (log) log(L"[排程] 已驗證：工作 \\" + name + L" 存在於工作排程器程式庫（根目錄）");
    return true;
}

bool DeleteTask(const wstring& name, const std::function<void(const wstring&)>& log) {
    wstring sch = SchtasksPath();
    if (!ValidName(name) || sch.empty() || GetFileAttributesW(sch.c_str()) == INVALID_FILE_ATTRIBUTES) { if (log) log(L"[排程] 找不到 schtasks.exe"); return false; }
    ProcResult r = RunProcess(sch, L"/Delete /TN " + name + L" /F");
    LogProc(log, L"移除排程工作", r);
    return r.started && !r.timedOut && r.exitCode == 0;
}

}   // namespace cb
