// 引擎測試（console）：結束碼 = 失敗數；全部通過會印出 ALL PASS (n/n)
// 所有檔案操作都在 %TEMP% 下的假環境中進行，不會碰到真實設定
#include "../src/engine.h"
#include "../src/settings.h"
#include "../src/task.h"
#include "../src/headless.h"
#include <thread>
#include <atomic>
#include <winioctl.h>
#include <cstdio>
#include <cstdlib>
#include <map>

using namespace cb;

static int g_pass = 0, g_fail = 0;
static const wchar_t* g_cur = L"";
#define CHECK(c) do { if (c) { ++g_pass; } else { ++g_fail; wprintf(L"  FAIL [%s] line %d: %S\n", g_cur, __LINE__, #c); } } while (0)

// ---------- 輔助 ----------
static wstring g_root;

static bool PutFile(const wstring& p, const std::string& c) {
    size_t cut = p.find_last_of(L'\\');
    if (cut != wstring::npos) MkDirs(p.substr(0, cut));
    HANDLE h = CreateFileW(LongPath(p).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; bool ok = c.empty() || WriteFile(h, c.data(), static_cast<DWORD>(c.size()), &w, nullptr);
    CloseHandle(h);
    return ok;
}
static std::string GetFile(const wstring& p) {
    vector<uint8_t> d; FILETIME m; DWORD e;
    if (!ReadStable(p, d, m, e)) return "<<missing>>";
    return std::string(d.begin(), d.end());
}
static bool Has(const wstring& p) { return GetFileAttributesW(LongPath(p).c_str()) != INVALID_FILE_ATTRIBUTES; }

struct Fake { Env env; wstring proj; };

static Fake MakeFake(const wstring& base, bool populate) {
    Fake f;
    f.env.home = base + L"\\home"; f.env.programFiles = base + L"\\pf"; f.env.programData = base + L"\\pd";
    f.env.systemRoot = base + L"\\sys"; f.env.appData = base + L"\\appdata"; f.env.localAppData = base + L"\\local";
    f.proj = base + L"\\proj";
    for (const wstring* d : {&f.env.home, &f.env.programFiles, &f.env.programData, &f.env.systemRoot, &f.env.appData, &f.env.localAppData}) MkDirs(*d);
    MkDirs(f.proj);
    if (!populate) return f;
    const wstring& H = f.env.home;
    PutFile(H + L"\\.claude\\settings.json", "{\"a\":1}");
    PutFile(H + L"\\.claude.json", "{\"acct\":\"x\"}");
    PutFile(H + L"\\.claude\\CLAUDE.md", "# claude");
    PutFile(H + L"\\.claude\\skills\\s1\\SKILL.md", "skill one");
    PutFile(H + L"\\.claude\\skills\\s1\\\x4e2d\x6587.md", "zh");
    PutFile(H + L"\\.claude\\agents\\a.md", "agent");
    PutFile(H + L"\\.gemini\\settings.json", "{}");
    PutFile(H + L"\\.gemini\\.env", "KEY=secret");
    PutFile(H + L"\\.gemini\\GEMINI.md", "gem");
    PutFile(H + L"\\.gemini\\antigravity\\skills\\x\\SKILL.md", "ag");
    PutFile(f.env.programFiles + L"\\ClaudeCode\\managed-settings.json", "{\"m\":1}");
    PutFile(f.env.programData + L"\\gemini-cli\\c.json", "{}");
    PutFile(f.env.appData + L"\\Code\\User\\settings.json", "{\"vs\":1}");
    PutFile(f.env.appData + L"\\Code\\User\\snippets\\a.code-snippets", "{}");
    PutFile(f.proj + L"\\CLAUDE.md", "proj claude");
    PutFile(f.proj + L"\\.mcp.json", "{}");
    PutFile(f.proj + L"\\.vscode\\mcp.json", "{\"servers\":{}}");
    PutFile(f.proj + L"\\.github\\copilot-instructions.md", "copilot");
    PutFile(f.proj + L"\\.claude\\keep.txt", "keep");
    PutFile(f.proj + L"\\.claude\\node_modules\\x\\y.js", "skipme");
    return f;
}

static Options MkOpt(const Fake& f, std::vector<wstring>* logs = nullptr) {
    Options o;
    o.projects = {f.proj};
    o.excludeDirs = {L"node_modules", L".git"};
    if (logs) o.onLog = [logs](const wstring& s) { logs->push_back(s); };
    return o;
}

static bool ManifestOf(const wstring& bak, Manifest& m) {
    wstring err;
    if (bak.size() > 4 && bak.substr(bak.size() - 4) == L".zip") {
        ZipReader z; DWORD e;
        if (!z.Open(bak, e)) return false;
        int i = z.Find(L"manifest.tsv"); vector<uint8_t> d;
        if (i < 0 || !z.Read(static_cast<size_t>(i), d, e)) return false;
        return ParseManifest(std::string(d.begin(), d.end()), m, err);
    }
    return ParseManifest(GetFile(bak + L"\\manifest.tsv"), m, err);
}
static bool InManifest(const Manifest& m, const wstring& arc) {
    for (const FileRec& f : m.files) if (CmpPath(f.arcRel, arc) == 0) return true;
    return false;
}
static bool NoLeftover(const wstring& dir, const wchar_t* pat) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((LongPath(dir) + L"\\" + pat).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return true;
    FindClose(h);
    return false;
}
// ---------- 單元測試 ----------
static void U1() {
    g_cur = L"U1";
    CHECK(IsSafeRelPath(L"home\\.claude\\a.json"));
    CHECK(IsSafeRelPath(L"home/.claude/a.json"));
    CHECK(!IsSafeRelPath(L""));
    CHECK(!IsSafeRelPath(L"\\a"));
    CHECK(!IsSafeRelPath(L"C:\\a"));
    CHECK(!IsSafeRelPath(L"a\\..\\b"));
    CHECK(!IsSafeRelPath(L"a\\.\\b"));
    CHECK(!IsSafeRelPath(L"a\\\\b"));
    CHECK(!IsSafeRelPath(L"a\\b "));
    CHECK(!IsSafeRelPath(L"a\\b."));
    CHECK(!IsSafeRelPath(L"a\\b\x01"));
    CHECK(!IsSafeRelPath(L"a\\b<c"));
    CHECK(!IsSafeRelPath(L"a\\b?c"));
    CHECK(!IsSafeRelPath(L"a\\b*c"));
    CHECK(!IsSafeRelPath(L"a\\NUL"));
    CHECK(!IsSafeRelPath(L"a\\con.txt"));
    CHECK(!IsSafeRelPath(L"a\\COM1"));
    CHECK(!IsSafeRelPath(L"a\\lpt9.x"));
    CHECK(IsSafeRelPath(L"a\\COM10"));
    CHECK(IsSafeRelPath(L"a\\.gemini\\.env"));
}

static void U2() {
    g_cur = L"U2";
    const char* s = "123456789";
    CHECK(Crc32(reinterpret_cast<const uint8_t*>(s), 9) == 0xCBF43926u);
    CHECK(Crc32(nullptr, 0) == 0);
    uint32_t a = Crc32(reinterpret_cast<const uint8_t*>(s), 4);
    CHECK(Crc32(reinterpret_cast<const uint8_t*>(s) + 4, 5, a) == 0xCBF43926u);
}

static void U3() {
    g_cur = L"U3";
    wstring p = g_root + L"\\u3.zip";
    DeleteFileW(p.c_str());
    DWORD e = 0; FILETIME now; GetSystemTimeAsFileTime(&now);
    vector<uint8_t> big(1024 * 1024);
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i * 31 + (i >> 8));
    {
        ZipWriter w;
        CHECK(w.Open(p, e));
        CHECK(w.Add(L"a\\b\\\x4e2d\x6587\x6a94.txt", reinterpret_cast<const uint8_t*>("hello"), 5, now, e));
        CHECK(w.Add(L"empty.bin", nullptr, 0, now, e));
        CHECK(w.Add(L"big.bin", big.data(), big.size(), now, e));
        CHECK(w.Close(e));
        ZipWriter w2;
        CHECK(!w2.Open(p, e));   // CREATE_NEW：已存在則失敗
    }
    ZipReader r;
    CHECK(r.Open(p, e));
    CHECK(r.Entries().size() == 3);
    int i = r.Find(L"A/B/\x4e2d\x6587\x6a94.TXT");
    CHECK(i >= 0);
    vector<uint8_t> d;
    CHECK(i >= 0 && r.Read(static_cast<size_t>(i), d, e) && std::string(d.begin(), d.end()) == "hello");
    CHECK(r.Entries()[0].name == L"a/b/\x4e2d\x6587\x6a94.txt");
    int j = r.Find(L"empty.bin");
    CHECK(j >= 0 && r.Read(static_cast<size_t>(j), d, e) && d.empty());
    int k = r.Find(L"big.bin");
    CHECK(k >= 0 && r.Read(static_cast<size_t>(k), d, e) && d == big);
    r.Close();
    // Abort 會刪除檔案
    wstring p2 = g_root + L"\\u3b.zip";
    { ZipWriter w; w.Open(p2, e); w.Add(L"x", nullptr, 0, now, e); w.Abort(); }
    CHECK(!Has(p2));
}

