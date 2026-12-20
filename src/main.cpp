// config-md_backup_x64：AI 工具設定檔備份與還原工具（Win32 GUI）
// 結構：part1 記錄／設定／環境檢查 → part2 背景工作 → part3 介面與主程式
// 注意：本程式以 /MT 靜態連結，因此「不需要」檢查 VC++ 執行階段或 tar；7z 備份需要外部的 7-Zip（7z.exe），由環境檢查偵測。
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <objbase.h>
#include <tlhelp32.h>
#include <process.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
using std::min; using std::max;   // gdiplus.h 需要（NOMINMAX）
#pragma warning(push)
#pragma warning(disable: 6385 6386 6387 6101 28251 28252 28253)
#include <gdiplus.h>
#pragma warning(pop)
#include "engine.h"
#include "settings.h"
#include "task.h"
#include "headless.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#ifndef APP_VER
#define APP_VER L"dev"
#endif

using std::wstring; using std::vector;

static const UINT WM_APP_TRAY = WM_APP + 1, WM_APP_DONE = WM_APP + 2, WM_APP_LOG = WM_APP + 3, WM_APP_SHOW = WM_APP + 4;

// ================= 全域狀態 =================
static wstring g_dataDir, g_iniPath, g_xmlPath, g_logPath, g_exePath;
static bool g_smoke = false, g_trayStart = false, g_dataFallback = false, g_backupMode = false;
static HWND g_wnd = nullptr;
static DWORD g_uiTid = 0;
static std::atomic<bool> g_cancel{ false };
static std::atomic<bool> g_busy{ false };
static std::atomic<int> g_progDone{ 0 }, g_progTotal{ 0 };
static HANDLE g_workerH = nullptr;

// ================= 記錄（執行緒安全；檔案 5MB 輪替；同時送到日誌頁） =================
static std::mutex g_logMx;
static std::deque<wstring> g_logQ;
static std::string ToUtf8(const wstring& s) { return cb::WToUtf8(s); }
static void Log(const wstring& msg) {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t ts[48]; swprintf_s(ts, L"%04d-%02d-%02d %02d:%02d:%02d  ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::lock_guard<std::mutex> lk(g_logMx);
    g_logQ.push_back(wstring(ts + 11) + msg + L"\r\n");
    if (g_logQ.size() > 2000) g_logQ.pop_front();
    if (!g_logPath.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 5u * 1024 * 1024)
            MoveFileExW(g_logPath.c_str(), (g_logPath + L".1").c_str(), MOVEFILE_REPLACE_EXISTING);
        std::string line = ToUtf8(wstring(ts) + msg + L"\r\n");
        HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &w, nullptr); CloseHandle(h); }
    }
    if (g_wnd) PostMessageW(g_wnd, WM_APP_LOG, 0, 0);
}

// ================= 資料夾與崩潰處理 =================
static bool DirWritable(const wstring& d) {
    wstring t = d + L"\\.wtest" + std::to_wstring(GetCurrentProcessId());
    HANDLE h = CreateFileW(cb::LongPath(t).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}
static void InitDataDir() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);
    g_exePath = p;
    wstring dir = g_exePath.substr(0, g_exePath.rfind(L'\\'));
    if (g_smoke) {
        wchar_t t[MAX_PATH]; GetTempPathW(MAX_PATH, t);
        dir = wstring(t) + L"config-md_backup_smoke";
        CreateDirectoryW(dir.c_str(), nullptr);
    } else if (!DirWritable(dir)) {
        wchar_t la[MAX_PATH] = L"";
        if (SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, la) != S_OK) GetTempPathW(MAX_PATH, la);
        dir = wstring(la) + L"\\config-md_backup";
        CreateDirectoryW(dir.c_str(), nullptr);
        g_dataFallback = true;
    }
    g_dataDir = dir;
    g_iniPath = dir + L"\\config-md_backup.ini";
    g_xmlPath = dir + L"\\config-md_backup.xml";
    g_logPath = dir + L"\\config-md_backup.log";
}
static LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* ep) {
    wchar_t b[64]; swprintf_s(b, L"未處理的例外 0x%08lX", ep->ExceptionRecord->ExceptionCode);
    Log(b);
    return EXCEPTION_EXECUTE_HANDLER;
}
static void TerminateHandler() { Log(L"std::terminate 被呼叫"); ExitProcess(3); }

// ================= 設定（XML：config-md_backup.xml，見 settings.h） =================
typedef cb::Settings Cfg;
static Cfg g_cfg;     // 目前工作中的設定（介面的值）
static Cfg g_saved;   // 已寫入 XML 的設定；與介面不同＝尚未儲存

static wstring DefaultDest() {
    wchar_t b[MAX_PATH] = L""; DWORD n = GetEnvironmentVariableW(L"USERPROFILE", b, MAX_PATH);
    return (n > 0 && n < MAX_PATH ? wstring(b) : wstring(L"C:")) + L"\\config-md_backup";
}

static cb::LoadResult LoadCfg() {
    g_cfg = Cfg(); g_cfg.dest = DefaultDest();
    cb::LoadResult r = cb::LoadSettings(g_xmlPath, g_iniPath, g_cfg, [](const wstring& m) { Log(m); });
    g_saved = g_cfg;
    return r;
}
// 設定只在使用者按下「儲存設定」（或結束時選擇儲存）才寫入 XML；不做任何自動儲存
static bool SaveCfgNow() {
    DWORD e = 0;
    if (!cb::SaveSettings(g_xmlPath, g_cfg, e)) { Log(L"[失敗] 設定檔儲存失敗：" + cb::ErrText(e)); return false; }
    g_saved = g_cfg;
    Log(L"[設定] 已儲存到 " + g_xmlPath);
    return true;
}
// 只更新 XML 內 <schedule>（排程頁預填值）：讀出已儲存的設定、改排程欄位、寫回；不碰備份頁尚未儲存的欄位
static bool SaveSchedToXml(const cb::Sched& sc) {
    Cfg d; d.dest = DefaultDest();
    cb::LoadResult r = cb::LoadSettings(g_xmlPath, g_iniPath, d, [](const wstring& m) { Log(m); });
    if (r != cb::LoadResult::Ok && r != cb::LoadResult::Migrated) return false;   // 尚無設定檔或格式錯誤：不建立／不覆寫
    d.sched = sc;
    DWORD e = 0;
    if (!cb::SaveSettings(g_xmlPath, d, e)) { Log(L"[失敗] 排程欄位寫入設定檔失敗：" + cb::ErrText(e)); return false; }
    g_cfg.sched = sc; g_saved.sched = sc;
    return true;
}

