#include "preset.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <charconv>
#include <cwctype>
#include <fstream>
#include <iterator>

namespace preset {

namespace {

const char* const kCodes[eq::TypeCount] = {"PK", "LSC", "HSC", "LPQ", "HPQ", "BP", "NO", "AP"};

std::string narrow(double v, int maxDecimals) {
    char buffer[64];
    auto r = std::to_chars(buffer, buffer + sizeof buffer, v, std::chars_format::fixed, maxDecimals);
    std::string s(buffer, r.ptr);
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return s == "-0" ? "0" : s;
}

std::string lower(std::string_view s) {
    std::string r(s);
    for (char& c : r) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return r;
}

std::vector<std::string> words(std::string_view line) {
    std::vector<std::string> out;
    std::string w;
    for (char c : line) {
        if (c == ' ' || c == '\t' || c == '\r' || c == ':') {
            if (!w.empty()) out.push_back(lower(w));
            w.clear();
        } else {
            w += c;
        }
    }
    if (!w.empty()) out.push_back(lower(w));
    return out;
}

bool number(const std::string& word, double& v) {
    std::wstring w(word.begin(), word.end());
    return parseNumber(w, v);
}

std::wstring pathFor(const std::wstring& name) { return folder() + L"\\" + name + L".txt"; }

}  // namespace

const wchar_t* typeName(uint32_t type) {
    static const wchar_t* const names[eq::TypeCount] = {L"Peak",      L"Low shelf", L"High shelf", L"Low pass",
                                                        L"High pass", L"Band pass", L"Notch",      L"All pass"};
    return type < eq::TypeCount ? names[type] : L"?";
}

std::wstring format(double value, int maxDecimals) {
    std::string s = narrow(value, maxDecimals);
    return std::wstring(s.begin(), s.end());
}

bool parseNumber(std::wstring_view text, double& value) {
    std::string digits;
    size_t i = 0;
    auto space = [](wchar_t c) { return c == L' ' || c == L'\t' || c == 0x00A0 || c == 0x202F || c == 0x2009; };
    for (; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (space(c)) continue;
        if (c == 0x2212 || c == 0x2013) c = L'-';  // typographic minus, as copied from documents
        if (c == L'+' && digits.empty()) continue;
        if (c == L',') c = L'.';
        if ((c >= L'0' && c <= L'9') || c == L'.' || (c == L'-' && digits.empty())) digits += static_cast<char>(c);
        else break;
    }
    double v = 0;
    auto r = std::from_chars(digits.data(), digits.data() + digits.size(), v);
    if (digits.empty() || r.ec != std::errc{} || r.ptr != digits.data() + digits.size()) return false;
    std::wstring unit;
    for (; i < text.size(); ++i)
        if (!space(text[i])) unit += static_cast<wchar_t>(towlower(text[i]));
    if (unit == L"k" || unit == L"khz") v *= 1000.0;
    else if (!unit.empty() && unit != L"hz" && unit != L"db" && unit != L"oct" && unit != L"q") return false;
    if (!std::isfinite(v)) return false;
    value = v;
    return true;
}

std::string toText(const eq::Settings& s, double preampDb) {
    std::string t = "Preamp: " + narrow(preampDb, 3) + " dB\r\n";
    for (uint32_t i = 0; i < s.bandCount; ++i) {
        const eq::Band& b = s.bands[i];
        t += "Filter " + std::to_string(i + 1) + ": " + (b.on ? "ON " : "OFF ") + kCodes[b.type] + " Fc " + narrow(b.freq, 3) + " Hz";
        if (eq::hasGain(b.type)) t += " Gain " + narrow(b.gain, 3) + " dB";
        t += " Q " + narrow(b.q, 4) + "\r\n";
    }
    return t;
}

bool fromText(std::string_view text, eq::Settings& s) {
    eq::Settings r = s;
    r.bandCount = 0;
    r.preamp = 0.0;
    bool found = false;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        const auto w = words(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (w.empty() || w[0][0] == '#') continue;
        if (w[0] == "preamp" && w.size() > 1) {
            double v = 0;
            if (number(w[1], v)) r.preamp = v, found = true;
            continue;
        }
        if (w[0] != "filter" || r.bandCount >= eq::kMaxBands) continue;
        eq::Band b;
        bool haveType = false, haveFreq = false, haveQ = false;
        for (size_t i = 1; i < w.size(); ++i) {
            const std::string& x = w[i];
            double v = 0;
            const bool next = i + 1 < w.size() && number(w[i + 1], v);
            if (x == "on") b.on = 1;
            else if (x == "off") b.on = 0;
            else if (x == "pk" || x == "peq" || x == "modal") b.type = eq::Peak, haveType = true;
            else if (x == "lsc" || x == "ls" || x == "lsq") b.type = eq::LowShelf, haveType = true;
            else if (x == "hsc" || x == "hs" || x == "hsq") b.type = eq::HighShelf, haveType = true;
            else if (x == "lpq" || x == "lp") b.type = eq::LowPass, haveType = true;
            else if (x == "hpq" || x == "hp") b.type = eq::HighPass, haveType = true;
            else if (x == "bp") b.type = eq::BandPass, haveType = true;
            else if (x == "no") b.type = eq::Notch, haveType = true;
            else if (x == "ap") b.type = eq::AllPass, haveType = true;
            else if (x == "fc" && next) b.freq = v, haveFreq = true;
            else if (x == "gain" && next) b.gain = v;
            else if (x == "q" && next) b.q = v, haveQ = true;
            else if (x == "oct" && next) b.q = eq::qFromBandwidth(v), haveQ = true;
        }
        if (!haveType || !haveFreq) continue;
        if (!haveQ) b.q = b.type == eq::Notch ? 30.0 : 0.7071;
        r.bands[r.bandCount++] = b;
        found = true;
    }
    if (!found) return false;
    eq::sanitize(r);
    s = r;
    return true;
}

std::wstring folder() {
    wchar_t buffer[MAX_PATH];
    std::wstring base;
    DWORD n = GetEnvironmentVariableW(L"PLAINEQ_DATA", buffer, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        base = buffer;
    } else {
        PWSTR appData = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) base = appData;
        CoTaskMemFree(appData);
        base += L"\\PlainEQ";
    }
    base += L"\\Presets";
    SHCreateDirectoryExW(nullptr, base.c_str(), nullptr);
    return base;
}

