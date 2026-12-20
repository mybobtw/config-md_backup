// 自製 store-only ZIP 讀寫（不依賴 tar / Shell COM / 外部函式庫）
#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace cb {

using std::vector;
using std::wstring;

// 自訂錯誤碼（Win32 自訂區：bit29 設定）
constexpr DWORD kErrUnstable = 0x20000001;   // 來源檔案在讀取期間持續變動
constexpr DWORD kErrTooBig   = 0x20000002;   // 單檔超過 256MB 上限
constexpr DWORD kErrCrc      = 0x20000003;   // CRC 不符
constexpr DWORD kErrZipLimit = 0x20000004;   // 超過 ZIP 限制（65535 筆 / 4GB-1）
constexpr DWORD kErrBadZip   = 0x20000005;   // ZIP 格式損毀或不支援
constexpr DWORD kErrReparse  = 0x20000006;   // 還原目標路徑含連結/交接點

constexpr uint64_t kMaxFileSize = 256ull * 1024 * 1024;

// CRC-32（多項式 0xEDB88320）；seed 供分段累加（首段傳 0）
uint32_t Crc32(const uint8_t* d, size_t n, uint32_t seed = 0);

class ZipWriter {
public:
    ~ZipWriter() { Abort(); }
    // 以 CREATE_NEW 建立；已存在則失敗
    bool Open(const wstring& path, DWORD& err);
    // name 可含反斜線（寫入時轉為 '/'）；不驗證名稱內容
    bool Add(const wstring& name, const uint8_t* data, size_t n, const FILETIME& mtimeUtc, DWORD& err);
    bool Close(DWORD& err);          // 寫入中央目錄並關閉
    void Abort();                    // 關閉並刪除未完成的檔案
    size_t Count() const { return recs_.size(); }
private:
    struct Rec { std::string name; uint32_t crc; uint32_t size; uint32_t off; uint16_t dtime, ddate; };
    bool Put(const void* p, size_t n, DWORD& err);
    HANDLE h_ = INVALID_HANDLE_VALUE;
    wstring path_;
    uint64_t off_ = 0;
    uint64_t cdBytes_ = 0;
    vector<Rec> recs_;
};

class ZipReader {
public:
    struct Entry { wstring name; uint32_t crc = 0; uint32_t size = 0; uint32_t off = 0; bool isDir = false; };
    ~ZipReader() { Close(); }
    bool Open(const wstring& path, DWORD& err);
    void Close();
    const vector<Entry>& Entries() const { return ents_; }
    int Find(const wstring& name) const;                       // 不分大小寫；'/' 與 '\' 視為相同；找不到 -1
    bool Read(size_t idx, vector<uint8_t>& out, DWORD& err);   // 含 CRC 檢查（kErrCrc）
private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    uint64_t fileSize_ = 0;
    uint64_t cdOff_ = 0;
    vector<Entry> ents_;
};

}   // namespace cb
