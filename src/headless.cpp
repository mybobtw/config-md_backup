// 無視窗備份實作
#include "headless.h"
#include <cwctype>

namespace cb {

const wchar_t* const kJobMutexName = L"Local\\config-md_backup_x64_job";

JobLock::JobLock(const wchar_t* name) {
    h_ = CreateMutexW(nullptr, FALSE, name);
    if (!h_) return;
    DWORD w = WaitForSingleObject(h_, 0);
    acquired_ = (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED);
}
JobLock::~JobLock() {
    if (h_) { if (acquired_) ReleaseMutex(h_); CloseHandle(h_); }
}

static bool AbsPath(const wstring& p) {
    return (p.size() >= 3 && iswalpha(p[0]) && p[1] == L':' && p[2] == L'\\') || (p.size() > 2 && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?' && p[2] != L'.');
}

int RunHeadlessBackup(const Env& env, const Settings& s, const wchar_t* mutexName, const std::function<void(const wstring&)>& log, const SevenZipHooks& hooks) {
    auto L = [&](const wstring& m) { if (log) log(m); };
    JobLock lock(mutexName);
    if (!lock.acquired()) { L(L"[排程] 另一個備份工作正在執行，本次略過（結束碼 3）"); return kExitBusy; }
    L(L"[排程] --backup 開始（使用已儲存的設定）");
    if (!AbsPath(s.dest)) { L(L"[排程] 失敗：備份目的地必須是完整路徑（結束碼 2）"); return kExitFatal; }
    Options o;
    for (int i = 0; i < kGroupCount; i++) o.groups[i] = s.groups[i];
    o.projects = s.projects;
    o.excludeDirs = SplitList(s.exclude);
    o.onLog = log;
    if (s.sevenZip) {
        SevenZipInfo z = DetectSevenZip(env, hooks);
        if (!z.found) { L(L"[排程] 失敗：找不到 7z.exe，無法建立 7z 備份（可安裝 7-Zip：winget install --id 7zip.7zip -e，或在備份頁改用資料夾格式）（結束碼 2）"); return kExitFatal; }
        o.sevenZipPath = z.path;
    }
    Report r = Backup(env, o, s.dest, s.sevenZip);
    if (r.fatal) { L(L"[排程] 備份失敗：" + r.message + L"（結束碼 2）"); return kExitFatal; }
    if (s.keep > 0) {
        int pruned = PruneOld(s.dest, s.keep);
        if (pruned) L(L"[清理] 已刪除 " + std::to_wstring(pruned) + L" 份舊備份（保留最新 " + std::to_wstring(s.keep) + L" 份）");
    }
    int code = (r.failed == 0 && r.ok > 0) ? kExitOk : kExitFailed;
    L(L"[排程] --backup 完成：成功 " + std::to_wstring(r.ok) + L"、略過 " + std::to_wstring(r.skipped) + L"、失敗 " + std::to_wstring(r.failed) + L"（結束碼 " + std::to_wstring(code) + L"）");
    return code;
}

}   // namespace cb