std::vector<std::wstring> list() {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder() + L"\\*.txt").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName;
            if (n.size() > 4 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(n.substr(0, n.size() - 4));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    return names;
}

bool exists(const std::wstring& name) { return GetFileAttributesW(pathFor(name).c_str()) != INVALID_FILE_ATTRIBUTES; }

bool load(const std::wstring& name, eq::Settings& s) {
    if (name == kFlat) {
        s.bandCount = 0;
        s.preamp = 0.0;
        return true;
    }
    std::ifstream f(pathFor(name), std::ios::binary);
    if (!f) return false;
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return fromText(text, s);
}

bool save(const std::wstring& name, const eq::Settings& s, double preampDb) {
    const std::wstring target = pathFor(name), temporary = target + L".new";
    {
        std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << toText(s, preampDb);
        if (!f.flush()) return false;
    }
    return MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

bool remove(const std::wstring& name) {
    std::wstring from = pathFor(name);
    from.push_back(L'\0');  // the list is terminated by a second zero
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    return SHFileOperationW(&op) == 0;
}

std::wstring cleanName(std::wstring name) {
    for (wchar_t& c : name)
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L' ';
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    while (!name.empty() && name.front() == L' ') name.erase(name.begin());
    if (name.size() > 60) name.resize(60);
    if (CompareStringOrdinal(name.c_str(), -1, kFlat, -1, TRUE) == CSTR_EQUAL) name.clear();
    return name;
}

}  // namespace preset