// ================= 啟動環境檢查（AGENTS.md 規則 5） =================
enum EnvState { kEnvOk = 0, kEnvInfo = 1, kEnvWarn = 2, kEnvBad = 3 };
struct EnvItem { wstring name; int state; wstring detail, fix; };
static vector<EnvItem> CheckEnv() {
    vector<EnvItem> v;
    cb::Env env = cb::RealEnv();
    typedef LONG(WINAPI* RtlGetVersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW vi{}; vi.dwOSVersionInfoSize = sizeof vi;
    if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
        if (auto fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(nt, "RtlGetVersion")))) fn(&vi);
    if (vi.dwBuildNumber != 0 && vi.dwBuildNumber < 17763)
        v.push_back({ L"OS 版本", kEnvBad, L"Windows 版本過舊（build " + std::to_wstring(vi.dwBuildNumber) + L"，需要 17763 以上的 64 位元 Windows 10/11）", L"usoclient StartInteractiveScan" });
    else v.push_back({ L"OS 版本", kEnvOk, L"build " + std::to_wstring(vi.dwBuildNumber) + L"（需要 17763 以上）", L"" });
    if (env.home.empty() || GetFileAttributesW(env.home.c_str()) == INVALID_FILE_ATTRIBUTES)
        v.push_back({ L"使用者資料夾", kEnvBad, L"找不到使用者資料夾（%USERPROFILE%），無法偵測設定檔", L"echo %USERPROFILE%   （確認環境變數指向存在的資料夾）" });
    else v.push_back({ L"使用者資料夾", kEnvOk, env.home, L"" });
    // 備份目的地可寫入（目的地不存在時，往上找最近的存在的上層資料夾）
    wstring dest = g_cfg.dest;
    wstring probe = dest;
    while (!probe.empty() && GetFileAttributesW(probe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        size_t c = probe.find_last_of(L'\\');
        if (c == wstring::npos || c < 3) { probe.clear(); break; }
        probe.resize(c);
    }
    bool writable = !probe.empty() && DirWritable(probe);
    if (!writable)
        v.push_back({ L"備份位置可寫入", kEnvBad, L"備份目的地無法寫入：" + dest, L"New-Item -ItemType Directory -Force -Path \"" + dest + L"\"   ；   icacls \"" + dest + L"\" /grant \"%USERNAME%:(OI)(CI)M\"" });
    else v.push_back({ L"備份位置可寫入", kEnvOk, dest, L"" });
    DWORD cfa = 0, sz = sizeof cfa;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows Defender\\Windows Defender Exploit Guard\\Controlled Folder Access", L"EnableControlledFolderAccess", RRF_RT_REG_DWORD, nullptr, &cfa, &sz) == ERROR_SUCCESS && cfa == 1)
        v.push_back({ L"受控資料夾存取", kEnvBad, L"Windows「受控資料夾存取」已啟用，可能阻擋本程式寫入備份或還原設定檔", L"Add-MpPreference -ControlledFolderAccessAllowedApplications \"" + g_exePath + L"\"" });
    else v.push_back({ L"受控資料夾存取", kEnvOk, L"未啟用", L"" });
    if (!writable) v.push_back({ L"磁碟剩餘空間", kEnvInfo, L"備份位置不可寫入，略過檢查", L"" });
    else {
        ULARGE_INTEGER fa{};
        if (!GetDiskFreeSpaceExW(probe.c_str(), &fa, nullptr, nullptr)) v.push_back({ L"磁碟剩餘空間", kEnvInfo, L"無法取得剩餘空間", L"" });
        else if (fa.QuadPart < 200ull * 1024 * 1024) v.push_back({ L"磁碟剩餘空間", kEnvBad, L"備份目的地所在磁碟剩餘空間不足 200 MB（剩 " + std::to_wstring(fa.QuadPart / (1024 * 1024)) + L" MB）", L"cleanmgr /sd" });
        else v.push_back({ L"磁碟剩餘空間", kEnvOk, L"剩餘 " + std::to_wstring(fa.QuadPart / (1024 * 1024)) + L" MB（需要 200 MB 以上）", L"" });
    }
    bool inOd = false;
    for (const wchar_t* od : { L"OneDrive", L"OneDriveConsumer", L"OneDriveCommercial" }) {
        wchar_t b[MAX_PATH]; DWORD n = GetEnvironmentVariableW(od, b, MAX_PATH);
        if (n > 0 && n < MAX_PATH && (cb::IsUnder(dest, b) || cb::CmpPath(dest, b) == 0)) { inOd = true; break; }
    }
    if (inOd) v.push_back({ L"備份位置不在 OneDrive", kEnvBad, L"備份目的地位於 OneDrive 內：備份含 .env 的 API 金鑰與帳號資訊，會被上傳到雲端，有外洩風險", L"New-Item -ItemType Directory -Force C:\\config-md_backup   （再於「備份」頁把目的地改為 C:\\config-md_backup）" });
    else v.push_back({ L"備份位置不在 OneDrive", kEnvOk, L"不在 OneDrive 內", L"" });
    if (g_dataFallback) v.push_back({ L"程式資料夾可寫入", kEnvWarn, L"程式所在資料夾無法寫入，設定與記錄改存於：" + g_dataDir, L"（僅提醒）若要改回程式資料夾，請把程式移到可寫入的位置" });
    else v.push_back({ L"程式資料夾可寫入", kEnvOk, L"設定與記錄存於程式所在資料夾", L"" });
    // 外部相依：7-Zip（7z.exe），7z 備份與還原 .7z 需要
    {
        cb::SevenZipInfo z = cb::DetectSevenZip(env);
        if (z.found) v.push_back({ L"7-Zip（7z.exe）", kEnvOk, z.path, L"" });
        else {
            wstring lst;
            for (const wstring& c : z.checked) { if (!lst.empty()) lst += L"；"; lst += c; }
            v.push_back({ L"7-Zip（7z.exe）", kEnvBad, L"找不到 7z.exe（已檢查：" + lst + L"）。未安裝時無法建立／還原 7z 備份，資料夾格式不受影響", L"winget install --id 7zip.7zip -e" });
        }
    }
    // 工作排程器（schtasks.exe）：排程功能需要
    {
        wstring sch = cb::SchtasksPath();
        bool have = !sch.empty() && GetFileAttributesW(sch.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (!have) v.push_back({ L"工作排程器（schtasks.exe）", kEnvBad, L"找不到 %SystemRoot%\\System32\\schtasks.exe，無法建立排程工作（手動備份不受影響）", L"sfc /scannow" });
        else {
            v.push_back({ L"工作排程器（schtasks.exe）", kEnvOk, sch, L"" });
            int ex = cb::TaskExists(cb::kTaskName);
            if (ex > 0) v.push_back({ L"排程工作", kEnvInfo, wstring(L"已建立：") + cb::kTaskName + L"（可用 taskschd.msc 檢視）", L"" });
            else if (ex == 0) v.push_back({ L"排程工作", kEnvInfo, wstring(L"尚未建立：") + cb::kTaskName + L"（可在「排程」頁建立）", L"" });
            else v.push_back({ L"排程工作", kEnvInfo, L"無法查詢排程工作狀態", L"" });
        }
    }
    // 相關程式安裝偵測（未安裝只是資訊，不算問題）
    auto inst = cb::DetectInstalled(env);
    for (const auto& in : inst) {
        if (in.group == cb::kProject) continue;
        wstring nm = wstring(L"程式偵測：") + cb::GroupName(in.group);
        if (in.installed) v.push_back({ nm, kEnvOk, L"已安裝（" + in.evidence + L"）", L"" });
        else {
            wstring lst;
            for (const wstring& c : in.checked) { if (!lst.empty()) lst += L"；"; lst += c; }
            v.push_back({ nm, kEnvInfo, L"未安裝（已檢查：" + lst + L"，皆未找到）", L"" });
        }
    }
    return v;
}
static bool EnvHasProblem(const vector<EnvItem>& v) { for (auto& e : v) if (e.state >= kEnvWarn) return true; return false; }
static const wchar_t* EnvMark(int s) { return s == kEnvOk ? L"✔ 正常　" : s == kEnvInfo ? L"ℹ 資訊　" : s == kEnvWarn ? L"⚠ 警告　" : L"✘ 問題　"; }
static const wchar_t* EnvLabel(int s) { return s == kEnvOk ? L"✔ 正常" : s == kEnvInfo ? L"ℹ 資訊" : s == kEnvWarn ? L"⚠ 警告" : L"✘ 問題"; }
static const COLORREF kEnvClr[4] = { RGB(16,137,62), RGB(0,102,170), RGB(200,110,0), RGB(196,43,28) };

// ================= 背景工作 =================
struct JobArg {
    int kind = 0;                 // 0 備份 1 還原
    cb::Env env; cb::Options opt;
    wstring dest; bool sevenZip = true; int keep = 0;
    cb::RestorePlan plan;
};
struct JobRes { int kind = 0; cb::Report rep; int pruned = 0; };
static std::mutex g_resMx; static JobRes g_res;

static unsigned __stdcall WorkerProc(void* p) {
    std::unique_ptr<JobArg> a(static_cast<JobArg*>(p));
    JobRes r; r.kind = a->kind;
    std::unique_ptr<cb::JobLock> lock;   // 備份工作與 --backup 互斥（同一執行緒取得與釋放）
    if (a->kind == 0) lock.reset(new cb::JobLock(cb::kJobMutexName));
    if (lock && !lock->acquired()) {
        r.rep.fatal = true; r.rep.message = L"另一個備份工作（排程或其他視窗）正在執行，請稍後再試";
        Log(L"[失敗] " + r.rep.message);
    } else try {
        a->opt.cancel = &g_cancel;
        a->opt.onLog = [](const wstring& s) { Log(s); };
        a->opt.onProgress = [](int d, int t) { g_progDone = d; g_progTotal = t; };
        if (a->kind == 0) {
            r.rep = cb::Backup(a->env, a->opt, a->dest, a->sevenZip);
            if (!r.rep.fatal && !r.rep.cancelled && a->keep > 0) {
                r.pruned = cb::PruneOld(a->dest, a->keep);
                if (r.pruned) Log(L"[清理] 已刪除 " + std::to_wstring(r.pruned) + L" 份舊備份（保留最新 " + std::to_wstring(a->keep) + L" 份）");
            }
        } else {
            r.rep = cb::ExecuteRestore(a->plan, a->opt);
        }
    } catch (...) { r.rep.fatal = true; r.rep.message = L"背景工作發生例外"; }
    lock.reset();
    { std::lock_guard<std::mutex> lk(g_resMx); g_res = r; }
    g_busy = false;
    if (g_wnd) PostMessageW(g_wnd, WM_APP_DONE, 0, 0);
    return 0;
}
static bool StartJob(std::unique_ptr<JobArg> a) {
    bool exp = false;
    if (!g_busy.compare_exchange_strong(exp, true)) return false;
    g_cancel = false; g_progDone = 0; g_progTotal = 0;
    if (g_workerH) { CloseHandle(g_workerH); g_workerH = nullptr; }
    unsigned tid = 0;
    g_workerH = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, WorkerProc, a.get(), 0, &tid));
    if (!g_workerH) { g_busy = false; return false; }
    a.release();
    return true;
}

// ================= 介面 =================
enum {
    ID_TAB = 100,
    ID_B_LIST = 110, ID_B_G0, ID_B_G1, ID_B_G2, ID_B_G3, ID_B_G4, ID_B_PROJ, ID_B_PADD, ID_B_PDEL, ID_B_DEST, ID_B_BROWSE, ID_B_FOLDER, ID_B_7Z, ID_B_KEEP, ID_B_EXCL,
    ID_B_RUN, ID_B_CANCEL, ID_B_REDETECT, ID_B_OPEN, ID_B_PROG, ID_B_CUR, ID_B_SAVE, ID_B_DIRTY,
    ID_R_LIST = 140, ID_R_REFRESH, ID_R_PICKARC, ID_R_PICKDIR, ID_R_SEL, ID_R_ORIG, ID_R_ALT, ID_R_ALTDIR, ID_R_ALTBROWSE, ID_R_RUN, ID_R_CANCEL, ID_R_PROG, ID_R_HINT,
    ID_S_DAILY = 170, ID_S_WEEKLY, ID_S_DAY, ID_S_HH, ID_S_MM, ID_S_STATE, ID_S_TRIG, ID_S_NEXT, ID_S_LAST, ID_S_AUTO, ID_S_CREATE, ID_S_DELETE, ID_S_REFRESH, ID_S_OPENMMC, ID_S_HELP,
    ID_L_EDIT = 190, ID_L_CLEAR, ID_L_OPENLOG, ID_L_OPENDEST, ID_L_ENVLIST, ID_L_ENV, ID_L_COPY,
    ID_A_LINK1 = 210, ID_A_LINK2,
    ID_TM_UI = 900,
    ID_TRAY_SHOW = 950, ID_TRAY_RUN, ID_TRAY_EXIT
};
static HWND g_tab, g_status, g_logEdit, g_envList;
static vector<EnvItem> g_env;
static HFONT g_font;
static vector<std::pair<HWND, int>> g_ctl;
static vector<HWND> g_aboutText;
static std::map<int, COLORREF> g_btnClr;
static const COLORREF g_tabClr[5] = { RGB(0,120,215), RGB(16,137,62), RGB(202,80,16), RGB(136,23,152), RGB(96,96,96) };
static const COLORREF kSave = RGB(0,110,90), kBlue = RGB(0,120,215), kGreen = RGB(16,137,62), kOrange = RGB(202,80,16), kPurple = RGB(136,23,152), kRed = RGB(196,43,28), kTeal = RGB(0,130,153), kGray = RGB(96,96,96);
// 「備份」頁偵測清單的群組配色（文字色 + 淺色底），依 cb::Group 索引
static const COLORREF kGroupText[cb::kGroupCount] = { RGB(170,65,10), RGB(0,85,165), RGB(0,105,65), RGB(105,35,145), RGB(60,60,60) };
static const COLORREF kGroupBack[cb::kGroupCount] = { RGB(253,238,226), RGB(228,240,252), RGB(226,246,235), RGB(243,233,250), RGB(240,240,240) };
static vector<int> g_rowGroup;   // 偵測清單每一列所屬群組
static NOTIFYICONDATAW g_nid; static wstring g_trayTip;
static UINT g_msgTaskbar = 0;
static bool g_exiting = false, g_taskQueried = false;
static wstring g_restorePath;
static vector<cb::Installed> g_inst;
static vector<cb::BackupInfo> g_baks;