static void U4() {
    g_cur = L"U4";
    DWORD e = 0; FILETIME now; GetSystemTimeAsFileTime(&now);
    wstring p = g_root + L"\\u4.zip";
    DeleteFileW(p.c_str());
    { ZipWriter w; w.Open(p, e); w.Add(L"a.txt", reinterpret_cast<const uint8_t*>("0123456789"), 10, now, e); w.Close(e); }
    std::string raw = GetFile(p);
    ZipReader r;
    // 截斷
    PutFile(g_root + L"\\u4t.zip", raw.substr(0, raw.size() - 10));
    CHECK(!r.Open(g_root + L"\\u4t.zip", e) && e == kErrBadZip);
    // 垃圾
    PutFile(g_root + L"\\u4g.zip", std::string(500, 'x'));
    CHECK(!r.Open(g_root + L"\\u4g.zip", e) && e == kErrBadZip);
    // 資料位元被改 → CRC 錯
    std::string c = raw; c[30 + 5 + 2] ^= 0x55;
    PutFile(g_root + L"\\u4c.zip", c);
    vector<uint8_t> d;
    CHECK(r.Open(g_root + L"\\u4c.zip", e));
    CHECK(!r.Read(0, d, e) && e == kErrCrc);
    r.Close();
    // 重複名稱（不分大小寫）
    wstring pd = g_root + L"\\u4d.zip"; DeleteFileW(pd.c_str());
    { ZipWriter w; w.Open(pd, e); w.Add(L"a.txt", nullptr, 0, now, e); w.Add(L"A.TXT", nullptr, 0, now, e); w.Close(e); }
    CHECK(!r.Open(pd, e) && e == kErrBadZip);
    // 加密旗標（改 central directory flags bit0）
    std::string z = raw;
    size_t cd = z.find("PK\x01\x02");
    CHECK(cd != std::string::npos);
    if (cd != std::string::npos) { z[cd + 8] |= 1; PutFile(g_root + L"\\u4e.zip", z); CHECK(!r.Open(g_root + L"\\u4e.zip", e) && e == kErrBadZip); }
    // method != 0
    z = raw;
    if (cd != std::string::npos) { z[cd + 10] = 8; PutFile(g_root + L"\\u4m.zip", z); CHECK(!r.Open(g_root + L"\\u4m.zip", e) && e == kErrBadZip); }
    CHECK(!r.Open(g_root + L"\\nonexistent.zip", e) && e == ERROR_FILE_NOT_FOUND);
}

static void U5() {
    g_cur = L"U5";
    Manifest m; wstring err;
    m.created = L"2024-01-01 00:00:00"; m.computer = L"PC"; m.app = L"config-md_backup";
    Root r; r.prefix = L"home"; r.kind = RootKind::Home; r.abs = L"C:\\Users\\x"; m.roots.push_back(r);
    Root r2; r2.prefix = L"p01_a"; r2.kind = RootKind::Abs; r2.abs = L"D:\\a"; m.roots.push_back(r2);
    FileRec f; f.arcRel = L"home/.claude/\x4e2d.md"; f.size = 12; f.mtime = 133000000000000000ull; f.crc = 0xAB12CD34; m.files.push_back(f);
    std::string t = BuildManifest(m);
    CHECK(t.find("\r\n") != std::string::npos);
    CHECK(t.compare(0, 3, "\xEF\xBB\xBF") != 0);
    Manifest o;
    CHECK(ParseManifest(t, o, err));
    CHECK(o.roots.size() == 2 && o.files.size() == 1 && o.files[0].crc == 0xAB12CD34 && o.files[0].size == 12 && o.files[0].arcRel == f.arcRel);
    CHECK(o.roots[1].kind == RootKind::Abs && o.roots[1].abs == L"D:\\a");
    CHECK(!ParseManifest("cfgbak\t2\r\n", o, err));
    CHECK(!ParseManifest("hello\r\n", o, err));
    CHECK(!ParseManifest("", o, err));
    CHECK(!ParseManifest("\xEF\xBB\xBF" "cfgbak\t1\r\n", o, err));
    CHECK(!ParseManifest("cfgbak\t1\r\nfile\ta\t1x\t2\t00000000\r\n", o, err));
    CHECK(!ParseManifest("cfgbak\t1\r\nfile\ta\t1\t2\t0000000\r\n", o, err));
    CHECK(!ParseManifest("cfgbak\t1\r\nfile\ta\t1\t2\t0000000g\r\n", o, err));
    CHECK(!ParseManifest("cfgbak\t1\r\nfile\ta\t1\t2\r\n", o, err));
    CHECK(!ParseManifest("cfgbak\t1\r\nfile\ta\t99999999999999999999999\t2\t00000000\r\n", o, err));
    CHECK(!ParseManifest("cfgbak\t1\r\nroot\ta\tbad\tC:\\\r\n", o, err));
    CHECK(!ParseManifest("cfgbak\t1\r\nroot\ta\tabs\tC:\\x\r\nroot\tb\tabs\tc:\\X\r\n", o, err));   // 重疊
    CHECK(!ParseManifest("cfgbak\t1\r\nroot\ta\tabs\tC:\\x\r\nroot\tA\thome\tC:\\y\r\n", o, err));  // 前綴重複
    CHECK(!ParseManifest("cfgbak\t1\r\nzzz\t1\r\n", o, err));
    CHECK(ParseManifest("cfgbak\t1\n", o, err));
}

static void U7() {
    g_cur = L"U7";
    Fake f = MakeFake(g_root + L"\\u7", false);
    Options o; o.projects = {f.proj};
    SourceSet ss = BuildSources(f.env, o);
    int cnt[kGroupCount] = {};
    for (const Source& s : ss.sources) ++cnt[s.group];
    CHECK(cnt[kClaude] == 8);
    CHECK(cnt[kAntigravity] == 6);
    CHECK(cnt[kGeminiCli] == 3);
    CHECK(cnt[kVSCode] == 5);
    CHECK(cnt[kProject] == 11);
    bool okPrefix = true;
    for (const Source& s : ss.sources) okPrefix = okPrefix && s.arcRel.rfind(s.prefix + L"\\", 0) == 0;
    CHECK(okPrefix);
    bool foundAd = false, foundPrj = false;
    for (const Root& r : ss.roots) {
        if (r.prefix == L"appdata") foundAd = r.kind == RootKind::AppData && r.abs == f.env.appData;
        if (r.prefix == L"p01_proj") foundPrj = r.kind == RootKind::Abs;
    }
    CHECK(foundAd && foundPrj);
    Options o2; for (bool& g : o2.groups) g = false; o2.groups[kVSCode] = true;
    SourceSet s2 = BuildSources(f.env, o2);
    CHECK(s2.sources.size() == 5 && s2.roots.size() == 1);
    Options o3; o3.groups[kProject] = true;
    for (int i = 0; i < 120; ++i) o3.projects.push_back(f.proj);
    SourceSet s3 = BuildSources(f.env, o3);
    int pc = 0; for (const Source& s : s3.sources) if (s.group == kProject) ++pc;
    CHECK(pc == 99 * 11);
    CHECK(SanitizeName(L"a:b*c") == L"a_b_c");
    CHECK(SanitizeName(L"") == L"_");
    CHECK(SplitList(L" a ; b;;c ").size() == 3);
}

static void U8() {
    g_cur = L"U8";
    Fake f = MakeFake(g_root + L"\\u8", false);
    DetectHooks h; h.onPath = [](const wstring&) { return false; }; h.useRegistry = false;
    vector<Installed> v = DetectInstalled(f.env, h);
    CHECK(v.size() == kGroupCount);
    CHECK(!v[kClaude].installed && !v[kAntigravity].installed && !v[kGeminiCli].installed && !v[kVSCode].installed);
    CHECK(v[kClaude].checked.size() >= 4 && v[kGeminiCli].checked.size() >= 3 && v[kVSCode].checked.size() >= 4);
    {
        bool hasHome = false;
        for (const wstring& c : v[kClaude].checked) if (c == f.env.home + L"\\.claude") hasHome = true;
        CHECK(hasHome);
    }
    MkDirs(f.env.home + L"\\.claude");
    MkDirs(f.env.appData + L"\\Code\\User");
    MkDirs(f.env.home + L"\\.gemini\\antigravity");
    v = DetectInstalled(f.env, h);
    CHECK(v[kClaude].installed && !v[kClaude].evidence.empty());
    CHECK(v[kVSCode].installed && v[kAntigravity].installed);
    CHECK(!v[kGeminiCli].installed);
    h.onPath = [](const wstring& n) { return n == L"gemini.cmd"; };
    v = DetectInstalled(f.env, h);
    CHECK(v[kGeminiCli].installed && v[kGeminiCli].evidence.find(L"gemini.cmd") != wstring::npos);
    vector<Installed> real = DetectInstalled(RealEnv());   // 只確認不會當掉（唯讀）
    CHECK(real.size() == kGroupCount);
}

