// 設定檔（XML，XmlLite）實作
#include "settings.h"
#pragma warning(disable: 6553)   // XmlLite SetProperty 標頭註解誤報（數值屬性）
#include <objidl.h>
#include <ole2.h>
#include <xmllite.h>
#include <shlwapi.h>
#include <algorithm>
#include <cwchar>

#pragma comment(lib, "xmllite.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")

namespace cb {

namespace {

// 極簡 COM 智慧指標
template <class T> struct Ptr {
    T* p = nullptr;
    Ptr() = default;
    Ptr(const Ptr&) = delete; Ptr& operator=(const Ptr&) = delete;
    ~Ptr() { if (p) p->Release(); }
    T** out() { return &p; }
    T* operator->() const { return p; }
};

int ClampInt(const wstring& v, int lo, int hi) {
    long long n = wcstoll(v.c_str(), nullptr, 10);
    return static_cast<int>(std::clamp<long long>(n, lo, hi));
}
bool ParseBool(const wstring& v) { return v == L"1" || _wcsicmp(v.c_str(), L"true") == 0; }
void AddProject(Settings& s, const wstring& p) { if (!p.empty() && p.size() < 32768 && s.projects.size() < static_cast<size_t>(kMaxProjects)) s.projects.push_back(p); }

const wchar_t* const kGroupAttr[kGroupCount] = { L"claude", L"antigravity", L"geminicli", L"vscode", L"project" };

}   // namespace

std::string BuildSettingsXml(const Settings& s) {
    Ptr<IStream> stm; Ptr<IXmlWriter> w; Ptr<IXmlWriterOutput> wo;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stm.out()))) return std::string();
    if (FAILED(CreateXmlWriter(__uuidof(IXmlWriter), reinterpret_cast<void**>(w.out()), nullptr))) return std::string();
    if (FAILED(CreateXmlWriterOutputWithEncodingName(stm.p, nullptr, L"utf-8", wo.out()))) return std::string();
    if (FAILED(w->SetOutput(wo.p))) return std::string();
    w->SetProperty(XmlWriterProperty_Indent, TRUE);
    w->SetProperty(XmlWriterProperty_ByteOrderMark, FALSE);
    bool ok = true;
    auto C = [&](HRESULT hr) { if (FAILED(hr)) ok = false; };
    auto Attr = [&](const wchar_t* n, const wstring& v) { C(w->WriteAttributeString(nullptr, n, nullptr, v.c_str())); };
    auto Start = [&](const wchar_t* n) { C(w->WriteStartElement(nullptr, n, nullptr)); };
    auto End = [&]() { C(w->WriteEndElement()); };
    C(w->WriteStartDocument(XmlStandalone_Omit));
    Start(L"config"); Attr(L"version", L"1");
    Start(L"backup");
    Attr(L"dest", s.dest); Attr(L"format", s.sevenZip ? L"7z" : L"folder"); Attr(L"keep", std::to_wstring(s.keep));
    if (s.haveGroups) {
        Start(L"groups");
        for (int i = 0; i < kGroupCount; i++) Attr(kGroupAttr[i], s.groups[i] ? L"1" : L"0");
        End();
    }
    Start(L"exclude");
    for (const wstring& d : SplitList(s.exclude)) C(w->WriteElementString(nullptr, L"dir", nullptr, d.c_str()));
    End();
    Start(L"projects");
    for (const wstring& p : s.projects) C(w->WriteElementString(nullptr, L"project", nullptr, p.c_str()));
    End();
    End();   // backup
    Start(L"schedule");
    Attr(L"enabled", s.schedEn ? L"1" : L"0"); Attr(L"mode", s.sched.mode ? L"weekly" : L"daily");
    Attr(L"day", std::to_wstring(s.sched.weekday)); Attr(L"hour", std::to_wstring(s.sched.hh)); Attr(L"minute", std::to_wstring(s.sched.mm));
    Attr(L"last", std::to_wstring(s.lastRun));
    End();
    End();   // config
    C(w->WriteEndDocument());
    C(w->Flush());
    if (!ok) return std::string();
    STATSTG st{}; if (FAILED(stm->Stat(&st, STATFLAG_NONAME))) return std::string();
    HGLOBAL hg = nullptr; if (FAILED(GetHGlobalFromStream(stm.p, &hg)) || !hg) return std::string();
    const char* p = static_cast<const char*>(GlobalLock(hg)); if (!p) return std::string();
    std::string out(p, static_cast<size_t>(st.cbSize.QuadPart));
    GlobalUnlock(hg);
    return out;
}