static HWND H(int id) { return GetDlgItem(g_wnd, id); }
static wstring Txt(int id) { int n = GetWindowTextLengthW(H(id)); wstring s(static_cast<size_t>(n) + 1, 0); GetWindowTextW(H(id), &s[0], n + 1); s.resize(static_cast<size_t>(n)); return s; }
// 透明控制項改字時，先隱藏並讓父視窗重畫該區底圖，避免殘影
static void SetCtlText(HWND c, const wstring& s) {
    if (!c) return;
    wchar_t cls[16] = {}; GetClassNameW(c, cls, 16);
    bool transparent = !_wcsicmp(cls, L"Static") || (!_wcsicmp(cls, L"Button") && !(GetWindowLongW(c, GWL_STYLE) & BS_OWNERDRAW));
    if (!transparent || !IsWindowVisible(c)) { SetWindowTextW(c, s.c_str()); return; }
    int n = GetWindowTextLengthW(c); wstring cur(static_cast<size_t>(n) + 1, 0); GetWindowTextW(c, &cur[0], n + 1); cur.resize(static_cast<size_t>(n));
    if (cur == s) return;
    RECT r; GetWindowRect(c, &r); MapWindowPoints(nullptr, g_wnd, reinterpret_cast<POINT*>(&r), 2);
    ShowWindow(c, SW_HIDE); RedrawWindow(g_wnd, &r, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    SetWindowTextW(c, s.c_str()); ShowWindow(c, SW_SHOW);
}
static void SetTxt(int id, const wstring& s) { SetCtlText(H(id), s); }
static bool Checked(int id) { return SendMessageW(H(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
static void SetChecked(int id, bool b) { SendMessageW(H(id), BM_SETCHECK, b ? BST_CHECKED : BST_UNCHECKED, 0); }
static void SetStatusText(const wstring& s) { if (g_status) SetCtlText(g_status, s); }
static int ComboSel(int id) { return static_cast<int>(SendMessageW(H(id), CB_GETCURSEL, 0, 0)); }
static void ComboAdd(int id, const wstring& s) { SendMessageW(H(id), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s.c_str())); }

static void ShowPage(int pg) { for (auto& c : g_ctl) ShowWindow(c.first, c.second == pg ? SW_SHOW : SW_HIDE); }
static HWND Mk(int pg, const wchar_t* cls, const wchar_t* txt, DWORD st, int x, int y, int w, int h, int id, COLORREF clr = 0) {
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | st, x, y, w, h, g_wnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
    g_ctl.push_back({ c, pg }); if (clr) g_btnClr[id] = clr; return c;
}
static HWND Lbl(int pg, const wchar_t* t, int x, int y, int w = 110, int id = 0) { return Mk(pg, L"STATIC", t, SS_LEFT, x, y + 4, w, 22, id); }
static void Btn(int pg, const wchar_t* t, int x, int y, int w, int id, COLORREF c) { Mk(pg, L"BUTTON", t, BS_OWNERDRAW | WS_TABSTOP, x, y, w, 32, id, c); }
static void Edt(int pg, int x, int y, int w, int id, DWORD extra = 0) { Mk(pg, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP | extra, x, y, w, 26, id); }
static void Cmb(int pg, int x, int y, int w, int id) { Mk(pg, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, 240, id); }
static void Chk(int pg, const wchar_t* t, int x, int y, int w, int id) { Mk(pg, L"BUTTON", t, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 24, id); }
static void Rad(int pg, const wchar_t* t, int x, int y, int w, int id, bool first) { Mk(pg, L"BUTTON", t, BS_AUTORADIOBUTTON | WS_TABSTOP | (first ? WS_GROUP : 0), x, y, w, 24, id); }
static HWND Lst(int pg, int x, int y, int w, int h, int id, std::initializer_list<std::pair<const wchar_t*, int>> cols) {
    HWND l = Mk(pg, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, x, y, w, h, id);
    ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    int i = 0; for (auto& c : cols) { LVCOLUMNW lc{}; lc.mask = LVCF_TEXT | LVCF_WIDTH; lc.pszText = const_cast<LPWSTR>(c.first); lc.cx = c.second; ListView_InsertColumn(l, i++, &lc); }
    return l;
}
static void LvSet(HWND l, int row, int col, const wstring& s) { ListView_SetItemText(l, row, col, const_cast<LPWSTR>(s.c_str())); }
static void LvRows(HWND l, size_t n) {
    int cur = ListView_GetItemCount(l);
    while (cur > static_cast<int>(n)) ListView_DeleteItem(l, --cur);
    while (cur < static_cast<int>(n)) { LVITEMW it{}; it.mask = LVIF_TEXT; it.iItem = cur; it.pszText = const_cast<LPWSTR>(L""); ListView_InsertItem(l, &it); cur++; }
}
static int LvSel(int id) { return ListView_GetNextItem(H(id), -1, LVNI_SELECTED); }

static wstring HumanSize(uint64_t n) {
    wchar_t b[48];
    if (n < 1024) swprintf_s(b, L"%llu B", static_cast<unsigned long long>(n));
    else if (n < 1024ull * 1024) swprintf_s(b, L"%.1f KB", static_cast<double>(n) / 1024.0);
    else if (n < 1024ull * 1024 * 1024) swprintf_s(b, L"%.1f MB", static_cast<double>(n) / 1048576.0);
    else swprintf_s(b, L"%.2f GB", static_cast<double>(n) / 1073741824.0);
    return b;
}

// ---- PNG 資源（GDI+） ----
static HBITMAP g_bmpBgWm = nullptr, g_bmpBgAbout = nullptr;
static HBRUSH g_brBgWm = nullptr, g_brBgAbout = nullptr;      // 以底圖建立的圖樣筆刷：靜態文字用來「透明」繪製   // 整頁底圖快取：浮水印／浮水印＋關於頁標誌
static const BYTE kWatermarkAlpha = 26;                       // 浮水印不透明度 26/255 ≈ 10%

static bool GdiplusEnsure() {
    static ULONG_PTR tok = 0; Gdiplus::GdiplusStartupInput in;
    return tok || Gdiplus::GdiplusStartup(&tok, &in, nullptr) == Gdiplus::Ok;
}
static Gdiplus::Bitmap* LoadPngRaw(int resId) {
    if (!GdiplusEnsure()) return nullptr;
    Gdiplus::Bitmap* src = nullptr;
    if (HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(resId), RT_RCDATA))
        if (HGLOBAL g = LoadResource(nullptr, r))
            if (IStream* st = SHCreateMemStream(static_cast<const BYTE*>(LockResource(g)), SizeofResource(nullptr, r))) {
                src = Gdiplus::Bitmap::FromStream(st);
                if (src && src->GetLastStatus() == Gdiplus::Ok) {   // 解碼為獨立記憶體點陣圖，之後才可釋放串流
                    Gdiplus::Bitmap* cp = src->Clone(0, 0, static_cast<INT>(src->GetWidth()), static_cast<INT>(src->GetHeight()), PixelFormat32bppARGB);
                    delete src; src = (cp && cp->GetLastStatus() == Gdiplus::Ok) ? cp : (delete cp, nullptr);
                } else { delete src; src = nullptr; }
                st->Release();
            }
    return src;
}
// 預先繪製 900x620 整頁底圖：COLOR_BTNFACE + 置中低透明度浮水印（about 時再疊上左側標誌與右下角 Bob.tw 標誌）
static HBITMAP BuildPageBg(bool about) {
    const int W = 900, H = 620;
    if (!GdiplusEnsure()) return nullptr;
    Gdiplus::Bitmap dst(W, H, PixelFormat32bppARGB);
    { Gdiplus::Graphics gr(&dst);
      COLORREF c = GetSysColor(COLOR_BTNFACE);
      gr.Clear(Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)));
      gr.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic); gr.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
      if (Gdiplus::Bitmap* wm = LoadPngRaw(4)) {
          Gdiplus::ColorMatrix cm = { 1,0,0,0,0, 0,1,0,0,0, 0,0,1,0,0, 0,0,0,kWatermarkAlpha / 255.0f,0, 0,0,0,0,1 };
          Gdiplus::ImageAttributes ia; ia.SetColorMatrix(&cm);
          const int h = 420, w = static_cast<int>(h * static_cast<double>(wm->GetWidth()) / wm->GetHeight() + 0.5);   // 分頁內容區 y 36..590 置中
          gr.DrawImage(wm, Gdiplus::Rect((W - w) / 2, 36 + (554 - h) / 2, w, h), 0, 0, static_cast<INT>(wm->GetWidth()), static_cast<INT>(wm->GetHeight()), Gdiplus::UnitPixel, &ia);
          delete wm;
      }
      if (about) {
          if (Gdiplus::Bitmap* a = LoadPngRaw(2)) { gr.DrawImage(a, 40, 90, 128, 128); delete a; }
          if (Gdiplus::Bitmap* b = LoadPngRaw(3)) { gr.DrawImage(b, 727, 396, 153, 190); delete b; }   // 右下角 Bob.tw 標誌
      }
    }
    HBITMAP hb = nullptr;
    dst.GetHBITMAP(Gdiplus::Color(255, 0, 0, 0), &hb);
    return hb;
}

// ---- 路徑與選取對話框 ----
static bool PickFolder(HWND owner, wstring& out) {
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    DWORD o = 0; d->GetOptions(&o); d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    bool ok = false;
    if (SUCCEEDED(d->Show(owner))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(d->GetResult(&it))) { PWSTR p = nullptr; if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = p; CoTaskMemFree(p); ok = true; } it->Release(); }
    }
    d->Release();
    return ok;
}
static bool PickArchive(HWND owner, wstring& out) {
    wchar_t buf[MAX_PATH * 2] = L"";
    OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof ofn; ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"備份壓縮檔 (*.7z;*.zip)\0*.7z;*.zip\0所有檔案\0*.*\0"; ofn.lpstrFile = buf; ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return false;
    out = buf; return true;
}
static void OpenPath(const wstring& p) { ShellExecuteW(g_wnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
static bool IsAbs(const wstring& p) {
    return (p.size() >= 3 && iswalpha(p[0]) && p[1] == L':' && p[2] == L'\\') || (p.size() > 2 && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?' && p[2] != L'.');
}

// ---- 開機自動啟動（HKCU Run） ----
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunVal = L"config-md_backup";
static bool AutoGet() { return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunVal, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS; }
static void AutoSet(bool on) {
    if (on) { wstring v = L"\"" + g_exePath + L"\" --tray"; RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunVal, REG_SZ, v.c_str(), static_cast<DWORD>((v.size() + 1) * sizeof(wchar_t))); }
    else RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunVal);
}

// ---- 系統匣 ----
static wstring TrayTipText() {
    wstring t = L"config-md_backup";
    if (g_busy) t += L"｜備份／還原執行中";
    return t;
}
static void TrayUpdate() {
    if (!g_wnd) return;
    wstring tip = TrayTipText();
    if (tip == g_trayTip) return;
    g_trayTip = tip;
    wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE); g_nid.uFlags |= NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}
static void TrayAdd() {
    g_nid = {}; g_nid.cbSize = sizeof g_nid; g_nid.hWnd = g_wnd; g_nid.uID = 1; g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    wcscpy_s(g_nid.szTip, L"config-md_backup");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_trayTip.clear(); TrayUpdate();
}
static void Balloon(const wstring& title, const wstring& msg) {
    NOTIFYICONDATAW n = g_nid; n.uFlags = NIF_INFO; n.dwInfoFlags = NIIF_INFO;
    wcsncpy_s(n.szInfoTitle, title.c_str(), _TRUNCATE); wcsncpy_s(n.szInfo, msg.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}
static void ShowMain() { ShowWindow(g_wnd, SW_SHOW); ShowWindow(g_wnd, SW_RESTORE); SetForegroundWindow(g_wnd); }

// ---- 介面 <-> 設定 ----
static void ReadUiToCfg() {
    for (int i = 0; i < cb::kGroupCount; i++) g_cfg.groups[i] = Checked(ID_B_G0 + i);
    g_cfg.haveGroups = true;
    g_cfg.dest = Txt(ID_B_DEST); g_cfg.sevenZip = Checked(ID_B_7Z); g_cfg.exclude = Txt(ID_B_EXCL);
    g_cfg.keep = std::clamp(_wtoi(Txt(ID_B_KEEP).c_str()), 0, 9999);
}
static void SetSchedUi(const cb::Sched& sc) {
    SetChecked(ID_S_DAILY, sc.mode != 1); SetChecked(ID_S_WEEKLY, sc.mode == 1);
    SendMessageW(H(ID_S_DAY), CB_SETCURSEL, static_cast<WPARAM>(sc.weekday), 0);
    SendMessageW(H(ID_S_HH), CB_SETCURSEL, static_cast<WPARAM>(sc.hh), 0); SendMessageW(H(ID_S_MM), CB_SETCURSEL, static_cast<WPARAM>(sc.mm), 0);
    EnableWindow(H(ID_S_DAY), sc.mode == 1);
}
static cb::Sched UiSched() {
    cb::Sched sc; sc.mode = Checked(ID_S_WEEKLY) ? 1 : 0;
    sc.weekday = max(0, ComboSel(ID_S_DAY)); sc.hh = max(0, ComboSel(ID_S_HH)); sc.mm = max(0, ComboSel(ID_S_MM));
    return sc;
}
static void LoadCfgToUi() {
    for (int i = 0; i < cb::kGroupCount; i++) SetChecked(ID_B_G0 + i, g_cfg.groups[i]);
    SetTxt(ID_B_DEST, g_cfg.dest); SetChecked(ID_B_7Z, g_cfg.sevenZip); SetChecked(ID_B_FOLDER, !g_cfg.sevenZip);
    SetTxt(ID_B_EXCL, g_cfg.exclude); SetTxt(ID_B_KEEP, std::to_wstring(g_cfg.keep));
    HWND lb = H(ID_B_PROJ); SendMessageW(lb, LB_RESETCONTENT, 0, 0);
    for (auto& p : g_cfg.projects) SendMessageW(lb, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p.c_str()));
    SetSchedUi(g_cfg.sched);
    SetChecked(ID_S_AUTO, AutoGet());
}
// ---- 尚未儲存偵測：介面（備份頁）與已儲存的設定比較 ----
static bool g_uiReady = false;
static bool CfgDiffers(const Cfg& a, const Cfg& b) {
    if (a.dest != b.dest || a.sevenZip != b.sevenZip || a.exclude != b.exclude || a.keep != b.keep || a.projects != b.projects) return true;
    for (int i = 0; i < cb::kGroupCount; i++) if (a.groups[i] != b.groups[i]) return true;
    return false;
}
static bool IsDirty() { if (!g_uiReady) return false; ReadUiToCfg(); return CfgDiffers(g_cfg, g_saved); }
static void UpdateDirty() { SetTxt(ID_B_DIRTY, IsDirty() ? L"● 設定尚未儲存" : L""); }
static bool DoSave() {
    ReadUiToCfg();
    bool ok = SaveCfgNow();
    SetStatusText(ok ? L"設定已儲存" : L"設定儲存失敗，詳見日誌頁");
    UpdateDirty();
    return ok;
}
static cb::Options MakeOptions() {
    cb::Options o;
    for (int i = 0; i < cb::kGroupCount; i++) o.groups[i] = g_cfg.groups[i];
    o.projects = g_cfg.projects;
    o.excludeDirs = cb::SplitList(g_cfg.exclude);
    return o;
}