static void U9() {
    g_cur = L"U9";
    Fake f = MakeFake(g_root + L"\\u9", false);
    SevenZipHooks h;
    h.fileExists = [](const wstring&) { return false; };
    h.searchPath = [](const wstring&) { return wstring(); };
    h.regRead = [](const wchar_t*, const wchar_t*, wstring&) { return false; };
    SevenZipInfo r = DetectSevenZip(f.env, h);
    CHECK(!r.found && r.path.empty() && r.checked.size() >= 3);
    // 登錄（HKLM Path64）優先
    h.regRead = [](const wchar_t* hive, const wchar_t* val, wstring& out) {
        if (wcscmp(hive, L"HKLM") == 0 && wcscmp(val, L"Path64") == 0) { out = L"X:\\Reg\\7-Zip\\"; return true; }
        return false;
    };
    h.fileExists = [](const wstring& p) { return p == L"X:\\Reg\\7-Zip\\7z.exe" || p.find(L"\\pf\\7-Zip\\7z.exe") != wstring::npos; };
    r = DetectSevenZip(f.env, h);
    CHECK(r.found && r.path == L"X:\\Reg\\7-Zip\\7z.exe");
    // 無登錄 → %ProgramFiles%\\7-Zip
    h.useRegistry = false;
    r = DetectSevenZip(f.env, h);
    CHECK(r.found && r.path == f.env.programFiles + L"\\7-Zip\\7z.exe");
    // 再退到 PATH
    h.fileExists = [](const wstring&) { return false; };
    h.searchPath = [](const wstring& n) { return n == L"7z.exe" ? wstring(L"Y:\\bin\\7z.exe") : wstring(); };
    r = DetectSevenZip(f.env, h);
    CHECK(r.found && r.path == L"Y:\\bin\\7z.exe");
    SevenZipInfo real = DetectSevenZip(RealEnv());   // 只確認不會當掉（唯讀）
    (void)real;
}

// ---------- 整合測試 ----------
static wstring g_7z;   // 真實 7z.exe 路徑（找不到則為空；相關測試 SKIP）

static Report DoBackup(const Fake& f, const wstring& dest, bool sevenZip, std::vector<wstring>* logs = nullptr) {
    Options o = MkOpt(f, logs); o.sevenZipPath = g_7z;
    Report r = Backup(f.env, o, dest, sevenZip);
    if (r.fatal) wprintf(L"  (backup fatal: %zu chars)\n", r.message.size());
    return r;
}

static wstring g_zip, g_folder;
static Fake g_src;

static void I1() {
    g_cur = L"I1";
    std::vector<wstring> logs;
    Report r = DoBackup(g_src, g_root + L"\\dest1", false, &logs);
    CHECK(!r.fatal && r.ok >= 15 && r.failed == 0 && r.skipped > 0);
    CHECK(Has(r.outPath + L"\\manifest.tsv"));
    CHECK(NoLeftover(g_root + L"\\dest1", L"*.partial"));
    g_folder = r.outPath;
    Manifest m;
    CHECK(ManifestOf(r.outPath, m));
    CHECK(InManifest(m, L"home/.claude/settings.json") && InManifest(m, L"home/.claude.json"));
    CHECK(InManifest(m, L"home/.claude/skills/s1/\x4e2d\x6587.md"));
    CHECK(InManifest(m, L"programfiles/ClaudeCode/managed-settings.json"));
    CHECK(InManifest(m, L"programdata/gemini-cli/c.json"));
    CHECK(InManifest(m, L"appdata/Code/User/settings.json") && InManifest(m, L"appdata/Code/User/snippets/a.code-snippets"));
    CHECK(InManifest(m, L"p01_proj/.vscode/mcp.json") && InManifest(m, L"p01_proj/.github/copilot-instructions.md"));
    CHECK(GetFile(r.outPath + L"\\home\\.gemini\\.env") == "KEY=secret");
    bool sawSummary = false;
    for (auto& l : logs) if (l.find(L"成功 ") != wstring::npos && l.find(L"[Claude]") == 0) sawSummary = true;
    CHECK(sawSummary);
    // 未勾選的群組不備份
    Options o = MkOpt(g_src); for (bool& g : o.groups) g = false; o.groups[kVSCode] = true;
    Report r2 = Backup(g_src.env, o, g_root + L"\\dest1b", false);
    if (r2.fatal) wprintf(L"  (fatal: %s)\n", r2.message.c_str());
    Manifest m2; CHECK(ManifestOf(r2.outPath, m2) && m2.files.size() == 2);
}

// 由資料夾格式備份產生舊版 .zip（只用於 legacy 與惡意封存測試；ZIP 建立已從 Backup 移除）
static bool MakeLegacyZip(const wstring& folder, const wstring& zipPath) {
    Manifest m;
    if (!ManifestOf(folder, m)) return false;
    DeleteFileW(zipPath.c_str());
    ZipWriter w; DWORD e; FILETIME now; GetSystemTimeAsFileTime(&now);
    if (!w.Open(zipPath, e)) return false;
    for (const FileRec& fr : m.files) {
        wstring rel = fr.arcRel; for (auto& c : rel) if (c == L'/') c = L'\\';
        vector<uint8_t> d; FILETIME mt; DWORD er;
        if (!ReadStable(folder + L"\\" + rel, d, mt, er)) return false;
        if (!w.Add(rel, d.data(), d.size(), mt, e)) return false;
    }
    vector<uint8_t> d; FILETIME mt; DWORD er;
    if (!ReadStable(folder + L"\\manifest.tsv", d, mt, er)) return false;
    return w.Add(L"manifest.tsv", d.data(), d.size(), now, e) && w.Close(e);
}

static void I2() {
    g_cur = L"I2";
    // 舊版 zip（唯讀相容）
    g_zip = g_root + L"\\legacy.zip";
    CHECK(MakeLegacyZip(g_folder, g_zip));
    ZipReader z; DWORD e;
    CHECK(z.Open(g_zip, e));
    int i = z.Find(L"home/.claude/settings.json"); vector<uint8_t> d;
    CHECK(i >= 0 && z.Read(static_cast<size_t>(i), d, e) && std::string(d.begin(), d.end()) == "{\"a\":1}");
    CHECK(z.Find(L"manifest.tsv") >= 0);
    z.Close();
    // 7z 不可用（指定不存在的 7z.exe）：清楚失敗、不崩潰、無殘留；資料夾格式不受影響
    {
        std::vector<wstring> logs;
        Options o = MkOpt(g_src, &logs); o.sevenZipPath = g_root + L"\\no\\7z.exe";
        Report r0 = Backup(g_src.env, o, g_root + L"\\dest2_no7z", true);
        CHECK(r0.fatal && r0.message.find(L"7z") != wstring::npos);
        bool logged = false; for (auto& l : logs) if (l.find(L"7z.exe") != wstring::npos && l.find(L"winget") != wstring::npos) logged = true;
        CHECK(logged);
        CHECK(NoLeftover(g_root + L"\\dest2_no7z", L"cfgbak_*"));
        Report rf = DoBackup(g_src, g_root + L"\\dest2_no7z", false);
        CHECK(!rf.fatal && rf.failed == 0);
    }
    if (g_7z.empty()) { wprintf(L"  SKIP I2 7z roundtrip (找不到 7z.exe)\n"); ++g_pass; return; }
    Report r = DoBackup(g_src, g_root + L"\\dest2", true);
    CHECK(!r.fatal && r.ok >= 15 && r.failed == 0);
    CHECK(r.outPath.size() > 3 && r.outPath.substr(r.outPath.size() - 3) == L".7z");
    CHECK(NoLeftover(g_root + L"\\dest2", L"*.partial"));
    wstring alt = g_root + L"\\alt7z";
    RestorePlan pl = PlanRestore(r.outPath, g_src.env, alt);
    CHECK(pl.valid && pl.is7z && !pl.stageDir.empty() && Has(pl.stageDir) && pl.rejected.empty() && pl.items.size() == static_cast<size_t>(r.ok));
    wstring stage = pl.stageDir;
    Report rr = ExecuteRestore(pl, MkOpt(g_src));
    CHECK(!rr.fatal && rr.failed == 0 && rr.ok == r.ok);
    CHECK(!Has(stage));                                   // 暫存解壓縮資料夾已刪除
    CHECK(GetFile(alt + L"\\home\\.claude\\settings.json") == "{\"a\":1}");
    CHECK(GetFile(alt + L"\\home\\.claude\\skills\\s1\\\x4e2d\x6587.md") == "zh");
    CHECK(GetFile(alt + L"\\home\\.gemini\\.env") == "KEY=secret");
    CHECK(NoLeftover(g_root + L"\\dest2", L".cfgbak_extract_*"));
    // 不執行時以 DiscardPlan 清除
    RestorePlan p2 = PlanRestore(r.outPath, g_src.env, alt);
    CHECK(p2.valid && Has(p2.stageDir));
    wstring st2 = p2.stageDir;
    DiscardPlan(p2);
    CHECK(!Has(st2));
    // 損毀的 .7z：計畫無效、暫存資料夾已清除
    PutFile(g_root + L"\\dest2\\cfgbak_20200101_000000.7z", "this is not a 7z archive");
    RestorePlan pb = PlanRestore(g_root + L"\\dest2\\cfgbak_20200101_000000.7z", g_src.env, alt);
    CHECK(!pb.valid && !pb.error.empty());
    CHECK(NoLeftover(g_root + L"\\dest2", L".cfgbak_extract_*"));
    vector<BackupInfo> bl = ListBackups(g_root + L"\\dest2");
    int n7 = 0; for (auto& b : bl) if (b.kind == BackupKind::SevenZip) ++n7;
    CHECK(n7 == 2);
}

