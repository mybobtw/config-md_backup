// 備份引擎實作
// 說明：本程式以 /MT 靜態連結 CRT；7z 備份呼叫外部 7-Zip 的 7z.exe（唯一的外部相依），舊版 .zip 備份以自製 ZipReader 讀取。
#pragma warning(disable: 6553)   // SDK 的 RegOpenKeyExW 註解在 /analyze 下的誤報
#include "engine.h"
#include <shlobj.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <set>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace cb {

// ================= 公用工具 =================
const wchar_t* GroupName(int g) {
    switch (g) {
    case kClaude: return L"Claude";
    case kAntigravity: return L"Antigravity";
    case kGeminiCli: return L"Gemini CLI";
    case kVSCode: return L"VS Code";
    default: return L"專案根目錄";
    }
}

wstring LongPath(const wstring& p) {
    if (p.rfind(L"\\\\?\\", 0) == 0) return p;
    if (p.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    if (p.size() >= 2 && p[1] == L':') return L"\\\\?\\" + p;
    return p;
}

int CmpPath(const wstring& a, const wstring& b) {
    int r = CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE);
    return r == CSTR_LESS_THAN ? -1 : (r == CSTR_GREATER_THAN ? 1 : 0);
}

static wstring Lower(wstring s) { for (auto& c : s) c = static_cast<wchar_t>(towlower(c)); return s; }

wstring NormAbs(const wstring& p) {
    if (p.empty()) return wstring();
    DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (n == 0) return wstring();
    wstring buf(n + 1, L'\0');
    DWORD m = GetFullPathNameW(p.c_str(), static_cast<DWORD>(buf.size()), &buf[0], nullptr);
    if (m == 0 || m >= buf.size()) return wstring();
    buf.resize(m);
    while (buf.size() > 3 && buf.back() == L'\\') buf.pop_back();
    return buf;
}

bool IsUnder(const wstring& path, const wstring& base) {
    wstring b = base;
    while (b.size() > 1 && b.back() == L'\\') b.pop_back();
    if (b.empty() || path.size() <= b.size()) return false;
    if (CmpPath(path.substr(0, b.size()), b) != 0) return false;
    if (b.back() == L'\\') return true;           // 磁碟根目錄 "C:\"
    return path[b.size()] == L'\\';
}

static bool ReservedName(const wstring& n) {
    wstring b = n.substr(0, n.find(L'.'));
    while (!b.empty() && b.back() == L' ') b.pop_back();
    for (auto& c : b) c = static_cast<wchar_t>(towupper(c));
    if (b == L"CON" || b == L"PRN" || b == L"AUX" || b == L"NUL") return true;
    if (b.size() == 4 && (b.compare(0, 3, L"COM") == 0 || b.compare(0, 3, L"LPT") == 0) && b[3] >= L'1' && b[3] <= L'9') return true;
    return false;
}

bool IsSafeRelPath(const wstring& rel) {
    if (rel.empty() || rel[0] == L'\\' || rel[0] == L'/') return false;
    if (rel.find(L':') != wstring::npos) return false;
    size_t i = 0;
    while (i <= rel.size()) {
        size_t j = rel.find_first_of(L"\\/", i);
        if (j == wstring::npos) j = rel.size();
        wstring c = rel.substr(i, j - i);
        if (c.empty() || c == L"." || c == L"..") return false;
        if (c.back() == L' ' || c.back() == L'.') return false;
        for (wchar_t ch : c) {
            if (ch < 0x20) return false;
            if (wcschr(L"<>\"|?*", ch)) return false;
        }
        if (ReservedName(c)) return false;
        if (j >= rel.size()) break;
        i = j + 1;
    }
    return true;
}

