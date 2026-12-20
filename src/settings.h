// 設定檔（XML，XmlLite）：載入／儲存／舊版 ini 遷移；無 UI，可獨立測試
#pragma once
#include "engine.h"

namespace cb {

// 排程頁預填值（僅供介面顯示；實際排程由 Windows 工作排程器執行）。mode 0 每日 / 1 每週；weekday 0 = 週日
struct Sched { int mode = 0; int weekday = 0; int hh = 2; int mm = 0; };

struct Settings {
    bool groups[kGroupCount] = { true, true, true, true, true };
    bool haveGroups = false;                  // 設定檔內是否已有使用者的群組選擇（第一次執行為 false）
    vector<wstring> projects;                 // 最多 kMaxProjects 筆
    wstring dest;                             // 空值由呼叫端先填入預設值
    wstring exclude = L"node_modules;.git;__pycache__;.venv;worktrees";   // 以 ; 分隔
    bool sevenZip = true;                     // true = 7z、false = 資料夾
    int keep = 0;                             // 0..9999
    Sched sched;                              // 舊版 enabled／last 屬性讀入時忽略
};

const int kMaxProjects = 99;
const size_t kMaxSettingsBytes = 1024 * 1024;   // 設定檔大小上限 1 MB

enum class LoadResult { Ok, Missing, Migrated, Bad };

std::string BuildSettingsXml(const Settings& s);                      // UTF-8（含 XML 宣告）；失敗回傳空字串
bool ParseSettingsXml(const std::string& xml, Settings& s);           // 失敗時 s 不變；禁止 DTD、拒絕過大內容、忽略未知元素
bool ParseSettingsIni(const std::string& utf8, Settings& s);          // 舊版 ini（key=value）
bool SaveSettings(const wstring& xmlPath, const Settings& s, DWORD& err);   // 原子寫入（.tmp → MoveFileEx）
// s 須先填入預設值。xml 存在 → 載入（格式錯誤：保留 .xml.bad、回傳 Bad、s 維持預設）；
// 否則 ini 存在 → 匯入並寫出 xml、ini 更名為 .ini.migrated；否則 Missing。
LoadResult LoadSettings(const wstring& xmlPath, const wstring& iniPath, Settings& s, const std::function<void(const wstring&)>& log);

}   // namespace cb