static void I3() {
    g_cur = L"I3";
    // 還原到指定資料夾，逐位元組比對
    wstring alt = g_root + L"\\alt";
    RestorePlan pl = PlanRestore(g_zip, g_src.env, alt);
    CHECK(pl.valid && pl.rejected.empty() && pl.items.size() >= 15 && pl.overwrite == 0);
    Report r = ExecuteRestore(pl, MkOpt(g_src));
    CHECK(!r.fatal && r.failed == 0 && r.ok == static_cast<int>(pl.items.size()));
    CHECK(GetFile(alt + L"\\home\\.claude\\settings.json") == GetFile(g_src.env.home + L"\\.claude\\settings.json"));
    CHECK(GetFile(alt + L"\\home\\.gemini\\.env") == "KEY=secret");
    CHECK(GetFile(alt + L"\\appdata\\Code\\User\\settings.json") == "{\"vs\":1}");
    CHECK(GetFile(alt + L"\\p01_proj\\.vscode\\mcp.json") == "{\"servers\":{}}");
    CHECK(GetFile(alt + L"\\home\\.claude\\skills\\s1\\\x4e2d\x6587.md") == "zh");
    CHECK(r.renamed == 0 && NoLeftover(alt + L"\\home\\.claude", L"*.bak_*"));   // 沒有既有檔案就沒有更名
    // 資料夾格式同樣可還原
    RestorePlan pf = PlanRestore(g_folder, g_src.env, g_root + L"\\alt2");
    CHECK(pf.valid && pf.items.size() == pl.items.size());
    Report rf = ExecuteRestore(pf, MkOpt(g_src));
    CHECK(rf.failed == 0 && GetFile(g_root + L"\\alt2\\home\\.claude.json") == "{\"acct\":\"x\"}");
    // 還原到「另一個 home」（原始位置語意，使用另一組假環境）
    Fake f2 = MakeFake(g_root + L"\\other", false);
    RestorePlan p2 = PlanRestore(g_zip, f2.env, L"");
    CHECK(p2.valid && p2.overwrite >= 1);   // 專案（Abs）根目錄指向原專案，已存在
    int abs = 0;
    for (const RestoreItem& it : p2.items) if (it.base == g_src.proj) ++abs;
    CHECK(abs == 5);
    CHECK(p2.needAdmin);
}

