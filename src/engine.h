// 備份引擎（無 UI）：來源建構、備份、還原、排程數學、安裝偵測
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include "zip.h"

namespace cb {

// 群組（Options::groups 的索引）
enum Group { kClaude = 0, kAntigravity = 1, kGeminiCli = 2, kVSCode = 3, kProject = 4, kGroupCount = 5 };
const wchar_t* GroupName(int g);

enum class RootKind { Home, ProgramFiles, ProgramData, AppData, Abs };

struct Env {
    wstring home;            // %USERPROFILE%
    wstring programFiles;    // C:\Program Files
    wstring programData;     // C:\ProgramData
    wstring systemRoot;      // C:\Windows
    wstring appData;         // FOLDERID_RoamingAppData
    wstring localAppData;    // FOLDERID_LocalAppData
};
Env RealEnv();

struct Root { wstring prefix; RootKind kind = RootKind::Abs; wstring abs; };
struct Source { int group = 0; wstring label; wstring abs; wstring arcRel; wstring prefix; };
struct SourceSet { vector<Source> sources; vector<Root> roots; };

struct Options {
    bool groups[kGroupCount] = {true, true, true, true, true};
    vector<wstring> projects;
    vector<wstring> excludeDirs;
    std::atomic<bool>* cancel = nullptr;
    wstring sevenZipPath;                                // 7z.exe 完整路徑；空值 = 自動偵測（DetectSevenZip）
    std::function<void(const wstring&)> onLog;
    std::function<void(int done, int total)> onProgress;
};

struct Report {
    int ok = 0, skipped = 0, failed = 0, renamed = 0;
    uint64_t bytes = 0;
    wstring outPath;
    bool cancelled = false, fatal = false;
    wstring message;
};

// ---- 公用函式 ----
wstring LongPath(const wstring& p);
wstring NormAbs(const wstring& p);                       // 失敗回傳空字串；去除結尾反斜線（磁碟根目錄除外）
bool IsUnder(const wstring& path, const wstring& base);  // path 嚴格位於 base 之下（不分大小寫、以路徑邊界判斷）
bool IsSafeRelPath(const wstring& rel);
bool MkDirs(const wstring& path);
void RmTree(const wstring& path);
wstring ErrText(DWORD code);
wstring SanitizeName(const wstring& s);
vector<wstring> SplitList(const wstring& s, wchar_t sep = L';');
wstring NowStamp();                                      // 本機時間 YYYYMMDD_HHMMSS
std::string WToUtf8(const wstring& w);
wstring Utf8ToW(const std::string& s);
bool ReadStable(const wstring& path, vector<uint8_t>& out, FILETIME& mtime, DWORD& err);
bool WriteFileAtomic(const wstring& path, const void* data, size_t n, DWORD& err);
int CmpPath(const wstring& a, const wstring& b);

// ---- 來源與偵測 ----
SourceSet BuildSources(const Env& env, const Options& opt);
struct SourceStatus { Source src; bool exists = false; bool isDir = false; };
vector<SourceStatus> DetectSources(const Env& env, const Options& opt);   // 忽略 opt.groups，列出全部群組

struct DetectHooks {
    std::function<bool(const wstring& exeName)> onPath;   // 空值 = 以 SearchPathW 搜尋 PATH
    bool useRegistry = true;                              // 是否讀取 Uninstall 登錄（唯讀）
};
struct Installed { int group = 0; bool installed = false; wstring evidence; vector<wstring> checked; };   // checked：已檢查的位置（路徑／PATH 名稱／登錄）
vector<Installed> DetectInstalled(const Env& env, const DetectHooks& hooks = DetectHooks());

// ---- 7-Zip（外部相依：7z.exe） ----
struct SevenZipHooks {
    bool useRegistry = true;                                                   // 是否讀取 HKLM/HKCU Software\7-Zip
    std::function<bool(const wchar_t* hive, const wchar_t* value, wstring& out)> regRead;   // hive: L"HKLM"/L"HKCU"；空值 = 真實登錄
    std::function<bool(const wstring& path)> fileExists;                      // 空值 = 真實檔案系統
    std::function<wstring(const wstring& exeName)> searchPath;                // 回傳完整路徑或空字串；空值 = SearchPathW
};
struct SevenZipInfo { bool found = false; wstring path; vector<wstring> checked; };
SevenZipInfo DetectSevenZip(const Env& env, const SevenZipHooks& hooks = SevenZipHooks());

// ---- 備份 ----
// sevenZip = true：輸出 .7z（呼叫 7z.exe）；false：資料夾
Report Backup(const Env& env, const Options& opt, const wstring& destDir, bool sevenZip);

struct FileRec { wstring arcRel; uint64_t size = 0; uint64_t mtime = 0; uint32_t crc = 0; };
struct Manifest {
    wstring created, computer, app;
    vector<Root> roots;
    vector<FileRec> files;
};
bool ParseManifest(const std::string& utf8, Manifest& out, wstring& err);
std::string BuildManifest(const Manifest& m);

// ---- 還原 ----
struct RestoreItem {
    wstring arcRel, rest, base, target;
    uint64_t size = 0, mtime = 0;
    uint32_t crc = 0;
    bool exists = false, needAdmin = false;
};
struct RestorePlan {
    bool valid = false;
    wstring error, path;
    bool isZip = false;          // 舊版 .zip 備份
    bool is7z = false;           // .7z 備份（PlanRestore 已解壓到 stageDir）
    wstring srcDir;              // 資料夾格式：備份資料夾；7z：解壓縮暫存資料夾
    wstring stageDir;            // 7z 解壓縮暫存資料夾（ExecuteRestore 結束或 DiscardPlan 時刪除）
    Manifest man;
    vector<RestoreItem> items;
    vector<wstring> rejected;
    int overwrite = 0;
    vector<std::pair<wstring, int>> baseCounts;
    bool needAdmin = false;
};
RestorePlan PlanRestore(const wstring& path, const Env& env, const wstring& altDir);
// 已存在的目標檔會先更名為 <名稱>.bak_YYYYMMDD_HHMMSS（同資料夾，重名加 _1、_2…）再寫入；不再建立快照
Report ExecuteRestore(const RestorePlan& plan, const Options& opt);
void DiscardPlan(RestorePlan& plan);                     // 不執行還原時，刪除 7z 解壓縮暫存資料夾

int PruneOld(const wstring& destDir, int keep);
enum class BackupKind { Folder, SevenZip, Zip };
struct BackupInfo { wstring path, name; BackupKind kind = BackupKind::Folder; wstring time; uint64_t size = 0; };
vector<BackupInfo> ListBackups(const wstring& destDir);

// ---- 排程數學（皆為「本機時間」的 FILETIME 數值，100ns 單位）----
struct Sched { int mode = 0; int weekday = 0; int hh = 2; int mm = 0; };   // mode 0 每日 / 1 每週；weekday 0 = 週日
uint64_t LocalNow();
uint64_t LatestSlot(const Sched& s, uint64_t now);       // <= now 的最近一個時段
uint64_t NextSlot(const Sched& s, uint64_t now);         // > now 的第一個時段
bool SchedDue(const Sched& s, uint64_t now, uint64_t lastRun);
wstring FmtLocal(uint64_t t);                            // YYYY-MM-DD HH:MM

}   // namespace cb
