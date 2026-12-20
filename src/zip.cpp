// store-only ZIP 實作
#include "zip.h"
#include <algorithm>
#include <cwctype>
#include <cstring>
#include <set>

namespace cb {

static wstring LP(const wstring& p) {
    if (p.rfind(L"\\\\?\\", 0) == 0) return p;
    if (p.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    if (p.size() >= 2 && p[1] == L':') return L"\\\\?\\" + p;
    return p;
}

uint32_t Crc32(const uint8_t* d, size_t n, uint32_t seed) {
    static uint32_t tbl[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            tbl[i] = c;
        }
        init = true;
    }
    uint32_t c = ~seed;
    for (size_t i = 0; i < n; ++i) c = tbl[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

static void P16(std::string& s, uint32_t v) { s.push_back(char(v & 0xFF)); s.push_back(char((v >> 8) & 0xFF)); }
static void P32(std::string& s, uint32_t v) { P16(s, v & 0xFFFF); P16(s, v >> 16); }
static uint32_t G16(const uint8_t* p) { return p[0] | (uint32_t(p[1]) << 8); }
static uint32_t G32(const uint8_t* p) { return G16(p) | (G16(p + 2) << 16); }

static std::string ToUtf8(const wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

static wstring NormName(wstring s) {
    for (auto& c : s) { if (c == L'\\') c = L'/'; else c = static_cast<wchar_t>(towlower(c)); }
    return s;
}

// ================= ZipWriter =================
bool ZipWriter::Open(const wstring& path, DWORD& err) {
    h_ = CreateFileW(LP(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h_ == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
    path_ = path; off_ = 0; cdBytes_ = 0; recs_.clear();
    return true;
}

bool ZipWriter::Put(const void* p, size_t n, DWORD& err) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    while (n > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(n, 16u * 1024 * 1024)), w = 0;
        if (!WriteFile(h_, b, chunk, &w, nullptr) || w == 0) { err = GetLastError(); if (!err) err = ERROR_WRITE_FAULT; return false; }
        b += w; n -= w; off_ += w;
    }
    return true;
}

bool ZipWriter::Add(const wstring& name, const uint8_t* data, size_t n, const FILETIME& mtimeUtc, DWORD& err) {
    if (h_ == INVALID_HANDLE_VALUE) { err = ERROR_INVALID_HANDLE; return false; }
    wstring nm = name;
    for (auto& c : nm) if (c == L'\\') c = L'/';
    std::string u = ToUtf8(nm);
    if (recs_.size() >= 65535 || u.size() > 65535) { err = kErrZipLimit; return false; }
    uint64_t after = off_ + 30 + u.size() + n + cdBytes_ + 46 + u.size() + 22;
    if (n >= 0xFFFFFFFFull || after >= 0xFFFFFFFFull) { err = kErrZipLimit; return false; }
    FILETIME lft{}; WORD dd = 0x21, dt = 0;
    if (!FileTimeToLocalFileTime(&mtimeUtc, &lft) || !FileTimeToDosDateTime(&lft, &dd, &dt)) { dd = 0x21; dt = 0; }
    Rec r;
    r.name = u; r.crc = Crc32(data, n); r.size = static_cast<uint32_t>(n); r.off = static_cast<uint32_t>(off_);
    r.dtime = dt; r.ddate = dd;
    std::string h;
    P32(h, 0x04034b50); P16(h, 20); P16(h, 0x800); P16(h, 0); P16(h, r.dtime); P16(h, r.ddate);
    P32(h, r.crc); P32(h, r.size); P32(h, r.size); P16(h, static_cast<uint32_t>(u.size())); P16(h, 0);
    h += u;
    if (!Put(h.data(), h.size(), err)) return false;
    if (n && !Put(data, n, err)) return false;
    cdBytes_ += 46 + u.size();
    recs_.push_back(std::move(r));
    return true;
}

bool ZipWriter::Close(DWORD& err) {
    if (h_ == INVALID_HANDLE_VALUE) { err = ERROR_INVALID_HANDLE; return false; }
    uint32_t cdOff = static_cast<uint32_t>(off_);
    std::string cd;
    for (const Rec& r : recs_) {
        P32(cd, 0x02014b50); P16(cd, 20); P16(cd, 20); P16(cd, 0x800); P16(cd, 0); P16(cd, r.dtime); P16(cd, r.ddate);
        P32(cd, r.crc); P32(cd, r.size); P32(cd, r.size); P16(cd, static_cast<uint32_t>(r.name.size()));
        P16(cd, 0); P16(cd, 0); P16(cd, 0); P16(cd, 0); P32(cd, 0); P32(cd, r.off);
        cd += r.name;
    }
    std::string e;
    P32(e, 0x06054b50); P16(e, 0); P16(e, 0); P16(e, static_cast<uint32_t>(recs_.size())); P16(e, static_cast<uint32_t>(recs_.size()));
    P32(e, static_cast<uint32_t>(cd.size())); P32(e, cdOff); P16(e, 0);
    err = 0;
    bool ok = Put(cd.data(), cd.size(), err) && Put(e.data(), e.size(), err) && FlushFileBuffers(h_);
    if (!ok && err == 0) err = GetLastError();
    CloseHandle(h_); h_ = INVALID_HANDLE_VALUE;
    if (!ok) DeleteFileW(LP(path_).c_str());
    return ok;
}

void ZipWriter::Abort() {
    if (h_ != INVALID_HANDLE_VALUE) {
        CloseHandle(h_); h_ = INVALID_HANDLE_VALUE;
        DeleteFileW(LP(path_).c_str());
    }
}

// ================= ZipReader =================
static bool ReadAt(HANDLE h, uint64_t off, void* buf, size_t n) {
    LARGE_INTEGER li; li.QuadPart = static_cast<LONGLONG>(off);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    uint8_t* b = static_cast<uint8_t*>(buf);
    while (n > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(n, 16u * 1024 * 1024)), r = 0;
        if (!ReadFile(h, b, chunk, &r, nullptr) || r == 0) return false;
        b += r; n -= r;
    }
    return true;
}

void ZipReader::Close() {
    if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
    h_ = INVALID_HANDLE_VALUE; ents_.clear();
}

bool ZipReader::Open(const wstring& path, DWORD& err) {
    Close();
    h_ = CreateFileW(LP(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h_ == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h_, &sz)) { err = GetLastError(); Close(); return false; }
    fileSize_ = static_cast<uint64_t>(sz.QuadPart);
    auto bad = [&]() { err = kErrBadZip; Close(); return false; };
    if (fileSize_ < 22 || fileSize_ > 0xFFFFFFFFull) return bad();
    size_t tail = static_cast<size_t>(std::min<uint64_t>(fileSize_, 65557));
    vector<uint8_t> tb(tail);
    if (!ReadAt(h_, fileSize_ - tail, tb.data(), tail)) { err = GetLastError(); Close(); return false; }
    int pos = -1;
    for (int i = static_cast<int>(tail) - 22; i >= 0; --i)
        if (G32(&tb[static_cast<size_t>(i)]) == 0x06054b50) { pos = i; break; }
    if (pos < 0) return bad();
    const uint8_t* e = &tb[static_cast<size_t>(pos)];
    uint64_t eocdOff = fileSize_ - tail + static_cast<uint64_t>(pos);
    uint32_t disk = G16(e + 4), cdDisk = G16(e + 6), nThis = G16(e + 8), nAll = G16(e + 10);
    uint32_t cdSize = G32(e + 12), cdOff = G32(e + 16), clen = G16(e + 20);
    if (disk != 0 || cdDisk != 0 || nThis != nAll) return bad();
    if (eocdOff + 22 + clen != fileSize_) return bad();
    if (pos >= 20 && G32(&tb[static_cast<size_t>(pos) - 20]) == 0x07064b50) return bad();          // ZIP64
    if (cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu) return bad();
    if (cdSize > 64u * 1024 * 1024 || uint64_t(cdOff) + cdSize > eocdOff) return bad();
    vector<uint8_t> cd(cdSize);
    if (cdSize && !ReadAt(h_, cdOff, cd.data(), cdSize)) return bad();
    cdOff_ = cdOff;
    std::set<wstring> seen;
    size_t p = 0;
    for (uint32_t i = 0; i < nAll; ++i) {
        if (p + 46 > cd.size() || G32(&cd[p]) != 0x02014b50) return bad();
        const uint8_t* c = &cd[p];
        uint32_t flags = G16(c + 8), method = G16(c + 10), crc = G32(c + 16), csize = G32(c + 20), usize = G32(c + 24);
        uint32_t nl = G16(c + 28), el = G16(c + 30), cl = G16(c + 32), dsk = G16(c + 34), lho = G32(c + 42);
        if (p + 46 + nl + el + cl > cd.size()) return bad();
        if ((flags & 1) || method != 0 || csize != usize || usize > kMaxFileSize || dsk != 0) return bad();
        if (uint64_t(lho) + 30 + nl + usize > cdOff_) return bad();
        std::string raw(reinterpret_cast<const char*>(c + 46), nl);
        wstring w;
        if (nl) {
            int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), static_cast<int>(nl), nullptr, 0);
            UINT cp = CP_UTF8;
            if (n <= 0) { cp = CP_ACP; n = MultiByteToWideChar(cp, 0, raw.data(), static_cast<int>(nl), nullptr, 0); }
            if (n <= 0) return bad();
            w.assign(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(cp, 0, raw.data(), static_cast<int>(nl), &w[0], n);
        }
        if (!seen.insert(NormName(w)).second) return bad();
        Entry en;
        en.name = w; en.crc = crc; en.size = usize; en.off = lho;
        en.isDir = !w.empty() && (w.back() == L'/' || w.back() == L'\\');
        ents_.push_back(std::move(en));
        p += 46 + nl + el + cl;
    }
    return true;
}

int ZipReader::Find(const wstring& name) const {
    wstring k = NormName(name);
    for (size_t i = 0; i < ents_.size(); ++i)
        if (NormName(ents_[i].name) == k) return static_cast<int>(i);
    return -1;
}

bool ZipReader::Read(size_t idx, vector<uint8_t>& out, DWORD& err) {
    if (idx >= ents_.size() || h_ == INVALID_HANDLE_VALUE) { err = ERROR_INVALID_PARAMETER; return false; }
    const Entry& en = ents_[idx];
    uint8_t lh[30];
    if (!ReadAt(h_, en.off, lh, 30)) { err = GetLastError(); return false; }
    if (G32(lh) != 0x04034b50) { err = kErrBadZip; return false; }
    uint64_t start = uint64_t(en.off) + 30 + G16(lh + 26) + G16(lh + 28);
    if (start + en.size > cdOff_) { err = kErrBadZip; return false; }
    out.assign(en.size, 0);
    if (en.size && !ReadAt(h_, start, out.data(), en.size)) { err = GetLastError(); if (!err) err = kErrBadZip; return false; }
    if (Crc32(out.data(), out.size()) != en.crc) { err = kErrCrc; return false; }
    return true;
}

}   // namespace cb
