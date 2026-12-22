// Presets are plain text files that use the Equalizer APO filter syntax, so they can be
// read, edited and exchanged with other tools:
//
//   Preamp: -5.5 dB
//   Filter 1: ON PK Fc 63 Hz Gain -1.2 dB Q 1
//   Filter 2: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.71
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "eq.h"

namespace preset {

const wchar_t* typeName(uint32_t type);

// Shortest text that shows the value exactly, e.g. 1300, -1.2, 0.71.
std::wstring format(double value, int maxDecimals = 4);

// Accepts "1300", "-1,2", "-1.2 dB", "1.3k", "1 300 Hz". Both comma and point are decimal marks.
bool parseNumber(std::wstring_view text, double& value);

std::string toText(const eq::Settings& s, double preampDb);
// Replaces bands and preamp in s; everything else is left alone. False if no filter or preamp was found.
bool fromText(std::string_view text, eq::Settings& s);

std::wstring folder();                 // %APPDATA%\PlainEQ\Presets, created on demand
std::vector<std::wstring> list();      // names, sorted
bool exists(const std::wstring& name);
bool load(const std::wstring& name, eq::Settings& s);
bool save(const std::wstring& name, const eq::Settings& s, double preampDb);
bool remove(const std::wstring& name); // to the recycle bin
std::wstring cleanName(std::wstring name);
constexpr wchar_t kFlat[] = L"Flat";   // built in, always present

}  // namespace preset
