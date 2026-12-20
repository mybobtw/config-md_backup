// Windows 工作排程器（schtasks.exe）封裝：產生工作 XML、建立／移除／查詢；無 UI，可獨立測試
#pragma once
#include "engine.h"
#include "settings.h"

namespace cb {

extern const wchar_t* const kTaskName;        // 排程工作名稱：config-md_backup

struct ProcResult { bool started = false; bool timedOut = false; DWORD exitCode = 0; wstring out, err; DWORD startErr = 0; };
// 以 CreateProcessW 執行（不經 cmd.exe、CREATE_NO_WINDOW、擷取 stdout／stderr、逾時終止）。args 不含 exe 本身；
// exe 路徑與 args 中不得含雙引號（回傳 started=false）。輸出以 OEM 碼頁轉成 UTF-16。
ProcResult RunProcess(const wstring& exe, const wstring& args, DWORD timeoutMs = 30000);

wstring XmlEscape(const wstring& s);          // & < > " ' 逸出
wstring SchtasksPath();                       // %SystemRoot%\System32\schtasks.exe（以 GetSystemDirectoryW 取得）
wstring CurrentUserId();                      // DOMAIN\user；失敗回傳空字串

struct TaskSpec {
    Sched sched;                              // mode／weekday／hh／mm
    wstring exePath, workDir, userId;
    wstring name = kTaskName;                 // 工作名稱（建在根目錄 \<name>）
    wstring startDate;                        // YYYY-MM-DD（本機今天）
};
// 工作定義 XML（Task Scheduler 1.2；UTF-16 文字、不含 BOM；宣告 encoding="UTF-16"）
wstring BuildTaskXml(const TaskSpec& t);
bool WriteTaskXmlFile(const wstring& path, const wstring& xml, DWORD& err);   // UTF-16 LE + BOM
wstring TodayDate();                          // 本機 YYYY-MM-DD

struct TaskStatus {
    bool queried = false;                     // schtasks 是否成功執行
    bool exists = false;
    bool haveTrigger = false; Sched trigger;
    wstring nextRun, lastRunTime, lastResult, raw, error;
};
bool ParseTaskXml(const wstring& xml, TaskStatus& st);       // 解析 StartBoundary／ScheduleByWeek 的星期
void ParseTaskList(const wstring& text, TaskStatus& st);     // 解析 /FO LIST /V（中英文標籤；失敗時填 raw）
wstring DescribeLastResult(const wstring& v);                // 0 → 成功；267011 → 尚未執行過；其餘顯示代碼
wstring DescribeTrigger(const Sched& s);                     // 例：每週 週一 02:00

int TaskExists(const wstring& name = kTaskName);              // 1 存在、0 不存在、-1 無法查詢
TaskStatus QueryTask(const wstring& name = kTaskName);
bool CreateTask(const TaskSpec& t, const wstring& name, const std::function<void(const wstring&)>& log);
bool DeleteTask(const wstring& name, const std::function<void(const wstring&)>& log);

}   // namespace cb