// ---- 偵測 ----
static void DoDetect(bool logIt) {
    cb::Env env = cb::RealEnv();
    g_inst = cb::DetectInstalled(env);
    cb::Options o = MakeOptions();
    vector<cb::SourceStatus> st = cb::DetectSources(env, o);
    HWND l = H(ID_B_LIST); LvRows(l, st.size());
    g_rowGroup.clear();
    for (size_t i = 0; i < st.size(); i++) {
        g_rowGroup.push_back(st[i].src.group);
        const cb::Installed& in = g_inst[static_cast<size_t>(st[i].src.group)];
        int row = static_cast<int>(i);
        LvSet(l, row, 0, cb::GroupName(st[i].src.group)); LvSet(l, row, 1, st[i].src.label); LvSet(l, row, 2, st[i].src.abs);
        LvSet(l, row, 3, st[i].exists ? (st[i].isDir ? L"存在（資料夾）" : L"存在") : L"不存在（略過）");
        LvSet(l, row, 4, in.installed ? (st[i].src.group == cb::kProject ? wstring(L"手動新增") : L"已安裝：" + in.evidence) : wstring(L"未偵測到"));
    }
    for (int g = 0; g < cb::kGroupCount; g++) {
        wstring t = wstring(cb::GroupName(g)) + (g == cb::kProject ? L"（手動新增）" : (g_inst[static_cast<size_t>(g)].installed ? L"［已安裝］" : L"［未偵測到］"));
        SetTxt(ID_B_G0 + g, t);
        if (logIt) Log(L"[偵測] " + wstring(cb::GroupName(g)) + L"：" + (g_inst[static_cast<size_t>(g)].installed ? L"已安裝（" + g_inst[static_cast<size_t>(g)].evidence + L"）" : wstring(L"未偵測到")));
    }
    // 第一次執行（設定檔尚無群組選擇）：未偵測到的群組預設不勾選，使用者仍可手動勾選
    if (!g_cfg.haveGroups) {
        for (int g = 0; g < cb::kGroupCount; g++) { g_cfg.groups[g] = g_inst[static_cast<size_t>(g)].installed; SetChecked(ID_B_G0 + g, g_cfg.groups[g]); }
        g_cfg.haveGroups = true;
    }
}
static void RefreshBackups() {
    g_baks = cb::ListBackups(Txt(ID_B_DEST).empty() ? g_cfg.dest : Txt(ID_B_DEST));
    HWND l = H(ID_R_LIST); LvRows(l, g_baks.size());
    for (size_t i = 0; i < g_baks.size(); i++) {
        int row = static_cast<int>(i);
        LvSet(l, row, 0, g_baks[i].name);
        LvSet(l, row, 1, (g_baks[i].kind == cb::BackupKind::SevenZip ? L"7z" : g_baks[i].kind == cb::BackupKind::Zip ? L"ZIP（舊版）" : L"資料夾"));
        LvSet(l, row, 2, g_baks[i].time); LvSet(l, row, 3, HumanSize(g_baks[i].size));
    }
}
// 查詢 Windows 工作排程器中的工作狀態並顯示（呼叫 schtasks.exe，約 1 秒）
static void RefreshTask() {
    HCURSOR oc = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    cb::TaskStatus st = cb::QueryTask();
    SetCursor(oc);
    if (!st.queried) {
        SetTxt(ID_S_STATE, L"工作狀態：無法查詢（" + st.error + L"）");
        SetTxt(ID_S_TRIG, L"排程內容："); SetTxt(ID_S_NEXT, L"下次執行時間："); SetTxt(ID_S_LAST, L"上次結果：");
        return;
    }
    if (!st.exists) {
        SetTxt(ID_S_STATE, wstring(L"工作狀態：不存在（工作名稱 ") + cb::kTaskName + L"）");
        SetTxt(ID_S_TRIG, L"排程內容：（無）"); SetTxt(ID_S_NEXT, L"下次執行時間：（無）"); SetTxt(ID_S_LAST, L"上次結果：（無）");
        return;
    }
    SetTxt(ID_S_STATE, wstring(L"工作狀態：存在（工作名稱 ") + cb::kTaskName + L"）");
    if (st.haveTrigger) { SetTxt(ID_S_TRIG, L"排程內容：" + cb::DescribeTrigger(st.trigger)); SetSchedUi(st.trigger); }
    else SetTxt(ID_S_TRIG, L"排程內容：（無法解析）");
    if (!st.nextRun.empty() || !st.lastResult.empty()) {
        SetTxt(ID_S_NEXT, L"下次執行時間：" + (st.nextRun.empty() ? wstring(L"（無）") : st.nextRun));
        SetTxt(ID_S_LAST, L"上次結果：" + (st.lastResult.empty() ? wstring(L"（無）") : cb::DescribeLastResult(st.lastResult)) + (st.lastRunTime.empty() ? wstring() : L"　上次執行時間：" + st.lastRunTime));
    } else {
        SetTxt(ID_S_NEXT, L"下次執行時間：（無法解析，原始輸出如下）");
        SetTxt(ID_S_LAST, st.raw.empty() ? wstring(L"上次結果：（無）") : st.raw);
    }
}