static void I4() {
    g_cur = L"I4";
    Fake f2 = MakeFake(g_root + L"\\ow", false);
    RestorePlan p = PlanRestore(g_zip, f2.env, g_root + L"\\owalt");
    ExecuteRestore(p, MkOpt(g_src));
    // 使用者之後改了檔案（並設定可辨識的修改時間）
    wstring dir = g_root + L"\\owalt\\home\\.claude";
    wstring tgt = dir + L"\\settings.json";
    PutFile(tgt, "MODIFIED");
    PutFile(g_root + L"\\owalt\\home\\.claude.json", "MODIFIED2");
    FILETIME odd; { SYSTEMTIME st{}; st.wYear = 2020; st.wMonth = 5; st.wDay = 6; st.wHour = 7; SystemTimeToFileTime(&st, &odd); }
    {
        HANDLE h = CreateFileW(LongPath(tgt).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        SetFileTime(h, nullptr, nullptr, &odd); CloseHandle(h);
    }
    RestorePlan p2 = PlanRestore(g_zip, f2.env, g_root + L"\\owalt");
    CHECK(p2.valid && p2.overwrite == static_cast<int>(p2.items.size()));
    std::vector<wstring> logs;
    Report r = ExecuteRestore(p2, MkOpt(g_src, &logs));
    CHECK(!r.fatal && r.failed == 0 && r.renamed == static_cast<int>(p2.items.size()));
    CHECK(GetFile(tgt) == "{\"a\":1}");
    // 原檔改名為 settings.json.bak_YYYYMMDD_HHMMSS，內容與修改時間保留
    WIN32_FIND_DATAW fd; wstring bak;
    HANDLE fh = FindFirstFileW((LongPath(dir) + L"\\settings.json.bak_*").c_str(), &fd);
    CHECK(fh != INVALID_HANDLE_VALUE);
    if (fh != INVALID_HANDLE_VALUE) {
        bak = dir + L"\\" + fd.cFileName;
        CHECK(wcslen(fd.cFileName) == wcslen(L"settings.json.bak_20200101_000000"));
        CHECK(fd.ftLastWriteTime.dwLowDateTime == odd.dwLowDateTime && fd.ftLastWriteTime.dwHighDateTime == odd.dwHighDateTime);
        CHECK(!FindNextFileW(fh, &fd));
        FindClose(fh);
    }
    CHECK(GetFile(bak) == "MODIFIED");
    CHECK(!NoLeftover(g_root + L"\\owalt\\home", L".claude.json.bak_*"));
    bool sawLog = false; for (auto& l : logs) if (l.find(L"已將原檔更名為 settings.json.bak_") != wstring::npos) sawLog = true;
    CHECK(sawLog);
    // 同一秒再次還原：.bak 名稱重複 → 加 _1、_2…，不覆蓋先前的備份
    PutFile(tgt, "MODIFIED3");
    RestorePlan p3 = PlanRestore(g_zip, f2.env, g_root + L"\\owalt");
    Report r3 = ExecuteRestore(p3, MkOpt(g_src));
    CHECK(!r3.fatal && r3.failed == 0);
    CHECK(GetFile(bak) == "MODIFIED");
    int baks = 0;
    fh = FindFirstFileW((LongPath(dir) + L"\\settings.json.bak_*").c_str(), &fd);
    if (fh != INVALID_HANDLE_VALUE) { do ++baks; while (FindNextFileW(fh, &fd)); FindClose(fh); }
    CHECK(baks == 2);
    // 不再有快照
    CHECK(NoLeftover(g_root + L"\\ow", L"cfgbak_prerestore_*"));
    vector<BackupInfo> bl = ListBackups(g_root + L"\\owalt");
    CHECK(bl.empty());
    // .bak_ 檔案不影響之後的備份／還原計畫
    RestorePlan p4 = PlanRestore(g_zip, f2.env, g_root + L"\\owalt");
    CHECK(p4.valid && p4.rejected.empty());
}

static void I5() {
    g_cur = L"I5";
    // 來源被獨占鎖定 → 該檔失敗，其餘成功，目的地無殘留
    Fake f = MakeFake(g_root + L"\\lk", true);
    wstring locked = f.env.home + L"\\.claude\\settings.json";
    HANDLE h = CreateFileW(LongPath(locked).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    Report r = DoBackup(f, g_root + L"\\lkdest", false);
    CloseHandle(h);
    CHECK(!r.fatal && r.failed == 1 && r.ok >= 10);
    CHECK(NoLeftover(g_root + L"\\lkdest", L"*.partial"));
    Manifest m; CHECK(ManifestOf(r.outPath, m) && !InManifest(m, L"home/.claude/settings.json"));
    // 目標可讀但無法被取代（未允許 DELETE 共用）→ 還原該檔失敗、不留暫存檔、原內容不變
    Fake f2 = MakeFake(g_root + L"\\lk2", false);
    RestorePlan p = PlanRestore(g_zip, f2.env, g_root + L"\\lk2alt");
    ExecuteRestore(p, MkOpt(g_src));
    wstring tgt = g_root + L"\\lk2alt\\home\\.claude\\settings.json";
    PutFile(tgt, "KEEP");
    RestorePlan p2 = PlanRestore(g_zip, f2.env, g_root + L"\\lk2alt");
    HANDLE h2 = CreateFileW(LongPath(tgt).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Report r2 = ExecuteRestore(p2, MkOpt(g_src));
    CloseHandle(h2);
    CHECK(!r2.fatal && r2.failed == 1);
    CHECK(GetFile(tgt) == "KEEP");
    CHECK(NoLeftover(g_root + L"\\lk2alt\\home\\.claude", L"*.cfgbak-tmp-*"));
    // 目標被獨占鎖定 → 原檔無法更名 → 該檔標為失敗、不寫入，其餘檔案照常還原
    PutFile(tgt, "KEEP2");
    RestorePlan p3 = PlanRestore(g_zip, f2.env, g_root + L"\\lk2alt");
    HANDLE h3 = CreateFileW(LongPath(tgt).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Report r3 = ExecuteRestore(p3, MkOpt(g_src));
    CloseHandle(h3);
    CHECK(!r3.fatal && r3.failed == 1 && r3.ok == static_cast<int>(p3.items.size()) - 1);
    CHECK(GetFile(g_root + L"\\lk2alt\\home\\.claude\\CLAUDE.md") == "# claude");
    CHECK(GetFile(tgt) == "KEEP2");
    CHECK(NoLeftover(g_root + L"\\lk2alt\\home\\.claude", L"*.cfgbak-tmp-*"));
}

static void I6() {
    g_cur = L"I6";
    Fake f = MakeFake(g_root + L"\\wr", true);
    wstring p = f.env.home + L"\\.claude\\settings.json";
    HANDLE h = CreateFileW(LongPath(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    Report r = DoBackup(f, g_root + L"\\wrdest", false);
    CloseHandle(h);
    CHECK(!r.fatal && r.failed == 0);
    Manifest m; CHECK(ManifestOf(r.outPath, m) && InManifest(m, L"home/.claude/settings.json"));
}

static void I7() {
    g_cur = L"I7";
    Fake f = MakeFake(g_root + L"\\lp", true);
    wstring deep = f.proj + L"\\.claude";
    for (int i = 0; i < 12; ++i) deep += L"\\dir_with_a_long_name_" + std::to_wstring(i);
    CHECK(deep.size() > 260);
    CHECK(PutFile(deep + L"\\deep.txt", "deepdata"));
    Report r = DoBackup(f, g_root + L"\\lpdest", false);
    CHECK(!r.fatal && r.failed == 0);
    wstring rel = deep.substr(f.proj.size() + 1);
    CHECK(GetFile(r.outPath + L"\\p01_proj\\" + rel + L"\\deep.txt") == "deepdata");
    RestorePlan pl = PlanRestore(r.outPath, f.env, g_root + L"\\lpalt");
    CHECK(pl.valid && pl.rejected.empty());
    Report rr = ExecuteRestore(pl, MkOpt(f));
    CHECK(rr.failed == 0 && GetFile(g_root + L"\\lpalt\\p01_proj\\" + rel + L"\\deep.txt") == "deepdata");
}

static void I8() {
    g_cur = L"I8";
    Fake f = MakeFake(g_root + L"\\jn", true);
    wstring tdir = g_root + L"\\jn_target";
    PutFile(tdir + L"\\via_junction.txt", "j1");
    wstring link = f.env.home + L"\\.claude\\agents";
    RmTree(link);   // 改成連到外部目錄的 junction（頂層連結要跟入）
    std::wstring cmd = L"cmd /c mklink /J \"" + link + L"\" \"" + tdir + L"\" >nul 2>nul";
    int rc = _wsystem(cmd.c_str());
    if (rc != 0 || !Has(link)) { wprintf(L"  SKIP I8 (mklink /J 失敗)\n"); ++g_pass; return; }
    // 內層 junction 應略過
    wstring inner = f.env.home + L"\\.claude\\skills\\lnk";
    PutFile(g_root + L"\\jn_other\\secret.txt", "no");
    std::wstring cmd2 = L"cmd /c mklink /J \"" + inner + L"\" \"" + g_root + L"\\jn_other\" >nul 2>nul";
    _wsystem(cmd2.c_str());
    Report r = DoBackup(f, g_root + L"\\jndest", false);
    Manifest m; CHECK(ManifestOf(r.outPath, m));
    CHECK(InManifest(m, L"home/.claude/agents/via_junction.txt"));
    CHECK(!InManifest(m, L"home/.claude/skills/lnk/secret.txt"));
    RmTree(g_root + L"\\jndest");
    CHECK(Has(g_root + L"\\jn_other\\secret.txt"));   // RmTree 不會跟入連結刪除目標
    RmTree(inner); RmTree(link);
    CHECK(Has(tdir + L"\\via_junction.txt"));
}

static void I9() {
    g_cur = L"I9";
    Manifest m;
    CHECK(ManifestOf(g_folder, m));
    CHECK(InManifest(m, L"p01_proj/.claude/keep.txt"));
    CHECK(!InManifest(m, L"p01_proj/.claude/node_modules/x/y.js"));
    CHECK(!Has(g_folder + L"\\p01_proj\\.claude\\node_modules"));
}

static void I10() {
    g_cur = L"I10";
    wstring d = g_root + L"\\prune";
    for (const wchar_t* n : {L"cfgbak_20240101_000001", L"cfgbak_20240101_000002", L"cfgbak_20240101_000003", L"cfgbak_20240101_000003_1",
                             L"cfgbak_prerestore_20200101_000000", L"cfgbak_20240101_000009.partial", L"cfgbak_x", L"other"})
        MkDirs(d + L"\\" + n);
    PutFile(d + L"\\cfgbak_20230101_000000.7z", "7zdata");
    PutFile(d + L"\\cfgbak_20220101_000000.zip", "zipdata");
    PutFile(d + L"\\cfgbak_20240101_000011.7z.partial", "p7");
    PutFile(d + L"\\cfgbak_20240101_000010.zip.partial", "p");
    CHECK(PruneOld(d, 0) == 0);
    CHECK(PruneOld(d, 2) == 4);
    CHECK(Has(d + L"\\cfgbak_20240101_000003_1") && Has(d + L"\\cfgbak_20240101_000003"));
    CHECK(!Has(d + L"\\cfgbak_20240101_000002") && !Has(d + L"\\cfgbak_20240101_000001") && !Has(d + L"\\cfgbak_20230101_000000.7z") && !Has(d + L"\\cfgbak_20220101_000000.zip"));
    CHECK(Has(d + L"\\cfgbak_prerestore_20200101_000000") && Has(d + L"\\cfgbak_20240101_000009.partial") && Has(d + L"\\cfgbak_x") && Has(d + L"\\other"));
    CHECK(Has(d + L"\\cfgbak_20240101_000010.zip.partial") && Has(d + L"\\cfgbak_20240101_000011.7z.partial"));
}

static void I11() {
    g_cur = L"I11";
    std::atomic<bool> c(true);
    Options o = MkOpt(g_src); o.cancel = &c;
    Report r = Backup(g_src.env, o, g_root + L"\\cdest", false);
    CHECK(r.cancelled && r.ok == 0);
    CHECK(NoLeftover(g_root + L"\\cdest", L"cfgbak_*"));
    // 中途取消
    std::atomic<bool> c2(false);
    Options o2 = MkOpt(g_src); o2.cancel = &c2;
    o2.onProgress = [&c2](int, int) { c2 = true; };
    o2.sevenZipPath = g_7z;
    Report r2 = Backup(g_src.env, o2, g_root + L"\\cdest2", !g_7z.empty());
    CHECK(r2.cancelled);
    CHECK(NoLeftover(g_root + L"\\cdest2", L"cfgbak_*"));
}

static void I12() {
    g_cur = L"I12";
    Report r = Backup(g_src.env, MkOpt(g_src), g_src.env.home + L"\\.claude\\skills\\bk", false);
    CHECK(r.fatal);
    CHECK(!Has(g_src.env.home + L"\\.claude\\skills\\bk"));
    Report r2 = Backup(g_src.env, MkOpt(g_src), g_src.proj + L"\\.claude", false);
    CHECK(r2.fatal);
    Report r3 = Backup(g_src.env, MkOpt(g_src), L"relative\\dir", true);
    CHECK(r3.fatal);
}

static void I13() {
    g_cur = L"I13";
    Fake f = MakeFake(g_root + L"\\mal", false);
    wstring out = g_root + L"\\mal_out";
    struct F { std::string name, data; };
    vector<F> files = {
        {"home/../../evil1.txt", "x"}, {"home/evil2.txt", "x"}, {"home/.claude/a:b", "x"}, {"home/.claude/ok.txt", "okdata"},
        {"r1/.claude/x", "x"}, {"r2/.claude/y", "y"}, {"r3/.claude/z", "z"}, {"ghost/.claude/z", "z"},
        {"home/.claude/../../evil3.txt", "x"}, {"home//.claude/q", "q"}, {"pf_bad/ClaudeCode/x", "x"}};
    wstring man = L"cfgbak\t1\r\ncreated\tx\r\ncomputer\tx\r\napp\tx\r\nroot\thome\thome\tC:\\Users\\x\r\n";
    man += L"root\tr1\tabs\t\\\\?\\C:\\evil\r\n";
    man += L"root\tr2\tabs\t" + f.env.systemRoot + L"\\inside\r\n";
    man += L"root\tr3\tabs\t" + g_root + L"\\mal\\..\\mal_out\r\n";
    man += L"root\tpf_bad\tprogramfiles\tC:\\x\r\n";
    for (const F& x : files) {
        wchar_t c[16]; swprintf_s(c, L"%08x", Crc32(reinterpret_cast<const uint8_t*>(x.data.data()), x.data.size()));
        man += L"file\t" + Utf8ToW(x.name) + L"\t" + std::to_wstring(x.data.size()) + L"\t1\t" + c + L"\r\n";
    }
    wstring zp = g_root + L"\\mal.zip"; DeleteFileW(zp.c_str());
    DWORD e; FILETIME now; GetSystemTimeAsFileTime(&now);
    ZipWriter w; CHECK(w.Open(zp, e));
    for (const F& x : files) w.Add(Utf8ToW(x.name), reinterpret_cast<const uint8_t*>(x.data.data()), x.data.size(), now, e);
    std::string m8 = WToUtf8(man);
    w.Add(L"manifest.tsv", reinterpret_cast<const uint8_t*>(m8.data()), m8.size(), now, e);
    CHECK(w.Close(e));
    RestorePlan pl = PlanRestore(zp, f.env, L"");
    CHECK(pl.valid);
    CHECK(pl.items.size() == 2);    // 只有 home/.claude/ok.txt 與 pf_bad/ClaudeCode/x（合法的 programfiles 根）
    bool okFound = false, evil = false;
    for (const RestoreItem& it : pl.items) {
        if (it.arcRel == L"home\\.claude\\ok.txt") okFound = true;
        if (it.target.find(L"..") != wstring::npos) evil = true;
    }
    CHECK(okFound && !evil);
    CHECK(pl.rejected.size() >= 9);
    // 只執行 ok.txt 以外的危險項目都被拒；執行後確認沒有任何檔案寫到界外
    ExecuteRestore(pl, MkOpt(f));
    CHECK(!Has(g_root + L"\\evil1.txt") && !Has(g_root + L"\\evil3.txt") && !Has(g_root + L"\\mal_out\\.claude\\z"));
    CHECK(!Has(f.env.systemRoot + L"\\inside") && !Has(L"C:\\evil"));
    CHECK(!Has(g_root + L"\\home\\evil2.txt"));
    // 以 altDir 還原：全部限制在 altDir 內
    RestorePlan pa = PlanRestore(zp, f.env, g_root + L"\\mal_alt");
    CHECK(pa.valid);
    for (const RestoreItem& it : pa.items) CHECK(IsUnder(it.target, g_root + L"\\mal_alt"));
    // 損毀的 manifest
    wstring zp2 = g_root + L"\\mal2.zip"; DeleteFileW(zp2.c_str());
    ZipWriter w2; w2.Open(zp2, e);
    w2.Add(L"manifest.tsv", reinterpret_cast<const uint8_t*>("garbage"), 7, now, e); w2.Close(e);
    CHECK(!PlanRestore(zp2, f.env, L"").valid);
    CHECK(!PlanRestore(g_root + L"\\no_such.zip", f.env, L"").valid);
}

static void I14() {
    g_cur = L"I14";
    Fake f = MakeFake(g_root + L"\\bg", true);
    wstring big = f.proj + L"\\.claude\\big.bin";
    HANDLE h = CreateFileW(LongPath(big).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    DWORD br = 0;
    DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &br, nullptr);
    LARGE_INTEGER li; li.QuadPart = 257ll * 1024 * 1024;
    SetFilePointerEx(h, li, nullptr, FILE_BEGIN); SetEndOfFile(h);
    CloseHandle(h);
    Report r = DoBackup(f, g_root + L"\\bgdest", false);
    CHECK(!r.fatal && r.failed == 0 && r.skipped >= 1);
    Manifest m; CHECK(ManifestOf(r.outPath, m) && !InManifest(m, L"p01_proj/.claude/big.bin") && InManifest(m, L"p01_proj/.claude/keep.txt"));
    DeleteFileW(LongPath(big).c_str());
}

static void I15() {
    g_cur = L"I15";
    // 還原基底內的 junction 指向外部目錄：項目須被拒絕，外部不得被寫入
    wstring alt = g_root + L"\\rj_alt", outside = g_root + L"\\rj_out";
    MkDirs(alt + L"\\home"); MkDirs(outside);
    wstring link = alt + L"\\home\\.claude";
    std::wstring cmd = L"cmd /c mklink /J \"" + link + L"\" \"" + outside + L"\" >nul 2>nul";
    int rc = _wsystem(cmd.c_str());
    if (rc != 0 || !Has(link)) { wprintf(L"  SKIP I15 (mklink /J 失敗)\n"); ++g_pass; return; }
    RestorePlan pl = PlanRestore(g_zip, g_src.env, alt);
    CHECK(pl.valid && !pl.rejected.empty());
    bool underLink = false;
    for (const RestoreItem& it : pl.items) if (IsUnder(it.target, link)) underLink = true;
    CHECK(!underLink);
    CHECK(pl.items.size() >= 1);   // .claude.json 等不經過連結的項目仍可還原
    Report r = ExecuteRestore(pl, MkOpt(g_src));
    CHECK(!Has(outside + L"\\settings.json") && !Has(outside + L"\\CLAUDE.md") && !Has(outside + L"\\agents") && NoLeftover(outside, L"*.cfgbak-tmp-*"));
    // 計畫建立後才換成 junction（TOCTOU）：寫入時必須再次拒絕
    RmTree(link);
    RestorePlan p2 = PlanRestore(g_zip, g_src.env, alt);
    CHECK(p2.valid && p2.rejected.empty());
    RmTree(link);
    _wsystem(cmd.c_str());
    if (Has(link)) {
        Report r2 = ExecuteRestore(p2, MkOpt(g_src));
        CHECK(r2.failed > 0);
        CHECK(!Has(outside + L"\\settings.json") && !Has(outside + L"\\CLAUDE.md"));
    }
    RmTree(link);
    (void)r;
}

static void I16() {
    g_cur = L"I16";
    Fake f = MakeFake(g_root + L"\\bk", true);
    PutFile(f.env.home + L"\\.claude\\skills\\s1\\SKILL.md.bak_20240102_030405", "old");
    PutFile(f.env.home + L"\\.claude\\skills\\s1\\SKILL.md.bak_20240102_030405_1", "old1");
    PutFile(f.env.home + L"\\.claude\\skills\\s1\\notes.bak_x", "keep me");
    Report r = DoBackup(f, g_root + L"\\bkdest", false);
    Manifest m; CHECK(ManifestOf(r.outPath, m));
    CHECK(InManifest(m, L"home/.claude/skills/s1/SKILL.md") && InManifest(m, L"home/.claude/skills/s1/notes.bak_x"));
    CHECK(!InManifest(m, L"home/.claude/skills/s1/SKILL.md.bak_20240102_030405") && !InManifest(m, L"home/.claude/skills/s1/SKILL.md.bak_20240102_030405_1"));
}


// ---------- 設定檔（XML） ----------
static Settings Defaults() { Settings s; s.dest = L"C:\\default"; return s; }

static void S1() {   // 特殊字元往返
    g_cur = L"S1";
    Settings a = Defaults();
    a.dest = L"D:\\備份 & <測試> \"q\" 'a'"; a.keep = 12; a.sevenZip = false; a.haveGroups = true;
    a.groups[0] = false; a.groups[3] = false; a.exclude = L"node_modules;a&b;中文";
    a.projects = { L"C:\\專案\\a&b<c>", L"D:\\x \"y\" 'z'", L"E:\\plain" };
    a.sched.mode = 1; a.sched.weekday = 6; a.sched.hh = 23; a.sched.mm = 59;
    std::string x = BuildSettingsXml(a);
    CHECK(x.compare(0, 5, "<?xml") == 0 && x.find("encoding=\"utf-8\"") != std::string::npos);
    Settings b = Defaults();
    CHECK(ParseSettingsXml(x, b));
    CHECK(b.dest == a.dest && b.keep == 12 && !b.sevenZip && b.haveGroups && !b.groups[0] && b.groups[1] && b.groups[2] && !b.groups[3] && b.groups[4]);
    CHECK(b.exclude == a.exclude && b.projects == a.projects);
    CHECK(b.sched.mode == 1 && b.sched.weekday == 6 && b.sched.hh == 23 && b.sched.mm == 59);
    CHECK(x.find("enabled") == std::string::npos && x.find("last=") == std::string::npos);   // 不再寫入舊的 enabled／last 屬性
    // 檔案往返（原子寫入）
    wstring p = g_root + L"\\set\\config-md_backup.xml"; MkDirs(g_root + L"\\set");
    DWORD e = 0; CHECK(SaveSettings(p, a, e)); CHECK(!Has(p + L".tmp"));
    { WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((g_root + L"\\set\\*.ini*").c_str(), &fd); CHECK(h == INVALID_HANDLE_VALUE); if (h != INVALID_HANDLE_VALUE) FindClose(h); }   // 存檔不產生 .ini
    Settings c = Defaults(); CHECK(LoadSettings(p, L"", c, nullptr) == LoadResult::Ok && c.dest == a.dest && c.projects == a.projects);
}
static void S2() {   // 缺少元素 → 預設值；未知元素／屬性忽略
    g_cur = L"S2";
    Settings s = Defaults();
    CHECK(ParseSettingsXml("<config version=\"1\"/>", s));
    Settings d = Defaults();
    CHECK(s.dest == d.dest && s.keep == 0 && s.sevenZip && !s.haveGroups && s.projects.empty() && s.exclude == d.exclude && s.sched.hh == 2);
    Settings t = Defaults();
    CHECK(ParseSettingsXml("<config><zzz a='1'><y/></zzz><backup foo='bar' keep='5'><unknown/><groups claude='0' extra='1'/></backup><schedule hour='7' x='y' enabled='1' last='123'/></config>", t));   // 舊屬性 enabled／last 被忽略
    CHECK(t.keep == 5 && t.haveGroups && !t.groups[0] && t.groups[1] && t.sched.hh == 7 && t.dest == d.dest);
    Settings u = Defaults();
    CHECK(ParseSettingsXml("<config><backup><exclude/></backup></config>", u) && u.exclude.empty());   // 明確空白 = 不排除
}
static void S3() {   // 格式錯誤 → 失敗且不變；LoadSettings 回傳 Bad 並保留 .bad
    g_cur = L"S3";
    const char* bad[] = { "", "not xml", "<config><backup>", "<config></backup></config>", "<other/>", "<config><backup dest='x'></config>", "\xff\xfe\x01garbage", "<config a='1' a='2'/>" };
    for (const char* b : bad) { Settings s = Defaults(); CHECK(!ParseSettingsXml(b, s)); CHECK(s.dest == L"C:\\default" && s.keep == 0); }
    wstring dir = g_root + L"\\bad"; MkDirs(dir);
    wstring p = dir + L"\\config-md_backup.xml"; PutFile(p, "<config><backup keep='3'>");
    Settings s = Defaults(); wstring logged;
    LoadResult r = LoadSettings(p, L"", s, [&](const wstring& m) { logged = m; });
    CHECK(r == LoadResult::Bad && s.dest == L"C:\\default" && s.keep == 0);
    CHECK(Has(p + L".bad") && GetFile(p + L".bad") == "<config><backup keep='3'>");
    CHECK(logged == L"設定檔格式錯誤，已使用預設值");
}
static void S4() {   // DTD／實體炸彈拒絕
    g_cur = L"S4";
    std::string bomb = "<?xml version=\"1.0\"?><!DOCTYPE lolz [<!ENTITY a \"aaaaaaaaaa\"><!ENTITY b \"&a;&a;&a;&a;&a;&a;&a;&a;&a;&a;\"><!ENTITY c \"&b;&b;&b;&b;&b;&b;&b;&b;&b;&b;\">]><config><backup dest=\"&c;\"/></config>";
    Settings s = Defaults(); CHECK(!ParseSettingsXml(bomb, s)); CHECK(s.dest == L"C:\\default");
    Settings t = Defaults(); CHECK(!ParseSettingsXml("<!DOCTYPE config><config/>", t));
    Settings u = Defaults(); CHECK(!ParseSettingsXml("<!DOCTYPE config [<!ENTITY x SYSTEM \"file:///c:/windows/win.ini\">]><config><backup dest=\"&x;\"/></config>", u) && u.dest == L"C:\\default");
}
static void S5() {   // 過大拒絕
    g_cur = L"S5";
    std::string big = "<config><backup dest='x'/><!--" + std::string(kMaxSettingsBytes + 10, 'a') + "--></config>";
    Settings s = Defaults(); CHECK(!ParseSettingsXml(big, s) && s.dest == L"C:\\default");
    wstring dir = g_root + L"\\big"; MkDirs(dir); wstring p = dir + L"\\config-md_backup.xml"; PutFile(p, big);
    Settings t = Defaults(); CHECK(LoadSettings(p, L"", t, nullptr) == LoadResult::Bad && t.dest == L"C:\\default");
}
static void S6() {   // ini 遷移
    g_cur = L"S6";
    wstring dir = g_root + L"\\mig"; MkDirs(dir);
    wstring xp = dir + L"\\config-md_backup.xml", ip = dir + L"\\config-md_backup.ini";
    PutFile(ip, "; comment\r\ndest=D:\\\xe5\x82\x99\xe4\xbb\xbd\r\nformat=zip\r\nexclude=a;b\r\nkeep=4\r\ngroups=10110\r\nproject=C:\\p1\r\nproject=C:\\p2\r\n"
                  "sched_en=1\r\nsched_mode=1\r\nsched_day=2\r\nsched_hh=9\r\nsched_mm=30\r\nsched_last=777\r\n");
    Settings s = Defaults(); wstring logged;
    CHECK(LoadSettings(xp, ip, s, [&](const wstring& m) { logged = m; }) == LoadResult::Migrated);
    CHECK(s.dest == L"D:\\\x5099\x4efd" && s.sevenZip && s.exclude == L"a;b" && s.keep == 4 && s.haveGroups && s.groups[0] && !s.groups[1] && s.groups[2] && s.groups[3] && !s.groups[4]);
    CHECK(s.projects.size() == 2 && s.sched.mode == 1 && s.sched.weekday == 2 && s.sched.hh == 9 && s.sched.mm == 30);
    CHECK(Has(xp) && !Has(ip) && Has(ip + L".migrated") && !logged.empty());
    Settings s2 = Defaults(); CHECK(LoadSettings(xp, ip, s2, nullptr) == LoadResult::Ok && s2.dest == s.dest && s2.projects == s.projects && s2.sched.hh == 9);
    // folder 與舊 zip=0
    wstring ip2 = dir + L"\\o.ini"; PutFile(ip2, "zip=0\r\n");
    Settings z = Defaults(); CHECK(LoadSettings(dir + L"\\o.xml", ip2, z, nullptr) == LoadResult::Migrated && !z.sevenZip);
    Settings m = Defaults(); CHECK(LoadSettings(dir + L"\\none.xml", dir + L"\\none.ini", m, nullptr) == LoadResult::Missing);
}
static void S7() {   // 超出範圍數值夾限
    g_cur = L"S7";
    Settings s = Defaults();
    CHECK(ParseSettingsXml("<config><backup keep='99999'/><schedule mode='9' day='-5' hour='99' minute='-1' last='abc' enabled='maybe'/></config>", s));
    CHECK(s.keep == 9999 && s.sched.mode == 0 && s.sched.weekday == 0 && s.sched.hh == 23 && s.sched.mm == 0);
    Settings t = Defaults();
    CHECK(ParseSettingsXml("<config><backup keep='-3'/><schedule day='7' hour='24' minute='60'/></config>", t));
    CHECK(t.keep == 0 && t.sched.weekday == 6 && t.sched.hh == 23 && t.sched.mm == 59);
    std::string many = "<config><backup><projects>";
    for (int i = 0; i < 150; i++) many += "<project>C:\\p" + std::to_string(i) + "</project>";
    many += "</projects></backup></config>";
    Settings u = Defaults(); CHECK(ParseSettingsXml(many, u) && u.projects.size() == static_cast<size_t>(kMaxProjects));
}

// ---------- Windows 工作排程器與 --backup（T／H 系列） ----------
static void T1() {   // 工作 XML：逸出、每日／每週、必要設定
    g_cur = L"T1";
    TaskSpec t; t.sched.mode = 0; t.sched.hh = 7; t.sched.mm = 5; t.startDate = L"2026-12-20";
    t.exePath = L"C:\\Program Files\\a&b <x>\\config-md_backup_x64.exe"; t.workDir = L"C:\\Program Files\\a&b <x>"; t.userId = L"PC\\使用者 'q'";
    wstring x = BuildTaskXml(t);
    CHECK(x.find(L"<URI>\\config-md_backup</URI>") != wstring::npos && x.find(L"<Description>AI 工具設定檔備份") != wstring::npos);
    CHECK(x.find(L"<StartBoundary>2026-12-20T07:05:00</StartBoundary>") != wstring::npos);
    CHECK(x.find(L"<ScheduleByDay><DaysInterval>1</DaysInterval></ScheduleByDay>") != wstring::npos && x.find(L"ScheduleByWeek") == wstring::npos);
    CHECK(x.find(L"<Command>C:\\Program Files\\a&amp;b &lt;x&gt;\\config-md_backup_x64.exe</Command>") != wstring::npos);
    CHECK(x.find(L"<Arguments>--backup</Arguments>") != wstring::npos && x.find(L"<WorkingDirectory>C:\\Program Files\\a&amp;b &lt;x&gt;</WorkingDirectory>") != wstring::npos);
    CHECK(x.find(L"<UserId>PC\\使用者 &apos;q&apos;</UserId>") != wstring::npos);
    CHECK(x.find(L"<StartWhenAvailable>true</StartWhenAvailable>") != wstring::npos && x.find(L"<DisallowStartIfOnBatteries>false") != wstring::npos &&
          x.find(L"<StopIfGoingOnBatteries>false") != wstring::npos && x.find(L"<ExecutionTimeLimit>PT2H<") != wstring::npos &&
          x.find(L"<MultipleInstancesPolicy>IgnoreNew<") != wstring::npos && x.find(L"<LogonType>InteractiveToken<") != wstring::npos &&
          x.find(L"<RunLevel>LeastPrivilege<") != wstring::npos && x.find(L"version=\"1.2\"") != wstring::npos);
    t.sched.mode = 1; t.sched.weekday = 1; t.sched.hh = 23; t.sched.mm = 59;
    wstring w = BuildTaskXml(t);
    CHECK(w.find(L"<DaysOfWeek><Monday /></DaysOfWeek>") != wstring::npos && w.find(L"T23:59:00") != wstring::npos && w.find(L"ScheduleByDay") == wstring::npos);
    TaskStatus st; CHECK(ParseTaskXml(w, st) && st.haveTrigger && st.trigger.mode == 1 && st.trigger.weekday == 1 && st.trigger.hh == 23 && st.trigger.mm == 59);
    TaskStatus d; CHECK(ParseTaskXml(x, d) && d.trigger.mode == 0 && d.trigger.hh == 7 && d.trigger.mm == 5);
    TaskStatus bad; CHECK(!ParseTaskXml(L"<Task></Task>", bad) && !bad.haveTrigger);
    // UTF-16 LE + BOM 檔案
    wstring p = g_root + L"\\task.xml"; DWORD e = 0; CHECK(WriteTaskXmlFile(p, x, e));
    std::string raw = GetFile(p); CHECK(raw.size() == 2 + x.size() * 2 && static_cast<uint8_t>(raw[0]) == 0xFF && static_cast<uint8_t>(raw[1]) == 0xFE);
    CHECK(XmlEscape(L"a&b<c>\"d\"'e'") == L"a&amp;b&lt;c&gt;&quot;d&quot;&apos;e&apos;");
    CHECK(DescribeTrigger(w.empty() ? Sched() : st.trigger) == L"每週 週一 23:59" && DescribeTrigger(d.trigger) == L"每日 07:05");
}
static void T2() {   // schtasks 輸出解析（中／英文標籤、失敗時保留原始行）、上次結果
    g_cur = L"T2";
    TaskStatus a; ParseTaskList(L"主機名稱:      PC\r\n工作名稱:      \\config-md_backup\r\n下次執行時間:  2026/12/21 上午 02:00:00\r\n狀態:          就緒\r\n上次執行時間:  1999/11/30 上午 12:00:00\r\n上次結果:      267011\r\n", a);
    CHECK(a.nextRun == L"2026/12/21 上午 02:00:00" && a.lastRunTime == L"1999/11/30 上午 12:00:00" && a.lastResult == L"267011" && a.raw.empty());
    TaskStatus b; ParseTaskList(L"HostName:      PC\r\nNext Run Time: 12/21/2026 2:00:00 AM\r\nLast Result:   0\r\n", b);
    CHECK(b.nextRun == L"12/21/2026 2:00:00 AM" && b.lastResult == L"0");
    TaskStatus c; ParseTaskList(L"完全不認得的輸出\r\nfoo\r\n", c);
    CHECK(c.nextRun.empty() && c.lastResult.empty() && c.raw.find(L"完全不認得的輸出") != wstring::npos);
    CHECK(DescribeLastResult(L"0") == L"0（成功）" && DescribeLastResult(L"267011") == L"267011（尚未執行過）" && DescribeLastResult(L"abc") == L"abc" && DescribeLastResult(L"-2147024894").find(L"0x80070002") != wstring::npos);
}
static void T3() {   // CreateProcessW 執行器：結束碼、輸出、逾時、拒絕含引號的路徑
    g_cur = L"T3";
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    wstring cmd = wstring(sys) + L"\\cmd.exe";
    ProcResult r = RunProcess(cmd, L"/c echo hello& exit 7");
    CHECK(r.started && !r.timedOut && r.exitCode == 7 && r.out.find(L"hello") != wstring::npos);
    ProcResult t = RunProcess(wstring(sys) + L"\\ping.exe", L"-n 20 127.0.0.1", 600);
    CHECK(t.started && t.timedOut);
    CHECK(!RunProcess(L"C:\\a\"b\\x.exe", L"").started);
    CHECK(!RunProcess(L"C:\\no_such_dir\\x.exe", L"").started);
    CHECK(!SchtasksPath().empty() && Has(SchtasksPath()));
    TaskStatus q = QueryTask(L"bad name&calc");   // 非法名稱：不執行任何程序
    CHECK(!q.queried && !q.exists);
}
static Settings HeadlessSettings(const Fake& f, const wstring& dest) {
    Settings s = Defaults(); s.dest = dest; s.sevenZip = false; s.keep = 0; s.haveGroups = true; s.projects = { f.proj }; s.exclude = L"node_modules";
    return s;
}
static void H1() {   // --backup 本體：成功／清理／目的地無效／7z 缺少／互斥／部分失敗
    g_cur = L"H1";
    Fake f = MakeFake(g_root + L"\\hl", true);
    wstring dest = g_root + L"\\hldest"; vector<wstring> logs;
    auto lg = [&](const wstring& m) { logs.push_back(m); };
    wstring mx = L"Local\\config-md_backup_test_" + std::to_wstring(GetCurrentProcessId());
    Settings s = HeadlessSettings(f, dest);
    CHECK(RunHeadlessBackup(f.env, s, mx.c_str(), lg) == kExitOk);
    CHECK(ListBackups(dest).size() == 1);
    bool done = false; for (auto& m : logs) if (m.find(L"--backup 完成") != wstring::npos) done = true;
    CHECK(done);
    // keep=1 清理舊備份（等一秒讓時間戳不同）
    Sleep(1100);
    s.keep = 1; CHECK(RunHeadlessBackup(f.env, s, mx.c_str(), lg) == kExitOk && ListBackups(dest).size() == 1);
    // 目的地無效
    Settings bad = s; bad.dest = L"relative\\dir";
    CHECK(RunHeadlessBackup(f.env, bad, mx.c_str(), lg) == kExitFatal);
    // 7z 格式但找不到 7z.exe
    Settings z = s; z.sevenZip = true; SevenZipHooks none; none.useRegistry = false;
    none.fileExists = [](const wstring&) { return false; }; none.searchPath = [](const wstring&) { return wstring(); };
    logs.clear();
    CHECK(RunHeadlessBackup(f.env, z, mx.c_str(), lg, none) == kExitFatal);
    bool miss = false; for (auto& m : logs) if (m.find(L"7z.exe") != wstring::npos) miss = true;
    CHECK(miss);
    // 沒有任何來源 → 致命
    Fake empty = MakeFake(g_root + L"\\hl_empty", false);
    Settings none2 = HeadlessSettings(empty, g_root + L"\\hldest2"); none2.projects.clear();
    CHECK(RunHeadlessBackup(empty.env, none2, mx.c_str(), lg) == kExitFatal);
    // 另一個工作持有互斥鎖（以另一個執行緒持有）→ 3
    std::atomic<int> state{0};
    std::thread th([&]() { JobLock l(mx.c_str()); state = l.acquired() ? 1 : -1; while (state == 1) Sleep(10); });
    while (state == 0) Sleep(10);
    CHECK(state == 1 && RunHeadlessBackup(f.env, s, mx.c_str(), lg) == kExitBusy);
    state = 2; th.join();
    CHECK(RunHeadlessBackup(f.env, s, mx.c_str(), lg) == kExitOk);   // 釋放後可再執行
    // 部分檔案被鎖定 → 1
    wstring locked = f.env.home + L"\\.claude\\settings.json";
    HANDLE h = CreateFileW(LongPath(locked).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(RunHeadlessBackup(f.env, s, mx.c_str(), lg) == kExitFailed);
    CloseHandle(h);
}
static void T4() {   // 端到端：建立／查詢／移除（預設不執行；設定 CB_TEST_SCHTASKS=1 才用拋棄式工作名稱 config-md_backup_test_<pid>）
    g_cur = L"T4";
    wchar_t b[8]; if (GetEnvironmentVariableW(L"CB_TEST_SCHTASKS", b, 8) == 0) { wprintf(L"  T4 SKIP (CB_TEST_SCHTASKS not set)\n"); return; }
    wstring name = L"config-md_backup_test_" + std::to_wstring(GetCurrentProcessId());
    auto lg = [](const wstring& m) { printf("  %s\n", WToUtf8(m).c_str()); };
    TaskSpec t; t.name = name; t.sched.mode = 1; t.sched.weekday = 3; t.sched.hh = 4; t.sched.mm = 30; t.startDate = TodayDate();
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    t.exePath = wstring(sys) + L"\\cmd.exe"; t.workDir = sys; t.userId = CurrentUserId();
    CHECK(!t.userId.empty());
    CHECK(CreateTask(t, name, lg));
    CHECK(TaskExists(name) == 1);
    { ProcResult q = RunProcess(SchtasksPath(), L"/Query /TN " + name + L" /FO LIST /V"); printf("  --- schtasks /Query /TN %s /FO LIST /V (exit %lu)\n%s\n", WToUtf8(name).c_str(), q.exitCode, WToUtf8(q.out).c_str());
      CHECK(q.out.find(L"\\" + name) != wstring::npos);
      ProcResult x = RunProcess(SchtasksPath(), L"/Query /TN " + name + L" /XML"); CHECK(x.out.find(L"<URI>\\" + name + L"</URI>") != wstring::npos && x.out.find(L"<Description>AI") != wstring::npos); }
    TaskStatus st = QueryTask(name);
    CHECK(st.queried && st.exists && st.haveTrigger && st.trigger.mode == 1 && st.trigger.weekday == 3 && st.trigger.hh == 4 && st.trigger.mm == 30);
    printf("  next=[%s] lastRun=[%s] lastResult=[%s] raw=[%s]\n", WToUtf8(st.nextRun).c_str(), WToUtf8(st.lastRunTime).c_str(), WToUtf8(st.lastResult).c_str(), WToUtf8(st.raw).c_str());
    CHECK(!st.nextRun.empty() && !st.lastResult.empty());
    t.sched.mode = 0; CHECK(CreateTask(t, name, lg));   // /F 覆寫更新
    TaskStatus st2 = QueryTask(name); CHECK(st2.exists && st2.trigger.mode == 0);
    CHECK(DeleteTask(name, lg));
    TaskStatus st3 = QueryTask(name); CHECK(st3.queried && !st3.exists);
}

int wmain() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    g_root = NormAbs(wstring(tmp) + L"cfgbak_test_" + std::to_wstring(GetCurrentProcessId()));
    RmTree(g_root);
    MkDirs(g_root);
    g_src = MakeFake(g_root + L"\\src", true);
    { SevenZipInfo z = DetectSevenZip(RealEnv()); if (z.found) g_7z = z.path; }
    void (*tests[])() = {U1, U2, U3, U4, U5, U7, U8, U9, I1, I2, I3, I4, I5, I6, I7, I8, I9, I10, I11, I12, I13, I14, I15, I16, S1, S2, S3, S4, S5, S6, S7, T1, T2, T3, H1, T4};
    for (auto t : tests) t();
    RmTree(g_root);
    if (g_fail == 0) wprintf(L"ALL PASS (%d/%d)\n", g_pass, g_pass + g_fail);
    else wprintf(L"FAILED: %d failed, %d passed\n", g_fail, g_pass);
    return g_fail;
}