bool ParseSettingsXml(const std::string& xml, Settings& s) {
    if (xml.empty() || xml.size() > kMaxSettingsBytes) return false;
    Ptr<IStream> stm; Ptr<IXmlReader> r;
    stm.p = SHCreateMemStream(reinterpret_cast<const BYTE*>(xml.data()), static_cast<UINT>(xml.size()));
    if (!stm.p) return false;
    if (FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(r.out()), nullptr))) return false;
    if (FAILED(r->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit))) return false;
    r->SetProperty(XmlReaderProperty_MaxElementDepth, 16);
    if (FAILED(r->SetInput(stm.p))) return false;

    Settings t = s;                       // 先解析到暫存，成功才取代
    vector<wstring> path;                 // 目前元素路徑
    wstring text;                         // 目前元素累積文字
    bool excludeSeen = false; vector<wstring> dirs; bool rootSeen = false;
    auto joined = [&]() { wstring j; for (size_t i = 0; i < path.size(); i++) { if (i) j += L'/'; j += path[i]; } return j; };
    auto onAttr = [&](const wstring& el, const wstring& n, const wstring& v) {
        if (el == L"config/backup") {
            if (n == L"dest") { if (!v.empty() && v.size() < 32768) t.dest = v; }
            else if (n == L"format") t.sevenZip = v != L"folder";             // 7z／folder；舊值 zip 視為 7z
            else if (n == L"keep") t.keep = ClampInt(v, 0, 9999);
        } else if (el == L"config/backup/groups") {
            t.haveGroups = true;
            for (int i = 0; i < kGroupCount; i++) if (n == kGroupAttr[i]) t.groups[i] = ParseBool(v);
        } else if (el == L"config/schedule") {
            if (n == L"enabled") t.schedEn = ParseBool(v);
            else if (n == L"mode") t.sched.mode = (v == L"weekly" || v == L"1") ? 1 : 0;
            else if (n == L"day") t.sched.weekday = ClampInt(v, 0, 6);
            else if (n == L"hour") t.sched.hh = ClampInt(v, 0, 23);
            else if (n == L"minute") t.sched.mm = ClampInt(v, 0, 59);
            else if (n == L"last") t.lastRun = _wcstoui64(v.c_str(), nullptr, 10);
        }
    };
    auto onEnd = [&](const wstring& el) {
        if (el == L"config/backup/exclude/dir") { if (!text.empty() && text.find(L';') == wstring::npos) dirs.push_back(text); }
        else if (el == L"config/backup/projects/project") AddProject(t, text);
    };
    // 同名重複的 projects 清單不累加：第一次進入 projects 時清空預設
    bool projSeen = false;
    XmlNodeType nt;
    HRESULT hr;
    while ((hr = r->Read(&nt)) == S_OK) {
        if (nt == XmlNodeType_Element) {
            const wchar_t* nm = nullptr; UINT n = 0;
            if (FAILED(r->GetLocalName(&nm, &n)) || !nm) return false;
            path.emplace_back(nm, n);
            wstring el = joined();
            if (path.size() == 1) { if (path[0] != L"config") return false; rootSeen = true; }
            if (el == L"config/backup/exclude") excludeSeen = true, dirs.clear();
            if (el == L"config/backup/projects" && !projSeen) { projSeen = true; t.projects.clear(); }
            text.clear();
            BOOL empty = r->IsEmptyElement();
            if (SUCCEEDED(r->MoveToFirstAttribute())) {
                do {
                    const wchar_t *an = nullptr, *av = nullptr; UINT al = 0, vl = 0;
                    if (FAILED(r->GetLocalName(&an, &al)) || FAILED(r->GetValue(&av, &vl)) || !an || !av) return false;
                    onAttr(el, wstring(an, al), wstring(av, vl));
                } while (r->MoveToNextAttribute() == S_OK);
                r->MoveToElement();
            }
            if (empty) { onEnd(el); path.pop_back(); }
        } else if (nt == XmlNodeType_Text || nt == XmlNodeType_CDATA) {
            const wchar_t* v = nullptr; UINT n = 0;
            if (SUCCEEDED(r->GetValue(&v, &n)) && v && text.size() + n < 65536) text.append(v, n);
        } else if (nt == XmlNodeType_EndElement) {
            if (path.empty()) return false;
            onEnd(joined());
            path.pop_back();
            text.clear();
        } else if (nt == XmlNodeType_DocumentType) {
            return false;
        }
    }
    if (hr != S_FALSE || !rootSeen || !path.empty()) return false;   // S_FALSE = 正常讀完；其餘為格式錯誤
    if (excludeSeen) {
        t.exclude.clear();
        for (size_t i = 0; i < dirs.size(); i++) { if (i) t.exclude += L';'; t.exclude += dirs[i]; }
    }
    s = t;
    return true;
}