// ---- 備份 / 還原 ----
static void StartBackup() {
    if (g_busy) { SetStatusText(L"目前有工作進行中"); return; }
    ReadUiToCfg();
    if (!IsAbs(g_cfg.dest)) { SetStatusText(L"備份目的地必須是完整路徑"); Log(L"[失敗] 備份目的地必須是完整路徑"); return; }
    auto a = std::make_unique<JobArg>();
    a->kind = 0; a->env = cb::RealEnv(); a->opt = MakeOptions(); a->dest = g_cfg.dest; a->sevenZip = g_cfg.sevenZip; a->keep = g_cfg.keep;
    Log(L"[備份] 開始備份（使用目前畫面上的設定，不寫入設定檔）");
    if (!StartJob(std::move(a))) { SetStatusText(L"無法啟動背景工作"); return; }
    SetStatusText(L"備份中…");
}
static bool ProcessRunning(const wchar_t* exe) {
    bool found = false;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{}; pe.dwSize = sizeof pe;
    if (Process32FirstW(s, &pe)) do { if (_wcsicmp(pe.szExeFile, exe) == 0) found = true; } while (!found && Process32NextW(s, &pe));
    CloseHandle(s);
    return found;
}
static void StartRestore() {
    if (g_busy) { SetStatusText(L"目前有工作進行中"); return; }
    if (g_restorePath.empty()) { SetStatusText(L"請先選擇要還原的備份"); return; }
    ReadUiToCfg();
    wstring alt;
    if (Checked(ID_R_ALT)) {
        alt = Txt(ID_R_ALTDIR);
        if (!IsAbs(alt)) { SetStatusText(L"指定資料夾必須是完整路徑"); return; }
    }
    cb::Env env = cb::RealEnv();
    cb::RestorePlan plan = cb::PlanRestore(g_restorePath, env, alt);
    if (!plan.valid) {
        Log(L"[失敗] 無法讀取備份：" + plan.error);
        MessageBoxW(g_wnd, (L"無法讀取這份備份：\r\n" + plan.error).c_str(), L"還原", MB_OK | MB_ICONERROR);
        cb::DiscardPlan(plan);
        return;
    }
    int shown = 0;
    for (auto& r : plan.rejected) { if (++shown <= 50) Log(L"[拒絕] " + r); }
    if (plan.items.empty()) { cb::DiscardPlan(plan); MessageBoxW(g_wnd, L"這份備份沒有任何可安全還原的檔案。", L"還原", MB_OK | MB_ICONWARNING); return; }
    wstring m = L"備份：" + g_restorePath + L"\r\n還原位置：" + (alt.empty() ? wstring(L"原始位置") : alt) + L"\r\n\r\n將還原 " + std::to_wstring(plan.items.size()) + L" 個檔案：\r\n";
    for (auto& bc : plan.baseCounts) m += L"  " + bc.first + L"  ：" + std::to_wstring(bc.second) + L" 個\r\n";
    m += L"\r\nPC 上已存在的同名檔案：" + std::to_wstring(plan.overwrite) + L" 個";
    if (plan.overwrite > 0) m += L"\r\n（這些既有檔案不會被覆蓋，會先更名為「原檔名.bak_YYYYMMDD_HHMMSS」留在原資料夾，再寫入還原的檔案；.bak_ 檔案需自行刪除）";
    if (!plan.rejected.empty()) m += L"\r\n\r\n已拒絕不安全的項目：" + std::to_wstring(plan.rejected.size()) + L" 項（詳見日誌）";
    if (plan.needAdmin) m += L"\r\n\r\n警告：包含系統路徑（Program Files / ProgramData），需要以系統管理員身分執行才能寫入。";
    wstring run;
    for (const wchar_t* p : { L"claude.exe", L"antigravity.exe", L"Code.exe" }) if (ProcessRunning(p)) run += wstring(run.empty() ? L"" : L"、") + p;
    if (!run.empty()) m += L"\r\n\r\n警告：偵測到相關程式正在執行（" + run + L"），建議先關閉，避免檔案被鎖定或被程式覆寫回去。";
    m += L"\r\n\r\n確定要還原嗎？";
    if (MessageBoxW(g_wnd, m.c_str(), L"確認還原", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) { cb::DiscardPlan(plan); return; }
    auto a = std::make_unique<JobArg>();
    a->kind = 1; a->plan = plan; a->dest = g_cfg.dest;
    Log(L"[還原] 開始還原 " + g_restorePath);
    if (!StartJob(std::move(a))) { cb::DiscardPlan(plan); SetStatusText(L"無法啟動背景工作"); return; }
    SetStatusText(L"還原中…");
}
static void OnJobDone() {
    JobRes r; { std::lock_guard<std::mutex> lk(g_resMx); r = g_res; }
    SendMessageW(H(ID_B_PROG), PBM_SETPOS, 0, 0); SendMessageW(H(ID_R_PROG), PBM_SETPOS, 0, 0);
    SetTxt(ID_B_CUR, L"");
    wchar_t b[200];
    if (r.kind == 0) {
        if (r.rep.cancelled) { SetStatusText(L"備份已取消"); }
        else if (r.rep.fatal) { SetStatusText(L"備份失敗：" + r.rep.message); }
        else {
            swprintf_s(b, L"備份完成：成功 %d、略過 %d、失敗 %d（%s）", r.rep.ok, r.rep.skipped, r.rep.failed, HumanSize(r.rep.bytes).c_str());
            SetStatusText(b);
        }
        RefreshBackups();
    } else {
        if (r.rep.cancelled) SetStatusText(L"還原已取消");
        else if (r.rep.fatal) SetStatusText(L"還原失敗：" + r.rep.message);
        else SetStatusText(r.rep.message);
        RefreshBackups();
        MessageBoxW(g_wnd, (r.rep.fatal ? L"還原失敗：\r\n" + r.rep.message : r.rep.message + (r.rep.renamed ? L"\r\n已將 " + std::to_wstring(r.rep.renamed) + L" 個原檔更名為 <名稱>.bak_時間，確認無誤後請自行刪除。" : wstring())).c_str(),
                    L"還原", MB_OK | (r.rep.fatal || r.rep.failed ? MB_ICONWARNING : MB_ICONINFORMATION));
    }
    TrayUpdate();
}

// 重新檢查環境並把完整結果填入「日誌」頁的表格（不跳視窗）
static void RunEnvCheck() {
    g_env = CheckEnv();
    if (!g_envList) return;
    SendMessageW(g_envList, WM_SETREDRAW, FALSE, 0);
    LvRows(g_envList, g_env.size());
    for (size_t i = 0; i < g_env.size(); i++) {
        int r = static_cast<int>(i);
        LvSet(g_envList, r, 0, EnvLabel(g_env[i].state)); LvSet(g_envList, r, 1, g_env[i].name);
        LvSet(g_envList, r, 2, g_env[i].detail); LvSet(g_envList, r, 3, g_env[i].fix);
    }
    SendMessageW(g_envList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_envList, nullptr, TRUE);
}
// 複製表格全部列（Tab 分隔）到剪貼簿
static void CopyEnvRows() {
    wstring t = L"狀態\t檢查項目\t結果\t修正指令\r\n";
    for (auto& e : g_env) t += wstring(EnvLabel(e.state)) + L"\t" + e.name + L"\t" + e.detail + L"\t" + e.fix + L"\r\n";
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (t.size() + 1) * sizeof(wchar_t))) {
        wchar_t* d = static_cast<wchar_t*>(GlobalLock(g));
        if (d) { memcpy(d, t.c_str(), (t.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
        else GlobalFree(g);
    }
    CloseClipboard();
}

// ---- 建立所有控制項（客戶區 900x620） ----
static void BuildUi() {
    const wchar_t* tn[] = { L"備份", L"還原", L"排程", L"日誌", L"關於" };
    g_tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | TCS_OWNERDRAWFIXED | WS_CLIPSIBLINGS, 0, 0, 900, 36, g_wnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_TAB)), nullptr, nullptr);
    for (int i = 0; i < 5; i++) { TCITEMW ti{}; ti.mask = TCIF_TEXT; ti.pszText = const_cast<LPWSTR>(tn[i]); TabCtrl_InsertItem(g_tab, i, &ti); }
    TabCtrl_SetItemSize(g_tab, 120, 32);
    g_status = CreateWindowExW(0, L"STATIC", L"就緒", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS, 12, 592, 876, 22, g_wnd, nullptr, nullptr, nullptr);

    // 0 備份
    Lst(0, 20, 46, 860, 170, ID_B_LIST, { { L"群組", 90 }, { L"項目", 200 }, { L"路徑", 290 }, { L"檔案狀態", 100 }, { L"安裝狀態", 170 } });
    const int gx[cb::kGroupCount] = { 20, 200, 380, 540, 700 };
    for (int i = 0; i < cb::kGroupCount; i++) Chk(0, cb::GroupName(i), gx[i], 222, i == cb::kGroupCount - 1 ? 180 : 175, ID_B_G0 + i);
    Lbl(0, L"專案根目錄／Manus 自訂工作區（會掃描 CLAUDE.md、AGENTS.md、.mcp.json、.vscode 等）", 20, 250, 860);
    Mk(0, L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_TABSTOP, 20, 280, 740, 64, ID_B_PROJ);
    Btn(0, L"新增專案", 770, 280, 110, ID_B_PADD, kTeal); Btn(0, L"移除", 770, 312, 110, ID_B_PDEL, kRed);
    Lbl(0, L"備份目的地", 20, 352); Edt(0, 120, 352, 640, ID_B_DEST); Btn(0, L"瀏覽", 770, 349, 110, ID_B_BROWSE, kGray);
    Lbl(0, L"輸出格式", 20, 388); Rad(0, L"資料夾", 120, 389, 90, ID_B_FOLDER, true); Rad(0, L"7z 壓縮檔", 220, 389, 130, ID_B_7Z, false);
    Lbl(0, L"保留份數（0＝全部）", 420, 388, 170); Edt(0, 600, 388, 70, ID_B_KEEP, ES_NUMBER);
    Lbl(0, L"排除目錄", 20, 424); Edt(0, 120, 424, 760, ID_B_EXCL);
    Btn(0, L"一鍵備份", 20, 466, 140, ID_B_RUN, kBlue); Btn(0, L"取消", 168, 466, 90, ID_B_CANCEL, kRed);
    Btn(0, L"重新偵測", 266, 466, 110, ID_B_REDETECT, kTeal); Btn(0, L"開啟備份資料夾", 384, 466, 160, ID_B_OPEN, kGray);
    Btn(0, L"儲存設定", 552, 466, 130, ID_B_SAVE, kSave);
    Mk(0, L"STATIC", L"", SS_LEFT, 692, 470, 190, 24, ID_B_DIRTY);
    Mk(0, PROGRESS_CLASSW, L"", PBS_SMOOTH, 20, 512, 860, 16, ID_B_PROG);
    Mk(0, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 20, 534, 860, 22, ID_B_CUR);
    Mk(0, L"STATIC", L"提醒：備份內含 .env 的 API 金鑰與帳號資訊，請勿放在 OneDrive／雲端同步資料夾。設定只在按「儲存設定」時寫入設定檔。", SS_LEFT, 20, 558, 860, 24, 0);

    // 1 還原
    Lst(1, 20, 46, 860, 240, ID_R_LIST, { { L"名稱", 330 }, { L"類型", 110 }, { L"時間", 200 }, { L"大小", 120 } });
    Btn(1, L"重新整理", 20, 294, 110, ID_R_REFRESH, kTeal); Btn(1, L"選擇備份檔…", 138, 294, 120, ID_R_PICKARC, kGray); Btn(1, L"選擇資料夾…", 266, 294, 140, ID_R_PICKDIR, kGray);
    Lbl(1, L"已選擇", 20, 336, 90); Mk(1, L"STATIC", L"（尚未選擇）", SS_LEFT | SS_ENDELLIPSIS, 110, 340, 770, 22, ID_R_SEL);
    Rad(1, L"還原到原始位置", 20, 378, 200, ID_R_ORIG, true); Rad(1, L"還原到指定資料夾", 240, 378, 200, ID_R_ALT, false);
    Edt(1, 450, 376, 320, ID_R_ALTDIR); Btn(1, L"瀏覽", 780, 373, 100, ID_R_ALTBROWSE, kGray);
    Btn(1, L"一鍵還原", 20, 424, 150, ID_R_RUN, kGreen); Btn(1, L"取消", 178, 424, 90, ID_R_CANCEL, kRed);
    Mk(1, PROGRESS_CLASSW, L"", PBS_SMOOTH, 20, 474, 860, 16, ID_R_PROG);
    Mk(1, L"STATIC", L"說明：還原前會列出筆數與既有檔案數並要求確認；PC 上已存在的同名檔案不會被覆蓋，而是先更名為「原檔名.bak_YYYYMMDD_HHMMSS」（同資料夾）再寫入還原的檔案，這些 .bak_ 檔案不會自動刪除，確認無誤後請自行刪除。還原不會刪除任何多餘的檔案。7z 備份還原時需要 7-Zip（7z.exe）。寫入 Program Files／ProgramData 需系統管理員權限。", SS_LEFT, 20, 504, 860, 80, ID_R_HINT);

    // 2 排程（Windows 工作排程器）
    Lbl(2, L"頻率", 20, 54, 60); Rad(2, L"每日", 90, 55, 80, ID_S_DAILY, true); Rad(2, L"每週", 180, 55, 80, ID_S_WEEKLY, false);
    Lbl(2, L"星期", 290, 54, 60); Cmb(2, 350, 54, 100, ID_S_DAY);
    Lbl(2, L"時", 490, 54, 30); Cmb(2, 520, 54, 70, ID_S_HH); Lbl(2, L"分", 620, 54, 30); Cmb(2, 650, 54, 70, ID_S_MM);
    Btn(2, L"建立／更新排程工作", 20, 108, 230, ID_S_CREATE, kOrange); Btn(2, L"移除排程工作", 258, 108, 170, ID_S_DELETE, kRed); Btn(2, L"重新整理狀態", 436, 108, 170, ID_S_REFRESH, kTeal); Btn(2, L"開啟工作排程器", 614, 108, 170, ID_S_OPENMMC, kPurple);
    Mk(2, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 20, 166, 860, 24, ID_S_STATE); Mk(2, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 20, 196, 860, 24, ID_S_TRIG);
    Mk(2, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 20, 226, 860, 24, ID_S_NEXT); Mk(2, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 20, 256, 860, 24, ID_S_LAST);
    Chk(2, L"隨 Windows 開機自動啟動（啟動後隱藏在系統匣）", 20, 310, 520, ID_S_AUTO);
    Mk(2, L"STATIC", L"排程以『已儲存』的備份設定執行，請先在備份頁按儲存設定。\r\n\r\n說明：排程由 Windows 工作排程器執行（工作名稱 config-md_backup，可用 taskschd.msc 檢視），本程式不需要常駐；到時間會以 config-md_backup_x64.exe --backup 在背景無視窗備份，結果寫入記錄檔（日誌頁可開啟）。電腦在排定時間關機或睡眠時，下次開機／喚醒後會盡快補跑。關閉主視窗即結束程式（排程不受影響）；「開機自動啟動」只是開機後把本程式放在系統匣待命，與排程無關，立即套用。", SS_LEFT, 20, 360, 860, 150, ID_S_HELP);

    // 3 日誌
    g_envList = Lst(3, 20, 46, 860, 300, ID_L_ENVLIST, { { L"狀態", 90 }, { L"檢查項目", 210 }, { L"結果", 240 }, { L"修正指令", 310 } });
    g_logEdit = Mk(3, L"EDIT", L"", WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, 20, 354, 860, 182, ID_L_EDIT);
    SendMessageW(g_logEdit, EM_SETLIMITTEXT, 4 * 1024 * 1024, 0);
    Btn(3, L"清除顯示", 20, 546, 120, ID_L_CLEAR, kGray); Btn(3, L"開啟記錄檔", 148, 546, 140, ID_L_OPENLOG, kPurple); Btn(3, L"開啟備份資料夾", 296, 546, 160, ID_L_OPENDEST, kBlue);
    Btn(3, L"檢查環境", 464, 546, 140, ID_L_ENV, kTeal); Btn(3, L"複製結果", 612, 546, 140, ID_L_COPY, kOrange);

    // 4 關於
    // 左側標誌與右下角 Bob.tw 標誌已烘焙進「關於」頁底圖（BuildPageBg），避免靜態控制項蓋出灰底
    g_bmpBgWm = BuildPageBg(false); g_bmpBgAbout = BuildPageBg(true);
    if (g_bmpBgWm) g_brBgWm = CreatePatternBrush(g_bmpBgWm);
    if (g_bmpBgAbout) g_brBgAbout = CreatePatternBrush(g_bmpBgAbout);
    g_aboutText.push_back(Mk(4, L"STATIC", L"config-md_backup（AI 工具設定檔備份與還原工具）", SS_LEFT, 190, 90, 680, 26, 0));
    g_aboutText.push_back(Mk(4, L"STATIC", (L"版本：" + wstring(APP_VER)).c_str(), SS_LEFT, 190, 122, 680, 26, 0));
    g_aboutText.push_back(Mk(4, L"STATIC", L"作者：嘸用", SS_LEFT, 190, 154, 680, 26, 0));
    g_aboutText.push_back(Mk(4, L"SysLink", L"GitHub：<a href=\"https://github.com/mybobtw\">https://github.com/mybobtw</a>", WS_TABSTOP | 0x0001 /*LWS_TRANSPARENT*/, 190, 186, 680, 26, ID_A_LINK1));
    g_aboutText.push_back(Mk(4, L"SysLink", L"授權：凡用於推廣 <a href=\"https://web.ija.one\">https://web.ija.one</a> 者，形式不限，", WS_TABSTOP | 0x0001 /*LWS_TRANSPARENT*/, 190, 218, 680, 26, ID_A_LINK2));
    g_aboutText.push_back(Mk(4, L"STATIC", L"所有檔案皆可自由使用、修改與散佈。", SS_LEFT, 190, 250, 680, 26, 0));
    g_aboutText.push_back(Mk(4, L"STATIC", L"安全提醒：備份內含 .env 的 API 金鑰與帳號資訊，請勿放在 OneDrive／雲端同步資料夾。", SS_LEFT, 40, 310, 830, 26, 0));

    for (const wchar_t* d : { L"週日", L"週一", L"週二", L"週三", L"週四", L"週五", L"週六" }) ComboAdd(ID_S_DAY, d);
    for (int i = 0; i < 24; i++) { wchar_t b[8]; swprintf_s(b, L"%02d", i); ComboAdd(ID_S_HH, b); }
    for (int i = 0; i < 60; i++) { wchar_t b[8]; swprintf_s(b, L"%02d", i); ComboAdd(ID_S_MM, b); }
    SetChecked(ID_R_ORIG, true);
    EnumChildWindows(g_wnd, [](HWND c, LPARAM) -> BOOL { SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE); return TRUE; }, 0);
    LoadCfgToUi(); DoDetect(false); RefreshBackups(); RunEnvCheck(); ShowPage(0);
    SetTxt(ID_S_STATE, L"工作狀態：（按「重新整理狀態」或切換到本頁時查詢）");
    g_saved = g_cfg; g_uiReady = true; UpdateDirty();
    if (GetFileAttributesW(g_xmlPath.c_str()) == INVALID_FILE_ATTRIBUTES) SetStatusText(L"尚未建立設定檔，請在備份頁按「儲存設定」");
}

