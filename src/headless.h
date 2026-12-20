// 無視窗備份（--backup，供 Windows 工作排程器呼叫）與備份工作互斥鎖；無 UI，可獨立測試
#pragma once
#include "engine.h"
#include "settings.h"

namespace cb {

extern const wchar_t* const kJobMutexName;     // Local\config-md_backup_x64_job

// 具名 Mutex 鎖：同一時間只允許一個備份工作（GUI 或 --backup）。必須在取得與釋放的同一執行緒使用
class JobLock {
public:
    explicit JobLock(const wchar_t* name);
    ~JobLock();
    JobLock(const JobLock&) = delete; JobLock& operator=(const JobLock&) = delete;
    bool acquired() const { return acquired_; }
private:
    HANDLE h_ = nullptr; bool acquired_ = false;
};

// 結束碼
const int kExitOk = 0, kExitFailed = 1, kExitFatal = 2, kExitBusy = 3;

// 以「已儲存」的設定執行一次備份並清理舊備份：不顯示任何視窗。
// 0 = ok>0 且 failed==0；1 = 有失敗；2 = 致命錯誤（目的地無效、7z.exe 缺少、沒有任何可備份的檔案…）；3 = 已有其他備份工作執行中
int RunHeadlessBackup(const Env& env, const Settings& s, const wchar_t* mutexName, const std::function<void(const wstring&)>& log,
                      const SevenZipHooks& hooks = SevenZipHooks());

}   // namespace cb