bool MkDirs(const wstring& path) {
    DWORD a = GetFileAttributesW(LongPath(path).c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    size_t cut = path.find_last_of(L'\\');
    if (cut != wstring::npos && cut > 2) {
        if (!MkDirs(path.substr(0, cut))) return false;
    }
    if (CreateDirectoryW(LongPath(path).c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

void RmTree(const wstring& path) {
    wstring lp = LongPath(path);
    DWORD a = GetFileAttributesW(lp.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(lp.c_str(), a & ~DWORD(FILE_ATTRIBUTE_READONLY));
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { DeleteFileW(lp.c_str()); return; }
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) { RemoveDirectoryW(lp.c_str()); return; }   // 不跟入連結
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((lp + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            RmTree(path + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(lp.c_str());
}

wstring ErrText(DWORD code) {
    switch (code) {
    case kErrUnstable: return L"來源檔案在讀取期間持續變動";
    case kErrTooBig: return L"檔案超過 256MB 上限";
    case kErrCrc: return L"CRC 檢查不符（資料損毀）";
    case kErrZipLimit: return L"超過 ZIP 限制（65535 筆或 4GB）";
    case kErrBadZip: return L"ZIP 檔案損毀或格式不支援";
    case kErrReparse: return L"目標路徑含符號連結或交接點，已拒絕";
    case 32: case 33: return L"檔案被其他程式鎖定使用中（請關閉相關程式後重試）";
    default: break;
    }
    wchar_t buf[512] = L"";
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code,
                             MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buf, 512, nullptr);
    wstring s(buf, n);
    while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
    if (s.empty()) s = L"錯誤碼 " + std::to_wstring(code);
    return s;
}

wstring SanitizeName(const wstring& s) {
    wstring r;
    for (wchar_t c : s) r += (c < 0x20 || wcschr(L"<>:\"/\\|?*", c)) ? L'_' : c;
    while (!r.empty() && (r.back() == L' ' || r.back() == L'.')) r.pop_back();
    if (r.size() > 40) r.resize(40);
    while (!r.empty() && (r.back() == L' ' || r.back() == L'.')) r.pop_back();
    if (r.empty()) r = L"_";
    return r;
}

vector<wstring> SplitList(const wstring& s, wchar_t sep) {
    vector<wstring> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(sep, i);
        if (j == wstring::npos) j = s.size();
        wstring t = s.substr(i, j - i);
        size_t a = t.find_first_not_of(L" \t"), b = t.find_last_not_of(L" \t");
        if (a != wstring::npos) out.push_back(t.substr(a, b - a + 1));
        i = j + 1;
    }
    return out;
}

wstring NowStamp() {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[32];
    swprintf_s(b, L"%04d%02d%02d_%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

std::string WToUtf8(const wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return wstring();
    wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

static uint64_t FtU64(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
static FILETIME U64Ft(uint64_t v) { FILETIME f; f.dwLowDateTime = static_cast<DWORD>(v); f.dwHighDateTime = static_cast<DWORD>(v >> 32); return f; }

// 穩定讀取：允許他人同時開啟（含寫入），讀取前後比對大小與修改時間；最多 3 次、間隔 500ms
bool ReadStable(const wstring& path, vector<uint8_t>& out, FILETIME& mtime, DWORD& err) {
    err = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt) Sleep(500);
        HANDLE h = CreateFileW(LongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) { err = GetLastError(); if (err == 32 || err == 33) continue; return false; }
        BY_HANDLE_FILE_INFORMATION a{}, b{};
        if (!GetFileInformationByHandle(h, &a)) { err = GetLastError(); CloseHandle(h); return false; }
        uint64_t sz = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
        if (sz > kMaxFileSize) { CloseHandle(h); err = kErrTooBig; return false; }
        out.assign(static_cast<size_t>(sz), 0);
        size_t got = 0; bool rok = true;
        while (got < out.size()) {
            DWORD r = 0;
            if (!ReadFile(h, out.data() + got, static_cast<DWORD>(std::min<size_t>(out.size() - got, 16u * 1024 * 1024)), &r, nullptr) || r == 0) { rok = false; break; }
            got += r;
        }
        DWORD rerr = rok ? 0 : GetLastError();
        bool info = GetFileInformationByHandle(h, &b) != FALSE;
        CloseHandle(h);
        if (!rok) { err = rerr ? rerr : kErrUnstable; if (rerr == 0 || rerr == 32 || rerr == 33 || rerr == 36) continue; return false; }
        if (!info || a.nFileSizeLow != b.nFileSizeLow || a.nFileSizeHigh != b.nFileSizeHigh ||
            FtU64(a.ftLastWriteTime) != FtU64(b.ftLastWriteTime)) { err = kErrUnstable; continue; }
        mtime = a.ftLastWriteTime; err = 0;
        return true;
    }
    return false;
}

bool WriteFileAtomic(const wstring& path, const void* data, size_t n, DWORD& err) {
    wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(LongPath(tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    bool ok = true;
    while (n > 0 && ok) {
        DWORD w = 0;
        ok = WriteFile(h, p, static_cast<DWORD>(std::min<size_t>(n, 16u * 1024 * 1024)), &w, nullptr) && w > 0;
        p += w; n -= w;
    }
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    err = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (ok) { ok = MoveFileExW(LongPath(tmp).c_str(), LongPath(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE; if (!ok) err = GetLastError(); }
    if (!ok) DeleteFileW(LongPath(tmp).c_str());
    return ok;
}

static void Log(const Options& o, const wstring& s) { if (o.onLog) o.onLog(s); }
static bool Cancelled(const Options& o) { return o.cancel && o.cancel->load(); }

static wstring GetKnown(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p)) && p) r = p;
    CoTaskMemFree(p);
    return r;
}

Env RealEnv() {
    Env e;
    e.home = GetKnown(FOLDERID_Profile);
    e.programFiles = GetKnown(FOLDERID_ProgramFiles);
    e.programData = GetKnown(FOLDERID_ProgramData);
    e.systemRoot = GetKnown(FOLDERID_Windows);
    e.appData = GetKnown(FOLDERID_RoamingAppData);
    e.localAppData = GetKnown(FOLDERID_LocalAppData);
    return e;
}

// ================= 來源 =================
static const wchar_t* KindStr(RootKind k) {
    switch (k) {
    case RootKind::Home: return L"home";
    case RootKind::ProgramFiles: return L"programfiles";
    case RootKind::ProgramData: return L"programdata";
    case RootKind::AppData: return L"appdata";
    default: return L"abs";
    }
}
static bool KindFromStr(const wstring& s, RootKind& k) {
    static const RootKind all[] = {RootKind::Home, RootKind::ProgramFiles, RootKind::ProgramData, RootKind::AppData, RootKind::Abs};
    for (RootKind x : all) if (s == KindStr(x)) { k = x; return true; }
    return false;
}

SourceSet BuildSources(const Env& env, const Options& opt) {
    SourceSet ss;
    std::set<wstring> used;
    auto addRoot = [&](const wstring& prefix, RootKind k, const wstring& abs) {
        if (used.insert(prefix).second) { Root r; r.prefix = prefix; r.kind = k; r.abs = abs; ss.roots.push_back(r); }
    };
    auto add = [&](int g, const wstring& label, const wstring& prefix, RootKind k, const wstring& base, const wstring& rel) {
        if (base.empty()) return;
        Source s;
        s.group = g; s.label = label; s.prefix = prefix;
        s.abs = base + L"\\" + rel;
        s.arcRel = prefix + L"\\" + rel;
        ss.sources.push_back(s);
        addRoot(prefix, k, base);
    };
    const wstring H = L"home", PF = L"programfiles", PD = L"programdata", AD = L"appdata";
    if (opt.groups[kClaude]) {
        for (const wchar_t* f : {L".claude\\settings.json", L".claude.json", L".claude\\CLAUDE.md", L".claude\\skills", L".claude\\agents", L".claude\\commands"})
            add(kClaude, f, H, RootKind::Home, env.home, f);
        add(kClaude, L"ClaudeCode\\managed-settings.json", PF, RootKind::ProgramFiles, env.programFiles, L"ClaudeCode\\managed-settings.json");
        add(kClaude, L"ClaudeCode\\managed-settings.d", PF, RootKind::ProgramFiles, env.programFiles, L"ClaudeCode\\managed-settings.d");
    }
    if (opt.groups[kAntigravity]) {
        for (const wchar_t* f : {L".gemini\\AGENTS.md", L".gemini\\GEMINI.md", L".gemini\\config", L".gemini\\antigravity\\skills",
                                 L".gemini\\antigravity-cli\\skills", L".gemini\\skills"})
            add(kAntigravity, f, H, RootKind::Home, env.home, f);
    }
    if (opt.groups[kGeminiCli]) {
        add(kGeminiCli, L".gemini\\settings.json", H, RootKind::Home, env.home, L".gemini\\settings.json");
        add(kGeminiCli, L".gemini\\.env", H, RootKind::Home, env.home, L".gemini\\.env");
        add(kGeminiCli, L"gemini-cli", PD, RootKind::ProgramData, env.programData, L"gemini-cli");
    }
    if (opt.groups[kVSCode]) {
        for (const wchar_t* f : {L"Code\\User\\settings.json", L"Code\\User\\keybindings.json", L"Code\\User\\mcp.json",
                                 L"Code\\User\\snippets", L"Code\\User\\prompts"})
            add(kVSCode, f, AD, RootKind::AppData, env.appData, f);
    }
    if (opt.groups[kProject]) {
        int idx = 0;
        for (const wstring& p : opt.projects) {
            if (++idx > 99) break;
            wstring abs = NormAbs(p);
            if (abs.empty()) continue;
            size_t cut = abs.find_last_of(L'\\');
            wstring base = (cut == wstring::npos || cut + 1 >= abs.size()) ? L"root" : abs.substr(cut + 1);
            wchar_t nn[8]; swprintf_s(nn, L"p%02d_", idx);
            wstring prefix = nn + SanitizeName(base);
            for (const wchar_t* f : {L"CLAUDE.md", L"CLAUDE.local.md", L"AGENTS.md", L"GEMINI.md", L".mcp.json", L".claude", L".agents",
                                     L".agent", L".gemini", L".vscode", L".github\\copilot-instructions.md"})
                add(kProject, wstring(L"[") + base + L"] " + f, prefix, RootKind::Abs, abs, f);
        }
    }
    return ss;
}

vector<SourceStatus> DetectSources(const Env& env, const Options& opt) {
    Options o = opt;
    for (bool& g : o.groups) g = true;
    SourceSet ss = BuildSources(env, o);
    vector<SourceStatus> v;
    for (const Source& s : ss.sources) {
        SourceStatus st; st.src = s;
        DWORD a = GetFileAttributesW(LongPath(s.abs).c_str());
        st.exists = a != INVALID_FILE_ATTRIBUTES;
        st.isDir = st.exists && (a & FILE_ATTRIBUTE_DIRECTORY);
        v.push_back(st);
    }
    return v;
}

// ================= 安裝偵測（啟發式，唯讀） =================
static bool Exists(const wstring& p) { return !p.empty() && GetFileAttributesW(LongPath(p).c_str()) != INVALID_FILE_ATTRIBUTES; }

static bool OnPath(const DetectHooks& h, const wchar_t* name) {
    if (h.onPath) return h.onPath(name);
    wchar_t buf[MAX_PATH * 2];
    return SearchPathW(nullptr, name, nullptr, static_cast<DWORD>(std::size(buf)), buf, nullptr) != 0;
}

static const DWORD kRegOpt = 0;
static bool RegHasDisplayName(HKEY root, const wchar_t* sub, REGSAM view, const wchar_t* needleLower) {
    HKEY k;
    if (RegOpenKeyExW(root, sub, kRegOpt, KEY_READ | view, &k) != ERROR_SUCCESS) return false;
    bool found = false;
    wchar_t name[256];
    for (DWORD i = 0; !found; ++i) {
        DWORD nl = static_cast<DWORD>(std::size(name));
        if (RegEnumKeyExW(k, i, name, &nl, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY sk;
        if (RegOpenKeyExW(k, name, kRegOpt, KEY_READ | view, &sk) != ERROR_SUCCESS) continue;
        wchar_t dn[512]; DWORD sz = sizeof(dn) - sizeof(wchar_t), type = 0;
        if (RegQueryValueExW(sk, L"DisplayName", nullptr, &type, reinterpret_cast<LPBYTE>(dn), &sz) == ERROR_SUCCESS && type == REG_SZ) {
            dn[std::size(dn) - 1] = 0;
            if (Lower(dn).find(needleLower) != wstring::npos) found = true;
        }
        RegCloseKey(sk);
    }
    RegCloseKey(k);
    return found;
}

vector<Installed> DetectInstalled(const Env& env, const DetectHooks& hk) {
    vector<Installed> v(kGroupCount);
    for (int g = 0; g < kGroupCount; ++g) v[static_cast<size_t>(g)].group = g;
    auto hit = [&](int g, const wstring& ev) {
        Installed& x = v[static_cast<size_t>(g)];
        if (!x.installed) { x.installed = true; x.evidence = ev; }
    };
    auto path = [&](int g, const wchar_t* exe) {
        v[static_cast<size_t>(g)].checked.push_back(wstring(L"PATH 的 ") + exe);
        if (OnPath(hk, exe)) hit(g, wstring(L"PATH: ") + exe);
    };
    auto dir = [&](int g, const wstring& p) {
        v[static_cast<size_t>(g)].checked.push_back(p);
        if (Exists(p)) hit(g, p);
    };
    // Claude
    dir(kClaude, env.home + L"\\.claude");
    path(kClaude, L"claude.exe"); path(kClaude, L"claude.cmd");
    dir(kClaude, env.localAppData + L"\\Programs\\claude");
    dir(kClaude, env.programFiles + L"\\ClaudeCode");
    // Antigravity
    dir(kAntigravity, env.home + L"\\.gemini\\antigravity");
    dir(kAntigravity, env.localAppData + L"\\Programs\\Antigravity");
    path(kAntigravity, L"antigravity.cmd"); path(kAntigravity, L"antigravity.exe");
    // Gemini CLI
    path(kGeminiCli, L"gemini.cmd"); path(kGeminiCli, L"gemini.exe");
    dir(kGeminiCli, env.appData + L"\\npm\\gemini.cmd");
    dir(kGeminiCli, env.home + L"\\.gemini\\settings.json");
    // VS Code
    dir(kVSCode, env.localAppData + L"\\Programs\\Microsoft VS Code\\Code.exe");
    dir(kVSCode, env.programFiles + L"\\Microsoft VS Code\\Code.exe");
    path(kVSCode, L"code.cmd");
    if (hk.useRegistry) v[kVSCode].checked.push_back(L"登錄 Uninstall 的 Visual Studio Code");
    if (hk.useRegistry && !v[kVSCode].installed) {
        const wchar_t* u = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
        const wchar_t* u32 = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
        if (RegHasDisplayName(HKEY_CURRENT_USER, u, 0, L"visual studio code") ||
            RegHasDisplayName(HKEY_LOCAL_MACHINE, u, KEY_WOW64_64KEY, L"visual studio code") ||
            RegHasDisplayName(HKEY_LOCAL_MACHINE, u32, KEY_WOW64_64KEY, L"visual studio code"))
            hit(kVSCode, L"登錄 Uninstall：Visual Studio Code");
    }
    dir(kVSCode, env.appData + L"\\Code\\User");
    v[kProject].installed = true;
    v[kProject].evidence = L"由使用者手動新增";
    return v;
}

// ================= 7-Zip 偵測 =================
static bool RealRegRead(const wchar_t* hive, const wchar_t* value, wstring& out) {
    HKEY root = wcscmp(hive, L"HKCU") == 0 ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    for (REGSAM view : {REGSAM(KEY_WOW64_64KEY), REGSAM(KEY_WOW64_32KEY)}) {
        HKEY k;
        if (RegOpenKeyExW(root, L"Software\\7-Zip", kRegOpt, KEY_READ | view, &k) != ERROR_SUCCESS) continue;
        wchar_t b[MAX_PATH * 2]; DWORD sz = sizeof(b) - sizeof(wchar_t), type = 0;
        bool ok = RegQueryValueExW(k, value, nullptr, &type, reinterpret_cast<LPBYTE>(b), &sz) == ERROR_SUCCESS && type == REG_SZ;
        RegCloseKey(k);
        if (ok) { b[std::size(b) - 1] = 0; out = b; if (!out.empty()) return true; }
    }
    return false;
}

SevenZipInfo DetectSevenZip(const Env& env, const SevenZipHooks& hk) {
    SevenZipInfo r;
    auto exists = [&](const wstring& p) { return hk.fileExists ? hk.fileExists(p) : Exists(p); };
    auto tryPath = [&](const wstring& p) {
        r.checked.push_back(p);
        if (!r.found && exists(p)) { r.found = true; r.path = p; }
    };
    auto joinExe = [](wstring d) { while (!d.empty() && d.back() == L'\\') d.pop_back(); return d + L"\\7z.exe"; };
    if (hk.useRegistry) {
        for (const wchar_t* hive : {L"HKLM", L"HKCU"})
            for (const wchar_t* val : {L"Path64", L"Path"}) {
                wstring d;
                bool got = hk.regRead ? hk.regRead(hive, val, d) : RealRegRead(hive, val, d);
                if (got && !d.empty()) tryPath(joinExe(d));
                else r.checked.push_back(wstring(L"登錄 ") + hive + L"\\Software\\7-Zip 的 " + val);
            }
    }
    if (!env.programFiles.empty()) tryPath(env.programFiles + L"\\7-Zip\\7z.exe");
    r.checked.push_back(L"PATH 的 7z.exe");
    if (!r.found) {
        wstring f;
        if (hk.searchPath) f = hk.searchPath(L"7z.exe");
        else {
            wchar_t buf[MAX_PATH * 2];
            DWORD n = SearchPathW(nullptr, L"7z.exe", nullptr, static_cast<DWORD>(std::size(buf)), buf, nullptr);
            if (n > 0 && n < std::size(buf)) f.assign(buf, n);
        }
        if (!f.empty()) { r.found = true; r.path = f; }
    }
    return r;
}

// ================= Manifest =================
static bool ParseU64(const wstring& s, uint64_t& v) {
    if (s.empty() || s.size() > 20) return false;
    uint64_t r = 0;
    for (wchar_t c : s) {
        if (c < L'0' || c > L'9') return false;
        uint64_t d = static_cast<uint64_t>(c - L'0');
        if (r > (UINT64_MAX - d) / 10) return false;
        r = r * 10 + d;
    }
    v = r; return true;
}

static vector<wstring> Tabs(const wstring& l) {
    vector<wstring> f; size_t i = 0;
    for (;;) { size_t j = l.find(L'\t', i); if (j == wstring::npos) { f.push_back(l.substr(i)); break; } f.push_back(l.substr(i, j - i)); i = j + 1; }
    return f;
}

bool ParseManifest(const std::string& utf8, Manifest& out, wstring& err) {
    out = Manifest();
    if (utf8.size() > 64u * 1024 * 1024) { err = L"manifest 過大"; return false; }
    if (utf8.size() >= 3 && utf8.compare(0, 3, "\xEF\xBB\xBF") == 0) { err = L"manifest 不應含 BOM"; return false; }
    int n = utf8.empty() ? 0 : MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) { err = L"manifest 不是有效的 UTF-8"; return false; }
    wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), &w[0], n);
    size_t pos = 0; int lineNo = 0;
    std::set<wstring> pre, abss;
    while (pos < w.size()) {
        size_t e = w.find(L'\n', pos);
        if (e == wstring::npos) e = w.size();
        wstring line = w.substr(pos, e - pos);
        pos = e + 1; ++lineNo;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty()) continue;
        vector<wstring> f = Tabs(line);
        auto fail = [&](const wchar_t* m) { err = L"manifest 第 " + std::to_wstring(lineNo) + L" 行：" + m; return false; };
        if (lineNo == 1) {
            if (f.size() != 2 || f[0] != L"cfgbak" || f[1] != L"1") return fail(L"標頭不符");
            continue;
        }
        if (f[0] == L"created") { if (f.size() != 2) return fail(L"欄位數錯誤"); out.created = f[1]; }
        else if (f[0] == L"computer") { if (f.size() != 2) return fail(L"欄位數錯誤"); out.computer = f[1]; }
        else if (f[0] == L"app") { if (f.size() != 2) return fail(L"欄位數錯誤"); out.app = f[1]; }
        else if (f[0] == L"root") {
            Root r;
            if (f.size() != 4 || f[1].empty() || !KindFromStr(f[2], r.kind)) return fail(L"root 格式錯誤");
            r.prefix = f[1]; r.abs = f[3];
            if (!pre.insert(Lower(r.prefix)).second) return fail(L"root 前綴重複");
            if (r.kind == RootKind::Abs && !abss.insert(Lower(r.abs)).second) return fail(L"root 路徑重疊");
            out.roots.push_back(r);
        } else if (f[0] == L"file") {
            FileRec fr;
            if (f.size() != 5 || f[1].empty() || !ParseU64(f[2], fr.size) || !ParseU64(f[3], fr.mtime) || f[4].size() != 8) return fail(L"file 格式錯誤");
            uint64_t c = 0;
            for (wchar_t ch : f[4]) {
                int d = (ch >= L'0' && ch <= L'9') ? ch - L'0' : (ch >= L'a' && ch <= L'f') ? ch - L'a' + 10 : (ch >= L'A' && ch <= L'F') ? ch - L'A' + 10 : -1;
                if (d < 0) return fail(L"CRC 格式錯誤");
                c = c * 16 + static_cast<uint64_t>(d);
            }
            fr.crc = static_cast<uint32_t>(c); fr.arcRel = f[1];
            out.files.push_back(fr);
        } else return fail(L"未知的記錄類型");
    }
    if (lineNo == 0) { err = L"manifest 為空"; return false; }
    return true;
}

std::string BuildManifest(const Manifest& m) {
    wstring s = L"cfgbak\t1\r\n";
    s += L"created\t" + m.created + L"\r\ncomputer\t" + m.computer + L"\r\napp\t" + m.app + L"\r\n";
    for (const Root& r : m.roots) s += L"root\t" + r.prefix + L"\t" + KindStr(r.kind) + L"\t" + r.abs + L"\r\n";
    for (const FileRec& f : m.files) {
        wchar_t crc[16]; swprintf_s(crc, L"%08x", f.crc);
        s += L"file\t" + f.arcRel + L"\t" + std::to_wstring(f.size) + L"\t" + std::to_wstring(f.mtime) + L"\t" + crc + L"\r\n";
    }
    return WToUtf8(s);
}

// ================= 備份 =================
struct FileItem { wstring abs, arcRel; uint64_t size = 0; size_t src = 0; };
struct SrcCount { int ok = 0, skip = 0, fail = 0; };

static bool NameInList(const wstring& n, const vector<wstring>& l) {
    for (const wstring& x : l) if (CmpPath(n, x) == 0) return true;
    return false;
}

// 還原時產生的原檔更名備份：<名稱>.bak_YYYYMMDD_HHMMSS[_n]；不納入新的備份
static bool IsRestoreBak(const wstring& n) {
    size_t p = n.rfind(L".bak_");
    if (p == wstring::npos || p == 0) return false;
    wstring t = n.substr(p + 5);
    if (t.size() < 15) return false;
    for (size_t i = 0; i < 15; ++i) { if (i == 8 ? t[i] != L'_' : (t[i] < L'0' || t[i] > L'9')) return false; }
    if (t.size() == 15) return true;
    if (t[15] != L'_' || t.size() == 16) return false;
    for (size_t i = 16; i < t.size(); ++i) if (t[i] < L'0' || t[i] > L'9') return false;
    return true;
}

static void Walk(const wstring& dir, const wstring& arc, int depth, const Options& opt, size_t src,
                 vector<FileItem>& items, SrcCount& cnt) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((LongPath(dir) + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) { Log(opt, L"[失敗] 無法列舉 " + dir + L"：" + ErrText(GetLastError())); ++cnt.fail; return; }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        wstring name = fd.cFileName, full = dir + L"\\" + name, a = arc + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { Log(opt, L"[略過] 連結目錄 " + full); ++cnt.skip; continue; }
            if (NameInList(name, opt.excludeDirs)) { Log(opt, L"[略過] 排除目錄 " + full); ++cnt.skip; continue; }
            if (depth + 1 > 64) { Log(opt, L"[略過] 目錄過深 " + full); ++cnt.skip; continue; }
            Walk(full, a, depth + 1, opt, src, items, cnt);
        } else {
            if (name.find(L".cfgbak-tmp-") != wstring::npos) continue;
            if (IsRestoreBak(name)) { Log(opt, L"[略過] 還原時更名的原檔 " + full); ++cnt.skip; continue; }
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)) {
                Log(opt, L"[略過] 雲端占位檔 " + full); ++cnt.skip; continue;
            }
            FileItem it; it.abs = full; it.arcRel = a; it.src = src;
            it.size = (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            items.push_back(std::move(it));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static wstring ComputerName() {
    wchar_t b[MAX_COMPUTERNAME_LENGTH + 2]; DWORD n = static_cast<DWORD>(std::size(b));
    return GetComputerNameW(b, &n) ? wstring(b, n) : wstring(L"unknown");
}

static bool IsAbsPath(const wstring& p) {
    if (p.size() >= 3 && iswalpha(p[0]) && p[1] == L':' && p[2] == L'\\') return true;
    return p.size() > 2 && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?' && p[2] != L'.';
}

static wstring UniqueName(const wstring& destDir, const wstring& baseName) {
    for (int n = 0;; ++n) {
        wstring nm = baseName + (n ? L"_" + std::to_wstring(n) : L"");
        if (!Exists(destDir + L"\\" + nm) && !Exists(destDir + L"\\" + nm + L".7z") && !Exists(destDir + L"\\" + nm + L".zip")) return nm;
    }
}

static bool WriteFileAt(const wstring& path, const vector<uint8_t>& data, const FILETIME& mt, DWORD& err) {
    HANDLE h = CreateFileW(LongPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
    size_t off = 0; bool ok = true;
    while (off < data.size() && ok) {
        DWORD w = 0;
        ok = WriteFile(h, data.data() + off, static_cast<DWORD>(std::min<size_t>(data.size() - off, 16u * 1024 * 1024)), &w, nullptr) && w > 0;
        off += w;
    }
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    if (ok) SetFileTime(h, nullptr, nullptr, &mt);
    err = ok ? 0 : GetLastError();
    CloseHandle(h);
    return ok;
}

// 目錄／檔案改名：防毒軟體或索引器可能短暫持有剛寫入的檔案，遇 5/32/33 重試
static bool RenameRetry(const wstring& from, const wstring& to) {
    for (int i = 0; i < 8; ++i) {
        if (MoveFileExW(LongPath(from).c_str(), LongPath(to).c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        DWORD e = GetLastError();
        if ((e != 5 && e != 32 && e != 33) || i == 7) return false;
        Sleep(250);
    }
    return false;
}

static wstring ParentDir(const wstring& p) { size_t c = p.find_last_of(L'\\'); return c == wstring::npos ? wstring() : p.substr(0, c); }

static wstring FmtNow() {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[40]; swprintf_s(b, L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

static wstring Slash(wstring s) { for (auto& c : s) if (c == L'\\') c = L'/'; return s; }

// 執行外部程式（不經 shell、無視窗）；等待至結束、逾時或取消。回傳 true = 已執行並取得結束碼
static bool RunProc(const wstring& exe, const wstring& args, const Options& opt, DWORD timeoutMs, DWORD& exitCode, wstring& why) {
    wstring cmd = L"\"" + exe + L"\" " + args;
    vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
    STARTUPINFOW si{}; si.cb = sizeof si; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        why = L"無法啟動 7z.exe：" + ErrText(GetLastError()); return false;
    }
    CloseHandle(pi.hThread);
    DWORD waited = 0;
    for (;;) {
        DWORD w = WaitForSingleObject(pi.hProcess, 200);
        if (w == WAIT_OBJECT_0) break;
        waited += 200;
        if (Cancelled(opt)) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); CloseHandle(pi.hProcess); why = L"已取消"; return false; }
        if (waited >= timeoutMs) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); CloseHandle(pi.hProcess); why = L"7z.exe 執行逾時"; return false; }
    }
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return true;
}
static const DWORD kSevenZipTimeoutMs = 30u * 60 * 1000;
static const wchar_t* kSevenZipHint = L"請安裝 7-Zip：winget install --id 7zip.7zip -e";

Report Backup(const Env& env, const Options& opt, const wstring& destDir, bool zip) {
    Report rep;
    auto fatal = [&](const wstring& m) { rep.fatal = true; rep.message = m; Log(opt, L"[失敗] " + m); return rep; };
    if (!IsAbsPath(destDir)) return fatal(L"備份目的地必須是絕對路徑");
    wstring dest = NormAbs(destDir);
    if (dest.empty()) return fatal(L"備份目的地路徑無效");
    SourceSet ss = BuildSources(env, opt);
    for (const Source& s : ss.sources) {
        if (CmpPath(dest, s.abs) == 0 || IsUnder(dest, s.abs)) return fatal(L"備份目的地不可位於來源目錄內：" + s.abs);
    }
    if (Cancelled(opt)) { rep.cancelled = true; rep.message = L"已取消"; return rep; }

    // 1) 列舉
    vector<FileItem> items;
    vector<SrcCount> cnt(ss.sources.size());
    for (size_t i = 0; i < ss.sources.size(); ++i) {
        const Source& s = ss.sources[i];
        DWORD a = GetFileAttributesW(LongPath(s.abs).c_str());
        if (a == INVALID_FILE_ATTRIBUTES) { ++cnt[i].skip; Log(opt, L"[略過] 不存在：" + s.abs); continue; }
        if (a & FILE_ATTRIBUTE_DIRECTORY) {
            Walk(s.abs, s.arcRel, 0, opt, i, items, cnt[i]);
        } else {
            if (a & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)) { ++cnt[i].skip; Log(opt, L"[略過] 雲端占位檔 " + s.abs); continue; }
            WIN32_FILE_ATTRIBUTE_DATA d{};
            FileItem it; it.abs = s.abs; it.arcRel = s.arcRel; it.src = i;
            if (GetFileAttributesExW(LongPath(s.abs).c_str(), GetFileExInfoStandard, &d)) it.size = (uint64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
            items.push_back(std::move(it));
        }
    }
    // 2) 7z 需要外部 7z.exe：找不到就清楚回報（資料夾格式不受影響）
    wstring sz7;
    if (zip) {
        sz7 = opt.sevenZipPath;
        if (sz7.empty()) { SevenZipInfo si = DetectSevenZip(RealEnv()); if (si.found) sz7 = si.path; }
        if (sz7.empty() || !Exists(sz7)) return fatal(wstring(L"找不到 7-Zip（7z.exe），無法建立 7z 備份。") + kSevenZipHint + L"；或改用「資料夾」輸出格式");
    }
    // 3) 建立輸出：資料夾格式直接以 .partial 資料夾為成品；7z 先暫存到 .partial 資料夾，再壓成 .7z.partial
    if (!MkDirs(dest)) return fatal(L"無法建立備份目的地：" + dest);
    wstring name = UniqueName(dest, L"cfgbak_" + NowStamp());
    wstring finalPath = dest + L"\\" + name + (zip ? L".7z" : L"");
    wstring partial = dest + L"\\" + name + L".partial";                  // 暫存（資料夾）
    wstring partial7 = dest + L"\\" + name + L".7z.partial";              // 7z 輸出（完成前）
    DWORD err = 0;
    if (!MkDirs(partial)) return fatal(L"無法建立備份資料夾");
    auto cleanup = [&]() { RmTree(partial); if (zip) DeleteFileW(LongPath(partial7).c_str()); };

    Manifest man;
    man.created = FmtNow(); man.computer = ComputerName(); man.app = L"config-md_backup";
    std::set<wstring> usedPrefix;
    int total = static_cast<int>(items.size()), done = 0;
    for (const FileItem& it : items) {
        if (Cancelled(opt)) { cleanup(); rep.cancelled = true; rep.message = L"已取消，已刪除未完成的備份"; Log(opt, L"[取消] " + rep.message); return rep; }
        vector<uint8_t> data; FILETIME mt{};
        if (!ReadStable(it.abs, data, mt, err)) {
            if (err == kErrTooBig) {
                ++cnt[it.src].skip;
                Log(opt, L"[略過] " + it.abs + L"：" + ErrText(err));
            } else {
                ++cnt[it.src].fail; ++rep.failed;
                Log(opt, L"[失敗] " + it.abs + L"：" + ErrText(err));
            }
        } else {
            wstring t = partial + L"\\" + it.arcRel;
            bool wok = MkDirs(ParentDir(t)) && WriteFileAt(t, data, mt, err);
            if (!wok && err == 0) err = ERROR_CANNOT_MAKE;
            if (!wok) { cleanup(); return fatal(L"寫入備份失敗：" + ErrText(err)); }
            FileRec fr; fr.arcRel = Slash(it.arcRel); fr.size = data.size(); fr.mtime = FtU64(mt); fr.crc = Crc32(data.data(), data.size());
            man.files.push_back(fr);
            usedPrefix.insert(ss.sources[it.src].prefix);
            ++cnt[it.src].ok; ++rep.ok; rep.bytes += data.size();
        }
        if (opt.onProgress) opt.onProgress(++done, total);
    }
    for (const SrcCount& c : cnt) rep.skipped += c.skip;
    for (size_t i = 0; i < ss.sources.size(); ++i) {
        wchar_t b[128]; swprintf_s(b, L"：成功 %d、略過 %d、失敗 %d", cnt[i].ok, cnt[i].skip, cnt[i].fail);
        Log(opt, wstring(L"[") + GroupName(ss.sources[i].group) + L"] " + ss.sources[i].label + b);
    }
    if (rep.ok == 0) { cleanup(); return fatal(L"沒有任何檔案備份成功（來源皆不存在或皆失敗）"); }
    for (const Root& r : ss.roots) if (usedPrefix.count(r.prefix)) man.roots.push_back(r);
    std::string mt8 = BuildManifest(man);
    FILETIME now; GetSystemTimeAsFileTime(&now);
    vector<uint8_t> mv(mt8.begin(), mt8.end());
    if (!WriteFileAt(partial + L"\\manifest.tsv", mv, now, err)) { cleanup(); return fatal(L"寫入 manifest 失敗：" + ErrText(err)); }
    if (zip) {
        Log(opt, L"[7z] 壓縮中…（" + sz7 + L"）");
        DWORD ec = 0; wstring why;
        wstring args = L"a -t7z -mx=5 -y \"" + partial7 + L"\" \"" + partial + L"\\*\"";
        bool ran = RunProc(sz7, args, opt, kSevenZipTimeoutMs, ec, why);
        if (!ran && Cancelled(opt)) { cleanup(); rep.cancelled = true; rep.message = L"已取消，已刪除未完成的備份"; Log(opt, L"[取消] " + rep.message); return rep; }
        if (!ran) { cleanup(); return fatal(why); }
        if (ec != 0) { cleanup(); return fatal(L"7z 壓縮失敗（結束碼 " + std::to_wstring(ec) + L"）"); }
        RmTree(partial);                                   // 暫存資料夾一律刪除
        if (!RenameRetry(partial7, finalPath)) { err = GetLastError(); cleanup(); return fatal(L"重新命名備份失敗：" + ErrText(err)); }
    } else if (!RenameRetry(partial, finalPath)) {
        err = GetLastError(); cleanup(); return fatal(L"重新命名備份失敗：" + ErrText(err));
    }
    rep.outPath = finalPath;
    wchar_t b[128]; swprintf_s(b, L"完成：成功 %d、略過 %d、失敗 %d 個檔案", rep.ok, rep.skipped, rep.failed);
    rep.message = b;
    Log(opt, wstring(L"[完成] ") + b + L" → " + finalPath);
    return rep;
}

// ================= 還原 =================
static bool ReadAllText(const wstring& path, std::string& out) {
    vector<uint8_t> d; FILETIME mt; DWORD e;
    if (!ReadStable(path, d, mt, e)) return false;
    out.assign(d.begin(), d.end());
    return true;
}

static bool FirstCompOk(RootKind k, const wstring& comp) {
    static const wchar_t* home[] = {L".claude", L".claude.json", L".gemini"};
    static const wchar_t* pf[] = {L"ClaudeCode"};
    static const wchar_t* pd[] = {L"gemini-cli"};
    static const wchar_t* ad[] = {L"Code"};
    static const wchar_t* ab[] = {L".claude", L".claude.json", L".gemini", L"ClaudeCode", L"gemini-cli", L"Code", L"CLAUDE.md", L"CLAUDE.local.md",
                                  L"AGENTS.md", L"GEMINI.md", L".mcp.json", L".agents", L".agent", L".vscode", L".github"};
    auto in = [&](const wchar_t* const* a, size_t n) { for (size_t i = 0; i < n; ++i) if (CmpPath(comp, a[i]) == 0) return true; return false; };
    switch (k) {
    case RootKind::Home: return in(home, std::size(home));
    case RootKind::ProgramFiles: return in(pf, std::size(pf));
    case RootKind::ProgramData: return in(pd, std::size(pd));
    case RootKind::AppData: return in(ad, std::size(ad));
    default: return in(ab, std::size(ab));
    }
}

static bool ValidAbsRoot(const wstring& abs, const Env& env) {
    if (!IsAbsPath(abs)) return false;
    wstring n = NormAbs(abs);
    if (n.empty()) return false;
    wstring a = abs;
    while (a.size() > 3 && a.back() == L'\\') a.pop_back();
    if (CmpPath(n, a) != 0) return false;          // 含 .. 或 . 等會被正規化的成分
    if (!env.systemRoot.empty()) {
        wstring sr = NormAbs(env.systemRoot);
        if (CmpPath(n, sr) == 0 || IsUnder(n, sr)) return false;
    }
    if (n.size() >= 2 && n[0] == L'\\') {          // UNC 必須至少有 server\share
        size_t p = n.find(L'\\', 2);
        if (p == wstring::npos || p + 1 >= n.size()) return false;
    }
    return true;
}

// 自 base（不含）往下逐層檢查到 target（含）：任何已存在的元件是連結/交接點即為真
static bool HasReparseBelow(const wstring& base, const wstring& target) {
    if (!IsUnder(target, base)) return true;
    size_t pos = (!base.empty() && base.back() == L'\\') ? base.size() - 1 : base.size();   // 磁碟根目錄 "C:\"
    while (pos < target.size()) {
        size_t nx = target.find(L'\\', pos + 1);
        wstring cur = target.substr(0, nx == wstring::npos ? target.size() : nx);
        DWORD a = GetFileAttributesW(LongPath(cur).c_str());
        if (a == INVALID_FILE_ATTRIBUTES) {
            DWORD e = GetLastError();
            if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) return true;   // 無法判斷 → 拒絕
            return false;                                                               // 之後的元件都不存在
        }
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) return true;
        if (nx == wstring::npos) break;
        pos = nx;
    }
    return false;
}

RestorePlan PlanRestore(const wstring& path, const Env& env, const wstring& altDir) {
    RestorePlan pl;
    pl.path = path;
    DWORD attr = GetFileAttributesW(LongPath(path).c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) { pl.error = L"找不到備份：" + ErrText(GetLastError()); return pl; }
    bool isFile = !(attr & FILE_ATTRIBUTE_DIRECTORY);
    bool is7z = false;
    if (isFile && path.size() > 3 && CmpPath(path.substr(path.size() - 3), L".7z") == 0) is7z = true;
    pl.isZip = isFile && !is7z;
    pl.is7z = is7z;
    pl.srcDir = NormAbs(path);
    if (pl.srcDir.empty()) pl.srcDir = path;
    ZipReader zr; DWORD err = 0;
    std::string mtxt;
    if (is7z) {
        // 解壓縮到備份所在資料夾下的全新唯一暫存資料夾（無法建立時改用 %TEMP%）；結束時由 ExecuteRestore／DiscardPlan 刪除
        SevenZipInfo si = DetectSevenZip(env);
        if (!si.found) { pl.error = wstring(L"找不到 7-Zip（7z.exe），無法讀取 .7z 備份。") + kSevenZipHint; return pl; }
        wstring parent = NormAbs(ParentDir(NormAbs(path)));
        wstring stage;
        for (int pass = 0; pass < 2 && stage.empty(); ++pass) {
            wstring base = pass == 0 ? parent : wstring();
            if (pass == 1) { wchar_t t[MAX_PATH]; DWORD n = GetTempPathW(MAX_PATH, t); if (n == 0 || n >= MAX_PATH) break; base = NormAbs(t); }
            if (base.empty()) continue;
            for (int n = 0; n < 100; ++n) {
                wstring cand = base + L"\\.cfgbak_extract_" + NowStamp() + L"_" + std::to_wstring(GetCurrentProcessId()) + (n ? L"_" + std::to_wstring(n) : wstring());
                if (Exists(cand)) continue;
                if (CreateDirectoryW(LongPath(cand).c_str(), nullptr)) { stage = cand; break; }
                break;
            }
        }
        if (stage.empty()) { pl.error = L"無法建立解壓縮暫存資料夾"; return pl; }
        pl.stageDir = stage;
        Options none;
        DWORD ec = 0; wstring why;
        wstring args = L"x -y -snl- \"-o" + stage + L"\" \"" + NormAbs(path) + L"\"";
        if (!RunProc(si.path, args, none, kSevenZipTimeoutMs, ec, why)) { pl.error = why; DiscardPlan(pl); return pl; }
        if (ec != 0) { pl.error = L"7z 解壓縮失敗（結束碼 " + std::to_wstring(ec) + L"）：備份檔可能損毀或不完整"; DiscardPlan(pl); return pl; }
        pl.srcDir = stage;
        if (!ReadAllText(stage + L"\\manifest.tsv", mtxt)) { pl.error = L"7z 內沒有 manifest.tsv"; DiscardPlan(pl); return pl; }
    } else if (pl.isZip) {
        if (!zr.Open(path, err)) { pl.error = ErrText(err); return pl; }
        int mi = zr.Find(L"manifest.tsv");
        vector<uint8_t> d;
        if (mi < 0 || !zr.Read(static_cast<size_t>(mi), d, err)) { pl.error = mi < 0 ? L"ZIP 內沒有 manifest.tsv" : ErrText(err); return pl; }
        mtxt.assign(d.begin(), d.end());
    } else if (!ReadAllText(path + L"\\manifest.tsv", mtxt)) { pl.error = L"資料夾內沒有 manifest.tsv"; return pl; }
    if (!ParseManifest(mtxt, pl.man, pl.error)) { DiscardPlan(pl); return pl; }

    wstring alt;
    if (!altDir.empty()) {
        if (!IsAbsPath(altDir)) { pl.error = L"指定資料夾必須是絕對路徑"; DiscardPlan(pl); return pl; }
        alt = NormAbs(altDir);
        if (alt.empty()) { pl.error = L"指定資料夾無效"; DiscardPlan(pl); return pl; }
    }
    struct RI { Root r; bool ok = false; wstring base; };
    std::map<wstring, RI> roots;
    for (const Root& r : pl.man.roots) {
        RI ri; ri.r = r;
        bool ok = IsSafeRelPath(r.prefix) && r.prefix.find(L'\\') == wstring::npos && r.prefix.find(L'/') == wstring::npos &&
                  CmpPath(r.prefix, L"manifest.tsv") != 0;
        if (ok && r.kind == RootKind::Abs && !ValidAbsRoot(r.abs, env)) ok = false;
        if (ok) {
            if (!alt.empty()) ri.base = NormAbs(alt + L"\\" + r.prefix);
            else switch (r.kind) {
                case RootKind::Home: ri.base = env.home; break;
                case RootKind::ProgramFiles: ri.base = env.programFiles; break;
                case RootKind::ProgramData: ri.base = env.programData; break;
                case RootKind::AppData: ri.base = env.appData; break;
                default: ri.base = NormAbs(r.abs); break;
            }
            ok = !ri.base.empty() && IsAbsPath(ri.base);
            if (ok) { ri.base = NormAbs(ri.base); ok = !ri.base.empty(); }
        }
        ri.ok = ok;
        if (!ok) pl.rejected.push_back(L"無效的根目錄：" + r.prefix + L" (" + r.abs + L")");
        roots[Lower(r.prefix)] = ri;
    }
    std::set<wstring> targets;
    std::map<wstring, int> bc;
    wstring pf = env.programFiles.empty() ? wstring() : NormAbs(env.programFiles), pd = env.programData.empty() ? wstring() : NormAbs(env.programData);
    for (const FileRec& f : pl.man.files) {
        wstring rel = f.arcRel;
        for (auto& c : rel) if (c == L'/') c = L'\\';
        auto rej = [&](const wchar_t* why) { pl.rejected.push_back(f.arcRel + L"：" + why); };
        if (!IsSafeRelPath(rel)) { rej(L"路徑不安全"); continue; }
        size_t cut = rel.find(L'\\');
        if (cut == wstring::npos) { rej(L"缺少根目錄前綴"); continue; }
        auto it = roots.find(Lower(rel.substr(0, cut)));
        if (it == roots.end() || !it->second.ok) { rej(L"根目錄無效或未宣告"); continue; }
        const RI& ri = it->second;
        wstring rest = rel.substr(cut + 1);
        size_t c2 = rest.find(L'\\');
        wstring first = c2 == wstring::npos ? rest : rest.substr(0, c2);
        if (!FirstCompOk(ri.r.kind, first)) { rej(L"不在還原白名單內"); continue; }
        wstring target = NormAbs(ri.base + L"\\" + rest);
        if (target.empty() || !IsUnder(target, ri.base)) { rej(L"目標超出根目錄"); continue; }
        if (HasReparseBelow(ri.base, target)) { rej(L"目標路徑含符號連結或交接點，已拒絕"); continue; }
        if (!targets.insert(Lower(target)).second) { rej(L"目標重複"); continue; }
        if (f.size > kMaxFileSize) { rej(L"檔案過大"); continue; }
        if (pl.isZip) {
            int zi = zr.Find(rel);
            if (zi < 0 || zr.Entries()[static_cast<size_t>(zi)].isDir || zr.Entries()[static_cast<size_t>(zi)].size != f.size) { rej(L"備份內缺少檔案或大小不符"); continue; }
        } else {
            if (HasReparseBelow(pl.srcDir, pl.srcDir + L"\\" + rel)) { rej(L"備份內的檔案路徑含連結，已拒絕"); continue; }
            WIN32_FILE_ATTRIBUTE_DATA d{};
            if (!GetFileAttributesExW(LongPath(pl.srcDir + L"\\" + rel).c_str(), GetFileExInfoStandard, &d) || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                ((uint64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow) != f.size) { rej(L"備份內缺少檔案或大小不符"); continue; }
        }
        RestoreItem ri2;
        ri2.arcRel = rel; ri2.rest = rest; ri2.base = ri.base; ri2.target = target; ri2.size = f.size; ri2.mtime = f.mtime; ri2.crc = f.crc;
        DWORD ta = GetFileAttributesW(LongPath(target).c_str());
        if (ta != INVALID_FILE_ATTRIBUTES) {
            if (ta & FILE_ATTRIBUTE_DIRECTORY) { rej(L"目標是資料夾"); continue; }
            ri2.exists = true; ++pl.overwrite;
        }
        ri2.needAdmin = ri.r.kind == RootKind::ProgramFiles || ri.r.kind == RootKind::ProgramData ||
                        (!pf.empty() && IsUnder(target, pf)) || (!pd.empty() && IsUnder(target, pd));
        if (ri2.needAdmin) pl.needAdmin = true;
        ++bc[ri.base];
        pl.items.push_back(std::move(ri2));
    }
    for (auto& kv : bc) pl.baseCounts.push_back(kv);
    pl.valid = true;
    return pl;
}

// 既有目標檔的更名備份名：<目標>.bak_YYYYMMDD_HHMMSS，重名加 _1、_2…
static wstring BakPathFor(const wstring& target) {
    wstring b = target + L".bak_" + NowStamp();
    for (int n = 0;; ++n) {
        wstring c = n ? b + L"_" + std::to_wstring(n) : b;
        if (!Exists(c)) return c;
    }
}

// 寫入還原檔：先寫暫存檔；目標已存在則先把原檔更名為 .bak_時間（保留原 mtime／屬性），再把暫存檔改名為目標。
// 更名失敗 → 不寫入；寫入失敗 → 嘗試把原檔改回原名。bakName 回傳更名後的檔名；note 回傳額外說明
static bool WriteTarget(const RestoreItem& it, const vector<uint8_t>& data, DWORD& err, wstring& bakName, wstring& note) {
    bakName.clear(); note.clear();
    if (HasReparseBelow(it.base, it.target)) { err = kErrReparse; return false; }
    if (!MkDirs(ParentDir(it.target))) { err = GetLastError(); if (!err) err = ERROR_PATH_NOT_FOUND; return false; }
    if (HasReparseBelow(it.base, it.target)) { err = kErrReparse; return false; }   // MkDirs 之後再檢一次
    wstring tmp = it.target + L".cfgbak-tmp-" + std::to_wstring(GetCurrentProcessId());
    FILETIME mt = U64Ft(it.mtime);
    if (!WriteFileAt(tmp, data, mt, err)) { DeleteFileW(LongPath(tmp).c_str()); return false; }
    wstring bak;
    DWORD a = GetFileAttributesW(LongPath(it.target).c_str());
    if (a != INVALID_FILE_ATTRIBUTES) {
        if (a & FILE_ATTRIBUTE_DIRECTORY) { err = ERROR_DIRECTORY; DeleteFileW(LongPath(tmp).c_str()); return false; }
        bak = BakPathFor(it.target);
        if (!RenameRetry(it.target, bak)) {
            err = GetLastError();
            DeleteFileW(LongPath(tmp).c_str());
            return false;                                   // 原檔更名失敗（被鎖定等）：不寫入，原檔不變
        }
    }
    for (int i = 0; i < 3; ++i) {
        if (MoveFileExW(LongPath(tmp).c_str(), LongPath(it.target).c_str(), MOVEFILE_WRITE_THROUGH)) {
            if (!bak.empty()) bakName = bak.substr(bak.find_last_of(L'\\') + 1);
            return true;
        }
        err = GetLastError();
        if ((err == 5 || err == 32 || err == 33) && i < 2) Sleep(500); else break;
    }
    DeleteFileW(LongPath(tmp).c_str());
    if (!bak.empty()) {
        if (RenameRetry(bak, it.target)) note = L"寫入失敗，已把原檔改回原名";
        else note = L"寫入失敗，且無法改回原名，原檔保留為 " + bak.substr(bak.find_last_of(L'\\') + 1);
    }
    return false;
}

void DiscardPlan(RestorePlan& plan) {
    if (!plan.stageDir.empty()) { RmTree(plan.stageDir); plan.stageDir.clear(); }
}

Report ExecuteRestore(const RestorePlan& plan, const Options& opt) {
    Report rep;
    struct Guard { const RestorePlan& p; ~Guard() { if (!p.stageDir.empty()) RmTree(p.stageDir); } } guard{plan};   // 7z 解壓縮暫存資料夾一律刪除
    auto fatal = [&](const wstring& m) { rep.fatal = true; rep.message = m; Log(opt, L"[失敗] " + m); return rep; };
    if (!plan.valid) return fatal(plan.error.empty() ? L"還原計畫無效" : plan.error);
    if (plan.items.empty()) return fatal(L"沒有可還原的檔案");
    ZipReader zr; DWORD err = 0;
    if (plan.isZip && !zr.Open(plan.path, err)) return fatal(ErrText(err));

    int total = static_cast<int>(plan.items.size()), done = 0;
    bool hintAdmin = false, hintLock = false;
    for (const RestoreItem& it : plan.items) {
        if (Cancelled(opt)) { rep.cancelled = true; rep.message = L"已取消（已還原的檔案不會復原；被更名的原檔以 .bak_時間 保留在原資料夾）"; Log(opt, L"[取消] " + rep.message); return rep; }
        vector<uint8_t> d; FILETIME mt{};
        bool ok;
        wstring bakName, note;
        err = 0;
        if (plan.isZip) {
            int zi = zr.Find(it.arcRel);
            ok = zi >= 0 && zr.Read(static_cast<size_t>(zi), d, err);
            if (zi < 0) err = kErrBadZip;
        } else ok = ReadStable(plan.srcDir + L"\\" + it.arcRel, d, mt, err);
        if (ok && (d.size() != it.size || Crc32(d.data(), d.size()) != it.crc)) { ok = false; err = kErrCrc; }
        if (ok) ok = WriteTarget(it, d, err, bakName, note);
        if (ok) {   // 還原後驗證
            vector<uint8_t> v; FILETIME m2{};
            if (!ReadStable(it.target, v, m2, err) || v.size() != d.size() || Crc32(v.data(), v.size()) != it.crc) { ok = false; if (!err) err = kErrCrc; }
        }
        if (ok) {
            ++rep.ok; rep.bytes += d.size();
            if (!bakName.empty()) { ++rep.renamed; Log(opt, L"[成功] " + it.target + L"（已將原檔更名為 " + bakName + L"）"); }
            else Log(opt, L"[成功] " + it.target);
        } else {
            ++rep.failed;
            Log(opt, L"[失敗] " + it.target + L"：" + ErrText(err) + (note.empty() ? wstring() : L"（" + note + L"）"));
            if (err == 5 && it.needAdmin) hintAdmin = true;
            if (err == 32 || err == 33) hintLock = true;
        }
        if (opt.onProgress) opt.onProgress(++done, total);
    }
    if (hintAdmin) Log(opt, L"[提示] 寫入系統路徑（Program Files / ProgramData）需要以系統管理員身分執行本程式。");
    if (hintLock) Log(opt, L"[提示] 部分檔案被其他程式鎖定，請關閉 Claude / Antigravity / VS Code 等程式後重試。");
    if (rep.renamed > 0) Log(opt, L"[提示] 已把 " + std::to_wstring(rep.renamed) + L" 個原檔更名為 <名稱>.bak_時間 保留在原資料夾，確認無誤後請自行刪除。");
    wchar_t b[96]; swprintf_s(b, L"還原完成：成功 %d、失敗 %d", rep.ok, rep.failed);
    rep.message = b; Log(opt, b);
    if (rep.ok == 0) rep.fatal = true;
    return rep;
}

// ================= 備份清單與清理 =================
// 解析 cfgbak_YYYYMMDD_HHMMSS[_n]
static bool ParseBakName(const wstring& n, wstring& stamp, int& seq) {
    if (n.size() < 22 || n.compare(0, 7, L"cfgbak_") != 0) return false;
    for (size_t i = 7; i < 22; ++i) {
        if (i == 15) { if (n[i] != L'_') return false; }
        else if (n[i] < L'0' || n[i] > L'9') return false;
    }
    seq = 0;
    if (n.size() > 22) {
        if (n[22] != L'_' || n.size() == 23 || n.size() > 28) return false;
        for (size_t i = 23; i < n.size(); ++i) { if (n[i] < L'0' || n[i] > L'9') return false; seq = seq * 10 + (n[i] - L'0'); }
    }
    stamp = n.substr(7, 15);
    return true;
}

static uint64_t DirSize(const wstring& dir) {
    uint64_t t = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((LongPath(dir) + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) t += DirSize(dir + L"\\" + fd.cFileName);
        else t += (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return t;
}

struct BakEnt { wstring name, stamp; int seq = 0; };

static vector<BakEnt> ScanBaks(const wstring& destDir) {
    vector<BakEnt> v;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((LongPath(destDir) + L"\\cfgbak_*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return v;
    do {
        wstring n = fd.cFileName; bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isDir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        BakEnt e;
        wstring core = n;
        if (!isDir) {
            size_t xl = (n.size() > 3 && CmpPath(n.substr(n.size() - 3), L".7z") == 0) ? 3 : (n.size() > 4 && CmpPath(n.substr(n.size() - 4), L".zip") == 0) ? 4 : 0;
            if (xl == 0) continue;
            core = n.substr(0, n.size() - xl);
        }
        if (!ParseBakName(core, e.stamp, e.seq)) continue;
        e.name = n;
        v.push_back(e);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(v.begin(), v.end(), [](const BakEnt& a, const BakEnt& b) { return a.stamp != b.stamp ? a.stamp > b.stamp : a.seq > b.seq; });
    return v;
}

int PruneOld(const wstring& destDir, int keep) {
    if (keep <= 0) return 0;
    vector<BakEnt> v = ScanBaks(destDir);
    int removed = 0;
    for (size_t i = static_cast<size_t>(keep); i < v.size(); ++i) { RmTree(destDir + L"\\" + v[i].name); ++removed; }
    return removed;
}

vector<BackupInfo> ListBackups(const wstring& destDir) {
    vector<BackupInfo> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((LongPath(destDir) + L"\\cfgbak_*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return out;
    std::vector<std::pair<wstring, BackupInfo>> tmp;
    do {
        wstring n = fd.cFileName; bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isDir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        BackupInfo b; b.name = n; b.path = destDir + L"\\" + n; b.kind = BackupKind::Folder;
        wstring core = n, stamp; int seq = 0;
        if (!isDir) {
            size_t xl = 0;
            if (n.size() > 3 && CmpPath(n.substr(n.size() - 3), L".7z") == 0) { xl = 3; b.kind = BackupKind::SevenZip; }
            else if (n.size() > 4 && CmpPath(n.substr(n.size() - 4), L".zip") == 0) { xl = 4; b.kind = BackupKind::Zip; }
            else continue;
            core = n.substr(0, n.size() - xl);
        }
        if (!ParseBakName(core, stamp, seq)) continue;
        b.time = stamp.substr(0, 4) + L"-" + stamp.substr(4, 2) + L"-" + stamp.substr(6, 2) + L" " + stamp.substr(9, 2) + L":" + stamp.substr(11, 2) + L":" + stamp.substr(13, 2);
        b.size = isDir ? DirSize(b.path) : ((uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
        tmp.emplace_back(stamp + std::to_wstring(1000 + seq), b);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(tmp.begin(), tmp.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (auto& t : tmp) out.push_back(t.second);
    return out;
}

// ================= 排程數學 =================
static const uint64_t kMin = 600000000ULL, kDay = 864000000000ULL;

uint64_t LocalNow() {
    SYSTEMTIME st; GetLocalTime(&st);
    FILETIME f; SystemTimeToFileTime(&st, &f);
    return FtU64(f);
}

uint64_t LatestSlot(const Sched& s, uint64_t now) {
    uint64_t dayStart = now - now % kDay;
    uint64_t today = dayStart + (uint64_t(s.hh) * 60 + uint64_t(s.mm)) * kMin;
    if (s.mode == 0) return now >= today ? today : today - kDay;
    uint64_t dow = (now / kDay + 1) % 7;               // 1601-01-01 為週一
    uint64_t back = (dow + 7 - uint64_t(s.weekday % 7)) % 7;
    uint64_t slot = today - back * kDay;
    if (slot > now) slot -= 7 * kDay;
    return slot;
}

uint64_t NextSlot(const Sched& s, uint64_t now) { return LatestSlot(s, now) + (s.mode == 0 ? kDay : 7 * kDay); }

bool SchedDue(const Sched& s, uint64_t now, uint64_t lastRun) { return lastRun < LatestSlot(s, now); }

wstring FmtLocal(uint64_t t) {
    if (t == 0) return L"（無）";
    FILETIME f = U64Ft(t); SYSTEMTIME st;
    if (!FileTimeToSystemTime(&f, &st)) return L"（無）";
    wchar_t b[40]; swprintf_s(b, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return b;
}

}   // namespace cb