static void DrawBtn(DRAWITEMSTRUCT* d) {
    COLORREF c = g_btnClr.count(static_cast<int>(d->CtlID)) ? g_btnClr[static_cast<int>(d->CtlID)] : kGray;
    if (d->itemState & ODS_SELECTED) c = RGB(GetRValue(c) / 2, GetGValue(c) / 2, GetBValue(c) / 2);
    if (d->itemState & ODS_DISABLED) c = RGB(170, 170, 170);
    HBRUSH b = CreateSolidBrush(c); FillRect(d->hDC, &d->rcItem, b); DeleteObject(b);
    wchar_t t[64]; GetWindowTextW(d->hwndItem, t, 64);
    HGDIOBJ of = SelectObject(d->hDC, g_font);
    SetBkMode(d->hDC, TRANSPARENT); SetTextColor(d->hDC, RGB(255, 255, 255));
    DrawTextW(d->hDC, t, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(d->hDC, of);
}

// 日誌：把佇列內容附加到日誌頁（超過 4MB 時砍掉前半）
static void DrainLog() {
    wstring chunk;
    { std::lock_guard<std::mutex> lk(g_logMx); for (auto& s : g_logQ) chunk += s; g_logQ.clear(); }
    if (chunk.empty() || !g_logEdit) return;
    int len = GetWindowTextLengthW(g_logEdit);
    if (len + static_cast<int>(chunk.size()) > 3 * 1024 * 1024) {
        SendMessageW(g_logEdit, EM_SETSEL, 0, 1024 * 1024); SendMessageW(g_logEdit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
    }
    SendMessageW(g_logEdit, EM_SETSEL, static_cast<WPARAM>(-1), static_cast<LPARAM>(-1));
    SendMessageW(g_logEdit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(chunk.c_str()));
}

static void UiTick() {
    DrainLog(); TrayUpdate();
    if (g_busy) {
        int d = g_progDone, t = g_progTotal;
        int pos = t > 0 ? static_cast<int>(static_cast<long long>(d) * 1000 / t) : 0;
        for (int id : { ID_B_PROG, ID_R_PROG }) { SendMessageW(H(id), PBM_SETRANGE32, 0, 1000); SendMessageW(H(id), PBM_SETPOS, static_cast<WPARAM>(pos), 0); }
        wchar_t b[64]; swprintf_s(b, L"處理中：%d / %d", d, t);
        SetTxt(ID_B_CUR, b);
    }
}

static void DoExit() {
    g_exiting = true; g_cancel = true;
    if (g_workerH) WaitForSingleObject(g_workerH, 5000);
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_brBgWm) DeleteObject(g_brBgWm);
    if (g_brBgAbout) DeleteObject(g_brBgAbout);
    if (g_bmpBgWm) DeleteObject(g_bmpBgWm);
    if (g_bmpBgAbout) DeleteObject(g_bmpBgAbout);
    Log(L"程式結束");
    ExitProcess(0);
}
static void RequestExit() {
    if (g_busy && MessageBoxW(g_wnd, L"目前有備份／還原進行中，確定要結束嗎？（會取消進行中的工作）", L"結束", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    if (IsDirty()) {   // 未儲存的備份設定：詢問一次
        if (!IsWindowVisible(g_wnd)) ShowMain();
        int r = MessageBoxW(g_wnd, L"備份設定尚未儲存。\r\n\r\n是：儲存後結束\r\n否：不儲存直接結束\r\n取消：返回", L"結束", MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r == IDCANCEL) return;
        if (r == IDYES && !DoSave()) return;
    }
    DoExit();
}

static void SetRestorePath(const wstring& p) { g_restorePath = p; SetTxt(ID_R_SEL, p.empty() ? wstring(L"（尚未選擇）") : p); }

static void OnCommand(int id, int /*ev*/) {
    switch (id) {
    case ID_B_RUN: StartBackup(); break;
    case ID_B_SAVE: DoSave(); break;
    case ID_B_CANCEL: case ID_R_CANCEL: if (g_busy) { g_cancel = true; SetStatusText(L"正在取消…"); } break;
    case ID_B_REDETECT: ReadUiToCfg(); DoDetect(true); SetStatusText(L"已重新偵測"); break;
    case ID_B_OPEN: case ID_L_OPENDEST: { wstring d = Txt(ID_B_DEST); cb::MkDirs(d); OpenPath(d); break; }
    case ID_B_BROWSE: { wstring p; if (PickFolder(g_wnd, p)) { SetTxt(ID_B_DEST, p); RefreshBackups(); } break; }
    case ID_B_PADD: {
        wstring p; if (!PickFolder(g_wnd, p)) break;
        p = cb::NormAbs(p);
        if (p.empty() || !IsAbs(p)) { SetStatusText(L"無效的資料夾"); break; }
        if (g_cfg.projects.size() >= 99) { SetStatusText(L"專案數量已達上限（99）"); break; }
        for (auto& q : g_cfg.projects) if (cb::CmpPath(q, p) == 0) { SetStatusText(L"此專案已在清單中"); return; }
        g_cfg.projects.push_back(p); SendMessageW(H(ID_B_PROJ), LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p.c_str()));
        ReadUiToCfg(); DoDetect(false); SetStatusText(L"已新增專案：" + p + L"（尚未儲存）"); break; }
    case ID_B_PDEL: {
        int s = static_cast<int>(SendMessageW(H(ID_B_PROJ), LB_GETCURSEL, 0, 0));
        if (s < 0 || s >= static_cast<int>(g_cfg.projects.size())) { SetStatusText(L"請先在清單選取要移除的專案"); break; }
        g_cfg.projects.erase(g_cfg.projects.begin() + s); SendMessageW(H(ID_B_PROJ), LB_DELETESTRING, static_cast<WPARAM>(s), 0);
        ReadUiToCfg(); DoDetect(false); SetStatusText(L"已移除（尚未儲存）"); break; }
    case ID_R_REFRESH: RefreshBackups(); SetStatusText(L"已重新整理備份清單"); break;
    case ID_R_PICKARC: { wstring p; if (PickArchive(g_wnd, p)) SetRestorePath(p); break; }
    case ID_R_PICKDIR: { wstring p; if (PickFolder(g_wnd, p)) SetRestorePath(p); break; }
    case ID_R_ALTBROWSE: { wstring p; if (PickFolder(g_wnd, p)) { SetTxt(ID_R_ALTDIR, p); SetChecked(ID_R_ALT, true); SetChecked(ID_R_ORIG, false); } break; }
    case ID_R_RUN: StartRestore(); break;
    case ID_S_DAILY: case ID_S_WEEKLY: EnableWindow(H(ID_S_DAY), Checked(ID_S_WEEKLY)); break;
    case ID_S_AUTO: AutoSet(Checked(ID_S_AUTO)); SetStatusText(Checked(ID_S_AUTO) ? L"已設定開機自動啟動" : L"已取消開機自動啟動"); break;
    case ID_S_OPENMMC: ShellExecuteW(g_wnd, L"open", L"taskschd.msc", nullptr, nullptr, SW_SHOWNORMAL); SetStatusText(L"已開啟工作排程器，請在「工作排程器程式庫」找 config-md_backup"); break;
    case ID_S_REFRESH: RefreshTask(); SetStatusText(L"已重新整理排程工作狀態"); break;
    case ID_S_CREATE: {
        cb::TaskSpec t; t.sched = UiSched(); t.exePath = g_exePath; t.workDir = g_exePath.substr(0, g_exePath.rfind(L'\\'));
        t.name = cb::kTaskName; t.userId = cb::CurrentUserId(); t.startDate = cb::TodayDate();
        HCURSOR oc = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        bool ok = cb::CreateTask(t, cb::kTaskName, [](const wstring& m) { Log(m); });
        SetCursor(oc);
        if (!ok) { SetStatusText(L"建立排程工作失敗，詳見日誌頁"); break; }
        Log(wstring(L"[排程] 已建立／更新排程工作 ") + cb::kTaskName + L"：" + cb::DescribeTrigger(t.sched));
        bool kept = SaveSchedToXml(t.sched);
        if (!kept) { g_cfg.sched = t.sched; Log(L"[排程] 尚無已儲存的設定檔，排程頁預填值未寫入（請先在備份頁按「儲存設定」）"); }
        RefreshTask();
        SetStatusText(L"排程工作已建立／更新：" + cb::DescribeTrigger(t.sched) + L"（以已儲存的備份設定執行）"); break; }
    case ID_S_DELETE: {
        HCURSOR oc = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        bool ok = cb::DeleteTask(cb::kTaskName, [](const wstring& m) { Log(m); });
        SetCursor(oc);
        if (ok) Log(wstring(L"[排程] 已移除排程工作 ") + cb::kTaskName);
        RefreshTask();
        SetStatusText(ok ? L"排程工作已移除" : L"移除排程工作失敗（工作可能不存在），詳見日誌頁"); break; }
    case ID_L_CLEAR: SetWindowTextW(g_logEdit, L""); break;
    case ID_L_OPENLOG: OpenPath(g_logPath); break;
    case ID_L_ENV: RunEnvCheck(); SetStatusText(EnvHasProblem(g_env) ? L"環境檢查：發現問題，請見上方表格標示 ✘／⚠ 的項目" : L"環境檢查：全部通過"); break;
    case ID_L_COPY: CopyEnvRows(); SetStatusText(L"已複製環境檢查結果（Tab 分隔）到剪貼簿"); break;
    case ID_TRAY_SHOW: ShowMain(); break;
    case ID_TRAY_RUN: StartBackup(); break;
    case ID_TRAY_EXIT: RequestExit(); break;
    default: break;
    }
    if (id >= ID_B_G0 && id <= ID_B_EXCL) UpdateDirty();   // 備份頁欄位變動 → 更新「設定尚未儲存」提示
}

static void OnClose() {   // 排程改由 Windows 工作排程器執行：關閉視窗即結束程式（最小化才縮到系統匣）
    if (g_exiting) return;
    RequestExit();
}

static void TrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_TRAY_SHOW, L"開啟主視窗");
    AppendMenuW(m, MF_STRING, ID_TRAY_RUN, L"立即備份");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_TRAY_EXIT, L"結束");
    POINT pt; GetCursorPos(&pt); SetForegroundWindow(g_wnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == g_msgTaskbar && g_msgTaskbar) { TrayAdd(); return 0; }
    switch (m) {
    case WM_CREATE:
        g_wnd = h; BuildUi(); TrayAdd();
        SetTimer(h, ID_TM_UI, 300, nullptr);
        return 0;
    case WM_TIMER:
        if (w == ID_TM_UI) UiTick();
        return 0;
    case WM_APP_DONE: OnJobDone(); return 0;
    case WM_APP_LOG: DrainLog(); return 0;
    case WM_APP_SHOW: ShowMain(); return 0;
    case WM_APP_TRAY:
        if (LOWORD(l) == WM_LBUTTONDBLCLK || LOWORD(l) == WM_LBUTTONUP) ShowMain();
        else if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) TrayMenu();
        return 0;
    case WM_SIZE:
        if (w == SIZE_MINIMIZED) ShowWindow(h, SW_HIDE);   // 最小化 → 縮到系統匣
        return 0;
    case WM_CLOSE: OnClose(); return 0;
    case WM_ENDSESSION: if (w) DoExit(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_ERASEBKGND: {
        HBITMAP bg = (g_tab && TabCtrl_GetCurSel(g_tab) == 4) ? g_bmpBgAbout : g_bmpBgWm;
        if (!bg) break;
        HDC mem = CreateCompatibleDC(reinterpret_cast<HDC>(w));
        HGDIOBJ old = SelectObject(mem, bg);
        BitBlt(reinterpret_cast<HDC>(w), 0, 0, 900, 620, mem, 0, 0, SRCCOPY);   // 子控制項已由 WS_CLIPCHILDREN 排除
        SelectObject(mem, old); DeleteDC(mem);
        return 1; }
    case WM_NOTIFY: {
        NMHDR* nh = reinterpret_cast<NMHDR*>(l);
        if ((nh->idFrom == ID_A_LINK1 || nh->idFrom == ID_A_LINK2) && (nh->code == NM_CLICK || nh->code == NM_RETURN)) {
            ShellExecuteW(h, L"open", reinterpret_cast<NMLINK*>(l)->item.szUrl, nullptr, nullptr, SW_SHOWNORMAL); return 0; }
        if (nh->idFrom == ID_B_LIST && nh->code == NM_CUSTOMDRAW) {   // 依群組著色；選取列維持系統選取色
            auto cd = reinterpret_cast<NMLVCUSTOMDRAW*>(l);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                size_t row = static_cast<size_t>(cd->nmcd.dwItemSpec);
                bool sel = (ListView_GetItemState(nh->hwndFrom, static_cast<int>(row), LVIS_SELECTED) & LVIS_SELECTED) != 0;
                if (!sel && row < g_rowGroup.size() && g_rowGroup[row] >= 0 && g_rowGroup[row] < cb::kGroupCount) {
                    cd->clrText = kGroupText[g_rowGroup[row]]; cd->clrTextBk = kGroupBack[g_rowGroup[row]];
                }
            }
            return CDRF_DODEFAULT; }
        if (nh->idFrom == ID_L_ENVLIST && nh->code == NM_CUSTOMDRAW) {   // 依狀態著色文字
            auto cd = reinterpret_cast<NMLVCUSTOMDRAW*>(l);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                size_t row = static_cast<size_t>(cd->nmcd.dwItemSpec);
                bool sel = (ListView_GetItemState(nh->hwndFrom, static_cast<int>(row), LVIS_SELECTED) & LVIS_SELECTED) != 0;
                if (!sel && row < g_env.size()) cd->clrText = kEnvClr[std::clamp(g_env[row].state, 0, 3)];
            }
            return CDRF_DODEFAULT; }
        if (nh->idFrom == ID_L_ENVLIST && nh->code == LVN_ITEMCHANGED && (reinterpret_cast<NMLISTVIEW*>(l)->uNewState & LVIS_SELECTED)) {
            int i = LvSel(ID_L_ENVLIST);
            if (i >= 0 && i < static_cast<int>(g_env.size())) {
                const EnvItem& e = g_env[static_cast<size_t>(i)];
                SetStatusText(e.name + L"：" + (e.fix.empty() ? wstring(L"（無需修正）") : L"修正指令：" + e.fix));
            }
            return 0; }
        if (nh->idFrom == ID_TAB && nh->code == TCN_SELCHANGE) {
            int pg = TabCtrl_GetCurSel(g_tab); ShowPage(pg);
            InvalidateRect(g_wnd, nullptr, TRUE);   // 關於頁與其他頁底圖不同，整頁重畫
            if (pg == 1) RefreshBackups();
            if (pg == 2 && !g_taskQueried) { g_taskQueried = true; RefreshTask(); }
            return 0; }
        if (nh->idFrom == ID_R_LIST && nh->code == LVN_ITEMCHANGED && (reinterpret_cast<NMLISTVIEW*>(l)->uChanged & LVIF_STATE) && (reinterpret_cast<NMLISTVIEW*>(l)->uNewState & LVIS_SELECTED)) {
            int i = LvSel(ID_R_LIST);
            if (i >= 0 && i < static_cast<int>(g_baks.size())) SetRestorePath(g_baks[static_cast<size_t>(i)].path);
        }
        return 0; }
    case WM_DRAWITEM: {
        auto d = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (d->CtlType == ODT_TAB) {
            wchar_t t[32]; TCITEMW ti{}; ti.mask = TCIF_TEXT; ti.pszText = t; ti.cchTextMax = 32; TabCtrl_GetItem(g_tab, d->itemID, &ti);
            COLORREF c = g_tabClr[d->itemID % 5]; bool sel = (d->itemState & ODS_SELECTED) != 0;
            if (!sel) c = RGB((GetRValue(c) + 255 * 2) / 3, (GetGValue(c) + 255 * 2) / 3, (GetBValue(c) + 255 * 2) / 3);
            HBRUSH b = CreateSolidBrush(c); FillRect(d->hDC, &d->rcItem, b); DeleteObject(b);
            HGDIOBJ of = SelectObject(d->hDC, g_font);
            SetBkMode(d->hDC, TRANSPARENT); SetTextColor(d->hDC, sel ? RGB(255, 255, 255) : RGB(30, 30, 30));
            DrawTextW(d->hDC, t, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(d->hDC, of);
            return TRUE;
        }
        if (d->CtlType == ODT_BUTTON) { DrawBtn(d); return TRUE; }
        break; }
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(w); HWND c = reinterpret_cast<HWND>(l);
        if (c == g_logEdit) { SetTextColor(dc, RGB(0, 0, 0)); SetBkColor(dc, RGB(255, 255, 255)); return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH)); }
        SetBkMode(dc, TRANSPARENT);
        bool ab = false; for (HWND x : g_aboutText) if (x == c) ab = true;
        int cid = GetDlgCtrlID(c);
        COLORREF clr = c == g_status ? RGB(180, 60, 0) : ab ? RGB(0, 0, 0) : (cid == ID_B_CUR || cid == ID_R_SEL) ? RGB(16, 110, 50) : cid == ID_B_DIRTY ? RGB(196, 43, 28) : (cid == ID_S_STATE || cid == ID_S_TRIG || cid == ID_S_NEXT || cid == ID_S_LAST) ? RGB(160, 70, 10) : RGB(20, 60, 140);
        SetTextColor(dc, clr);
        HBRUSH br = (TabCtrl_GetCurSel(g_tab) == 4) ? g_brBgAbout : g_brBgWm;   // 圖樣筆刷對齊父視窗座標＝與底圖無縫相接（透明效果）
        if (!br) return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        RECT cr; GetWindowRect(c, &cr); MapWindowPoints(nullptr, h, reinterpret_cast<POINT*>(&cr), 1);
        SetBrushOrgEx(dc, -cr.left, -cr.top, nullptr);
        return reinterpret_cast<LRESULT>(br); }
    case WM_COMMAND: OnCommand(LOWORD(w), HIWORD(w)); return 0;
    default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

