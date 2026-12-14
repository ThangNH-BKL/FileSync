#pragma once
#include <string>
#include <string_view>

namespace fsyn::client_csv {

inline constexpr char Header[] = "\xef\xbb\xbf"
    "IP,HostKey,Client folder,Status,Files copied (session)\r\n";

inline void AppendText(std::string& csv, std::string_view value) {
    csv.push_back('"');
    // Quoted spreadsheet cells can still be interpreted as formulas.
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first != std::string_view::npos &&
        std::string_view("=+-@").find(value[first]) != std::string_view::npos)
        csv.push_back('\'');
    for (const char ch : value) {
        if (ch == '"') csv.push_back('"');
        csv.push_back(ch);
    }
    csv.push_back('"');
}

}