bool ParseSettingsIni(const std::string& utf8, Settings& s) {
    std::string raw = utf8;
    if (raw.size() > kMaxSettingsBytes) return false;
    if (raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0) raw.erase(0, 3);
    wstring w = Utf8ToW(raw);
    size_t pos = 0;
    while (pos < w.size()) {
        size_t en = w.find(L'\n', pos); if (en == wstring::npos) en = w.size();
        wstring line = w.substr(pos, en - pos); pos = en + 1;
        while (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t eq = line.find(L'=');
        if (eq == wstring::npos) continue;
        wstring k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == L"dest" && !v.empty()) s.dest = v;
        else if (k == L"format") s.sevenZip = v != L"folder";            // 舊版 format=zip 視為 7z
        else if (k == L"zip") s.sevenZip = _wtoi(v.c_str()) != 0;        // 更舊版：zip=1 → 7z、zip=0 → 資料夾
        else if (k == L"exclude") s.exclude = v;
        else if (k == L"keep") s.keep = ClampInt(v, 0, 9999);
        else if (k == L"groups") {
            s.haveGroups = true;
            for (int i = 0; i < kGroupCount && static_cast<size_t>(i) < v.size(); i++) s.groups[i] = v[static_cast<size_t>(i)] == L'1';
        } else if (k == L"project") AddProject(s, v);
        else if (k == L"sched_en") s.schedEn = _wtoi(v.c_str()) != 0;
        else if (k == L"sched_mode") s.sched.mode = _wtoi(v.c_str()) ? 1 : 0;
        else if (k == L"sched_day") s.sched.weekday = ClampInt(v, 0, 6);
        else if (k == L"sched_hh") s.sched.hh = ClampInt(v, 0, 23);
        else if (k == L"sched_mm") s.sched.mm = ClampInt(v, 0, 59);
        else if (k == L"sched_last") s.lastRun = _wcstoui64(v.c_str(), nullptr, 10);
    }
    return true;
}

bool SaveSettings(const wstring& xmlPath, const Settings& s, DWORD& err) {
    std::string x = BuildSettingsXml(s);
    if (x.empty()) { err = ERROR_INVALID_DATA; return false; }
    return WriteFileAtomic(xmlPath, x.data(), x.size(), err);
}

static bool ReadSmall(const wstring& path, std::string& out, bool& tooBig) {
    tooBig = false;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(LongPath(path).c_str(), GetFileExInfoStandard, &fa) || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    uint64_t sz = (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
    if (sz > kMaxSettingsBytes) { tooBig = true; return true; }
    vector<uint8_t> d; FILETIME mt; DWORD e;
    if (!ReadStable(path, d, mt, e)) return false;
    out.assign(d.begin(), d.end());
    return true;
}

LoadResult LoadSettings(const wstring& xmlPath, const wstring& iniPath, Settings& s, const std::function<void(const wstring&)>& log) {
    auto L = [&](const wstring& m) { if (log) log(m); };
    std::string raw; bool big = false;
    if (GetFileAttributesW(LongPath(xmlPath).c_str()) != INVALID_FILE_ATTRIBUTES) {
        bool read = ReadSmall(xmlPath, raw, big);
        if (read && !big && ParseSettingsXml(raw, s)) return LoadResult::Ok;
        L(L"設定檔格式錯誤，已使用預設值");
        CopyFileW(LongPath(xmlPath).c_str(), LongPath(xmlPath + L".bad").c_str(), FALSE);
        return LoadResult::Bad;
    }
    if (!iniPath.empty() && GetFileAttributesW(LongPath(iniPath).c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (ReadSmall(iniPath, raw, big) && !big && ParseSettingsIni(raw, s)) {
            DWORD e = 0;
            if (SaveSettings(xmlPath, s, e)) {
                if (MoveFileExW(LongPath(iniPath).c_str(), LongPath(iniPath + L".migrated").c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                    L(L"已將舊版設定檔 config-md_backup.ini 匯入為 XML，原檔更名為 .ini.migrated");
                else L(L"已匯入舊版 ini，但更名 .ini 失敗：" + ErrText(GetLastError()));
                return LoadResult::Migrated;
            }
            L(L"舊版 ini 已讀入，但寫出 XML 失敗：" + ErrText(e));
            return LoadResult::Migrated;
        }
        L(L"舊版 ini 無法讀取，已使用預設值");
    }
    return LoadResult::Missing;
}

}   // namespace cb