// ================= 自我測試（--smoke：無視窗、假環境、不碰真實設定與登錄） =================
static void ConsoleOut(const wstring& s) {
    AttachConsole(ATTACH_PARENT_PROCESS);
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!o || o == INVALID_HANDLE_VALUE) o = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!o || o == INVALID_HANDLE_VALUE) return;
    std::string u = ToUtf8(s); DWORD w;
    WriteFile(o, u.data(), static_cast<DWORD>(u.size()), &w, nullptr);
}
static bool SmokePut(const wstring& p, const std::string& c) {
    size_t cut = p.find_last_of(L'\\'); if (cut != wstring::npos) cb::MkDirs(p.substr(0, cut));
    DWORD e; return cb::WriteFileAtomic(p, c.data(), c.size(), e);
}
static std::string SmokeGet(const wstring& p) {
    vector<uint8_t> d; FILETIME m; DWORD e;
    if (!cb::ReadStable(p, d, m, e)) return "<<missing>>";
    return std::string(d.begin(), d.end());
}
// 無視窗備份（--backup）：載入已儲存的設定 → 備份 → 清理；不建立視窗／系統匣、不顯示任何訊息框
static int HeadlessMain() {
    Log(L"[排程] --backup 啟動，版本 " APP_VER);
    try {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) Log(L"CoInitializeEx 失敗");
        cb::LoadResult lr = LoadCfg();
        if (lr == cb::LoadResult::Bad) { Log(L"[排程] 失敗：設定檔格式錯誤，不執行備份（結束碼 2）；請在備份頁重新儲存設定"); return cb::kExitFatal; }
        if (lr == cb::LoadResult::Missing) Log(L"[排程] 尚無已儲存的設定檔，使用預設設定（請先在備份頁按「儲存設定」）");
        return cb::RunHeadlessBackup(cb::RealEnv(), g_cfg, cb::kJobMutexName, [](const wstring& m) { Log(m); });
    } catch (...) { Log(L"[排程] 失敗：發生例外（結束碼 2）"); return cb::kExitFatal; }
}

static int SmokeMain() {
    wchar_t t[MAX_PATH]; GetTempPathW(MAX_PATH, t);
    wstring root = cb::NormAbs(wstring(t) + L"config-md_backup_smoke\\work");
    cb::RmTree(root); cb::MkDirs(root);
    cb::Env env;
    env.home = root + L"\\home"; env.programFiles = root + L"\\pf"; env.programData = root + L"\\pd"; env.systemRoot = root + L"\\sys";
    env.appData = root + L"\\appdata"; env.localAppData = root + L"\\local";
    for (const wstring* d : { &env.home, &env.programFiles, &env.programData, &env.systemRoot, &env.appData, &env.localAppData }) cb::MkDirs(*d);
    wstring proj = root + L"\\proj"; cb::MkDirs(proj);
    SmokePut(env.home + L"\\.claude\\settings.json", "{\"smoke\":1}");
    SmokePut(env.home + L"\\.claude\\skills\\a\\SKILL.md", "skill");
    SmokePut(env.home + L"\\.gemini\\.env", "K=V");
    SmokePut(env.appData + L"\\Code\\User\\settings.json", "{}");
    SmokePut(proj + L"\\CLAUDE.md", "proj");
    bool ok = true;
    auto chk = [&](bool c, const wchar_t* what) { if (!c) { ok = false; Log(wstring(L"smoke 失敗：") + what); } };
    // DetectInstalled 不崩潰（假環境；PATH 以真實 SearchPath，不讀登錄）
    cb::DetectHooks hk; hk.useRegistry = false;
    chk(cb::DetectInstalled(env, hk).size() == cb::kGroupCount, L"DetectInstalled");
    cb::Options opt; opt.projects = { proj }; opt.excludeDirs = { L"node_modules" };
    opt.onLog = [](const wstring& s) { Log(s); };
    cb::SevenZipInfo sz = cb::DetectSevenZip(cb::RealEnv());   // 7z 備份只在找得到 7z.exe 時測試
    if (sz.found) opt.sevenZipPath = sz.path;
    else { Log(L"smoke: 7z skipped"); ConsoleOut(L"smoke: 7z skipped\r\n"); }
    for (int z = 0; z < (sz.found ? 2 : 1); z++) {
        cb::Report r = cb::Backup(env, opt, root + L"\\dest", z == 1);
        chk(!r.fatal && r.ok == 5 && r.failed == 0, z ? L"backup 7z" : L"backup folder");
        if (z == 1) chk(r.outPath.size() > 3 && r.outPath.substr(r.outPath.size() - 3) == L".7z", L"7z extension");
        // 還原到指定資料夾並逐位元組比對
        wstring alt = root + (z ? L"\\alt_7z" : L"\\alt_dir");
        cb::RestorePlan pl = cb::PlanRestore(r.outPath, env, alt);
        chk(pl.valid && pl.rejected.empty() && pl.items.size() == static_cast<size_t>(r.ok), L"plan alt");
        cb::Report rr = cb::ExecuteRestore(pl, opt);
        chk(rr.failed == 0 && SmokeGet(alt + L"\\home\\.claude\\settings.json") == "{\"smoke\":1}" && SmokeGet(alt + L"\\home\\.gemini\\.env") == "K=V" &&
            SmokeGet(alt + L"\\appdata\\Code\\User\\settings.json") == "{}", L"restore alt");
        // 還原到原始位置（假環境）：既有檔案改名為 .bak_時間，不覆蓋
        SmokePut(env.home + L"\\.claude\\settings.json", "CHANGED");
        cb::RestorePlan p2 = cb::PlanRestore(r.outPath, env, L"");
        chk(p2.valid && p2.overwrite >= 1, L"plan in place");
        cb::Report r2 = cb::ExecuteRestore(p2, opt);
        chk(r2.failed == 0 && r2.renamed >= 1 && SmokeGet(env.home + L"\\.claude\\settings.json") == "{\"smoke\":1}", L"restore in place");
        WIN32_FIND_DATAW fd; bool bakOk = false;
        HANDLE fh = FindFirstFileW((env.home + L"\\.claude\\settings.json.bak_*").c_str(), &fd);
        if (fh != INVALID_HANDLE_VALUE) { bakOk = SmokeGet(env.home + L"\\.claude\\" + fd.cFileName) == "CHANGED"; FindClose(fh); }
        chk(bakOk, L"renamed original kept");
        if (z == 1) chk(!cb::ListBackups(root + L"\\dest").empty(), L"list backups");
    }
    {   // 設定檔存取往返（暫存資料夾，不碰真實設定）
        cb::Settings a; a.dest = root + L"\\d&e<中文>\"'"; a.keep = 7; a.sevenZip = false; a.haveGroups = true; a.groups[2] = false;
        a.projects = { L"C:\\p&1", L"D:\\專案 \"x\"" }; a.sched.mode = 1; a.sched.weekday = 3; a.sched.hh = 22; a.sched.mm = 5;
        wstring xp = root + L"\\settings_smoke.xml"; DWORD e = 0;
        cb::Settings b; b.dest = L"x";
        bool sv = cb::SaveSettings(xp, a, e);
        chk(sv && cb::LoadSettings(xp, L"", b, nullptr) == cb::LoadResult::Ok, L"settings roundtrip load");
        WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW((root + L"\\*.ini*").c_str(), &fd);
        chk(fh == INVALID_HANDLE_VALUE, L"settings save must not create .ini");
        if (fh != INVALID_HANDLE_VALUE) FindClose(fh);
        chk(b.dest == a.dest && b.keep == 7 && !b.sevenZip && !b.groups[2] && b.groups[0] && b.projects == a.projects &&
            b.sched.mode == 1 && b.sched.weekday == 3 && b.sched.hh == 22 && b.sched.mm == 5 && b.exclude == a.exclude, L"settings roundtrip values");
    }
    {   // 無視窗備份（--backup 本體）：假環境、資料夾格式、獨立的 Mutex 名稱，不碰真實設定與排程
        cb::Settings hs; hs.dest = root + L"\\hdest"; hs.sevenZip = false; hs.keep = 0; hs.haveGroups = true; hs.projects = { proj };
        wstring mx = L"Local\\config-md_backup_x64_smoke_" + std::to_wstring(GetCurrentProcessId());
        chk(cb::RunHeadlessBackup(env, hs, mx.c_str(), [](const wstring& s) { Log(s); }) == cb::kExitOk, L"headless backup exit 0");
        chk(cb::ListBackups(hs.dest).size() == 1, L"headless backup output");
        cb::TaskSpec ts; ts.exePath = L"C:\\x\\a.exe"; ts.workDir = L"C:\\x"; ts.startDate = L"2026-01-02";
        chk(cb::BuildTaskXml(ts).find(L"<Arguments>--backup</Arguments>") != wstring::npos, L"task xml");
    }
    cb::RmTree(root);
    Log(ok ? L"smoke ok" : L"smoke FAILED");
    ConsoleOut(ok ? L"smoke ok\r\n" : L"smoke FAILED\r\n");
    return ok ? 0 : 1;
}

int WINAPI wWinMain(_In_ HINSTANCE hi, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    g_uiTid = GetCurrentThreadId();
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; i++) { if (!wcscmp(argv[i], L"--tray")) g_trayStart = true; else if (!wcscmp(argv[i], L"--smoke")) g_smoke = true; else if (!wcscmp(argv[i], L"--backup")) g_backupMode = true; }
    if (argv) LocalFree(argv);
    InitDataDir();
    SetUnhandledExceptionFilter(UnhandledFilter); std::set_terminate(TerminateHandler);
    if (g_smoke) { if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) Log(L"CoInitializeEx 失敗"); return SmokeMain(); }

    if (g_backupMode) return HeadlessMain();

    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Local\\config-md_backup_x64_single");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {   // 已有實例：喚醒它後結束
        HWND o = FindWindowW(L"config-md_backup_x64_main", nullptr); if (o) PostMessageW(o, WM_APP_SHOW, 0, 0);
        return 0;
    }
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) Log(L"CoInitializeEx 失敗");
    INITCOMMONCONTROLSEX ic{ sizeof ic, ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_LINK_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);

    Log(L"程式啟動，版本 " APP_VER);
    LoadCfg();
    g_font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft JhengHei UI");
    g_msgTaskbar = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"config-md_backup_x64_main";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE); wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);
    RECT rc{ 0, 0, 900, 620 }; DWORD st = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    AdjustWindowRect(&rc, st, FALSE);
    int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN), ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"config-md_backup　AI 工具設定檔備份與還原", st, (sx - ww) / 2, (sy - wh) / 2, ww, wh, nullptr, nullptr, hi, nullptr);
    if (!w) return 1;
    if (!g_trayStart) ShowWindow(w, SW_SHOW);
    UpdateWindow(w);
    Log(L"[偵測] 啟動偵測結果已列於「備份」頁");
    for (int g = 0; g < cb::kGroupCount; g++)
        Log(L"[偵測] " + wstring(cb::GroupName(g)) + L"：" + (g_inst[static_cast<size_t>(g)].installed ? L"已安裝（" + g_inst[static_cast<size_t>(g)].evidence + L"）" : wstring(L"未偵測到")));
    const auto& items = g_env;   // BuildUi 已檢查一次，結果顯示在「日誌」頁表格（不跳視窗）
    int nBad = 0;
    for (auto& e : items) { Log(wstring(L"環境檢查：") + EnvMark(e.state) + e.name + L"：" + e.detail + (e.state >= kEnvWarn && !e.fix.empty() ? L" ｜ 修正：" + e.fix : wstring())); if (e.state >= kEnvWarn) nBad++; }
    if (nBad > 0) {
        for (auto& e : items) if (e.state >= kEnvWarn) { Balloon(L"環境檢查發現問題", e.detail + L"（請至「日誌」頁查看修正指令）"); break; }
        SetStatusText(L"環境檢查：" + std::to_wstring(nBad) + L" 個問題，請至日誌頁查看");
    }
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == 'C' && (GetKeyState(VK_CONTROL) & 0x8000) && msg.hwnd == g_envList) { CopyEnvRows(); SetStatusText(L"已複製環境檢查結果（Tab 分隔）到剪貼簿"); continue; }
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    DoExit();
    return 0;
}
