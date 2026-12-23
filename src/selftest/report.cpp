#include "selftest/report.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace prism::selftest {

namespace {

constexpr char kHeading[] = "PrismRT self-test report";

bool isAlnum(char c)
{
    const auto u = static_cast<unsigned char>(c);
    // Bytes of a multi-byte UTF-8 character are letters.
    return u >= 0x80 || (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
}

bool isSeparator(char c) { return c == '/' || c == '\\'; }

// ASCII case and the two separators do not matter.
char fold(char c)
{
    if (c == '\\') return '/';
    return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c;
}

size_t findFolded(std::string const& text, std::string const& what, size_t from)
{
    if (what.empty() || what.size() > text.size()) return std::string::npos;
    for (size_t i = from; i + what.size() <= text.size(); ++i) {
        size_t k = 0;
        while (k < what.size() && fold(text[i + k]) == fold(what[k])) ++k;
        if (k == what.size()) return i;
    }
    return std::string::npos;
}

// The end of the path at `begin`. It goes on through spaces and brackets: that
// removes more than the path when text follows it, rather than less.
size_t pathEnd(std::string const& text, size_t begin, size_t root)
{
    size_t i = begin + root;
    // An apostrophe ends only a path one opens: folder names have them.
    const bool quoted = begin && text[begin - 1] == '\'';
    while (i < text.size() && !std::strchr("\"<>|*?:;\r\n\t", text[i]) && !(quoted && text[i] == '\'')) ++i;
    // A file name with an extension ends at the first space after it.
    const size_t separator = text.find_last_of("/\\", i ? i - 1 : 0);
    if (separator != std::string::npos && separator >= begin) {
        const size_t space = text.find(' ', separator);
        if (space < i) {
            const size_t dot = text.rfind('.', space);
            if (dot != std::string::npos && dot > separator && dot + 1 < space) return space;
        }
    }
    return i;
}

// The root's length when an absolute path starts at `i`, else 0.
size_t pathRoot(std::string const& text, size_t i)
{
    const char before = i ? text[i - 1] : ' ';
    auto at = [&](size_t k) { return i + k < text.size() ? text[i + k] : '\0'; };
    if (at(1) == ':' && isSeparator(at(2)) && isAlnum(at(0)) && !isAlnum(before)) return 3;  // a drive letter
    if (at(0) == '\\' && at(1) == '\\' && isAlnum(at(2))) return 2;                        // a network share
    // The long forms: a "?" or "." device prefix before a share or a drive.
    if (isSeparator(at(0)) && isSeparator(at(1)) && (at(2) == '?' || at(2) == '.') && isSeparator(at(3)))
        return at(5) == ':' && isSeparator(at(6)) ? 7 : 4;
    // //server/share, also after "file:"; not a URL's "//".
    if (at(0) == '/' && at(1) == '/') {
        if (i >= 5 && text.compare(i - 5, 5, "file:") == 0) return 2;
        size_t k = 2;
        while (i + k < text.size() && (isAlnum(at(k)) || std::strchr("._-$", at(k)))) ++k;
        if (before != ':' && before != '/' && !isAlnum(before) && k > 2 && at(k) == '/') return 2;
    }
    // /a/b: not the "//" of a URL, nor the '/' inside a word ("and/or").
    if (at(0) == '/' && !isAlnum(before) && before != '/' && before != '.' && before != '>') {
        size_t k = 1;
        while (i + k < text.size() && (isAlnum(at(k)) || std::strchr("._-+~", at(k)))) ++k;
        if (k > 1 && at(k) == '/') return 1;
    }
    return 0;
}

// The file name of a removed path is kept when it is a source or scene file of
// a known kind: it says which shader or document failed.
std::string keptName(std::string const& path)
{
    const size_t separator = path.find_last_of("/\\");
    std::string name = separator == std::string::npos ? std::string() : path.substr(separator + 1);
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || name.find(' ') != std::string::npos) return {};
    static char const* const kKept[] = {".hlsl", ".hlsli", ".h", ".cpp", ".mtlx", ".mdl", ".dll", ".so",
                                        ".dylib", ".exe", ".spv", ".hdr", ".py", ".metal"};
    const std::string extension = name.substr(dot);
    for (char const* kept : kKept)
        if (extension == kept) return name;
    return {};
}

std::string removePaths(std::string const& text)
{
    std::string out;
    for (size_t i = 0; i < text.size();) {
        const size_t root = pathRoot(text, i);
        if (!root) { out += text[i++]; continue; }
        const size_t end = pathEnd(text, i, root);
        const std::string name = keptName(text.substr(i, end - i));
        out += name.empty() ? "<path>" : "<path>/" + name;
        i = end;
    }
    return out;
}

std::string removeEmails(std::string text)
{
    auto local = [](char c) { return isAlnum(c) || std::strchr("._%+-", c); };
    for (size_t at = text.find('@'); at != std::string::npos; at = text.find('@', at + 1)) {
        size_t begin = at, end = at + 1;
        while (begin > 0 && text[begin - 1] && local(text[begin - 1])) --begin;
        while (end < text.size() && text[end] && local(text[end])) ++end;
        const size_t dot = text.rfind('.', end);
        if (begin < at && dot != std::string::npos && dot > at + 1 && dot + 1 < end) {
            text.replace(begin, end - begin, "<email>");
            at = begin;
        }
    }
    return text;
}

std::string removeName(std::string const& text, std::string const& name)
{
    std::string out;
    size_t from = 0;
    for (size_t at = findFolded(text, name, 0); at != std::string::npos; at = findFolded(text, name, at + 1)) {
        const size_t end = at + name.size();
        if ((at && isAlnum(text[at - 1])) || (end < text.size() && isAlnum(text[end])) || at < from) continue;
        out += text.substr(from, at - from) + "<name>";
        from = end;
    }
    return out + text.substr(from);
}

std::string json(std::string const& s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (static_cast<unsigned char>(c) < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof buffer, "\\u%04x", c);
            out += buffer;
        } else out += c;
    }
    return out + "\"";
}

std::string number(double v)
{
    if (!std::isfinite(v)) return "null";
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.6g", v);
    return buffer;
}

// Continuation lines of a message stay under their test.
std::string indented(std::string const& text)
{
    std::string out;
    for (char c : text) {
        if (c == '\r') continue;
        out += c;
        if (c == '\n') out += "      ";
    }
    return out;
}

#ifdef _WIN32
std::string utf8(wchar_t const* text)
{
    if (!text || !*text) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string out(size_t(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}
#endif

std::string environment(char const* name)
{
#ifdef _WIN32
    const std::wstring wide(name, name + std::strlen(name));
    wchar_t value[2048];
    const DWORD length = GetEnvironmentVariableW(wide.c_str(), value, DWORD(std::size(value)));
    return length && length < std::size(value) ? utf8(value) : std::string();
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}

std::string utf8Path(std::filesystem::path const& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

} // namespace

Redactor::Redactor(std::vector<std::string> names, std::vector<std::string> folders)
{
    // Longest first, so that a name inside another does not leave a part.
    auto longest = [](std::string const& a, std::string const& b) { return a.size() > b.size(); };
    for (auto& name : names)
        if (name.size() > 1) m_names.push_back(std::move(name));
    for (auto& folder : folders) {
        while (!folder.empty() && isSeparator(folder.back())) folder.pop_back();
        // A drive or a root alone is no folder of a person.
        if (folder.size() > 3) m_folders.push_back(std::move(folder));
    }
    std::sort(m_names.begin(), m_names.end(), longest);
    std::sort(m_folders.begin(), m_folders.end(), longest);
}

Redactor Redactor::ForThisMachine()
{
    std::vector<std::string> names, folders;
    for (char const* variable : {"USERNAME", "USER", "LOGNAME", "COMPUTERNAME", "HOSTNAME", "USERDOMAIN",
                                 "USERDNSDOMAIN"})
        names.push_back(environment(variable));
    for (char const* variable : {"USERPROFILE", "HOME", "LOCALAPPDATA", "APPDATA", "TEMP", "TMP", "TMPDIR"}) {
        folders.push_back(environment(variable));
    }
#ifdef _WIN32
    wchar_t buffer[512];
    DWORD size = 512;
    for (COMPUTER_NAME_FORMAT format : {ComputerNameDnsHostname, ComputerNameDnsDomain, ComputerNameNetBIOS}) {
        size = 512;
        if (GetComputerNameExW(format, buffer, &size)) names.push_back(utf8(buffer));
    }
#else
    char host[256] = {};
    if (gethostname(host, sizeof host - 1) == 0) {
        names.push_back(host);
        const std::string full = host;
        names.push_back(full.substr(0, full.find('.')));
    }
#endif
    // The home folder's own name (it can differ from the user name).
    for (char const* variable : {"USERPROFILE", "HOME"}) {
        const std::string home = environment(variable);
        const size_t separator = home.find_last_of("/\\");
        if (separator != std::string::npos) names.push_back(home.substr(separator + 1));
    }
    std::error_code error;
    folders.push_back(utf8Path(std::filesystem::current_path(error)));
    // Words that are part of ordinary messages.
    names.erase(std::remove_if(names.begin(), names.end(), [](std::string const& name) {
        for (char const* word : {"root", "user", "WORKGROUP", "localhost"})
            if (name.size() == std::strlen(word) && findFolded(name, word, 0) == 0) return true;
        return false;
    }), names.end());
    return Redactor(std::move(names), std::move(folders));
}

std::string Redactor::operator()(std::string const& text) const
{
    std::string out = text;
    // A known folder becomes the root of a path, so that the rest of it goes
    // with it below.
    for (auto const& folder : m_folders)
        for (size_t at = findFolded(out, folder, 0); at != std::string::npos; at = findFolded(out, folder, at + 3))
            out.replace(at, folder.size(), "/~/~");
    out = removeEmails(removePaths(out));
    for (auto const& name : m_names) out = removeName(out, name);
    return out;
}

char const* StatusName(Status status)
{
    switch (status) {
    case Status::Running: return "did not finish";
    case Status::Passed: return "passed";
    case Status::Warning: return "warning";
    case Status::Failed: return "failed";
    case Status::Skipped: return "skipped";
    }
    return "failed";
}

std::string Verdict(Report const& report)
{
    for (auto const& test : report.tests)
        if (test.status == Status::Failed) return "failed";
    return report.complete ? "passed" : "incomplete";
}

std::string ResultLine(Report const& report)
{
    const std::string verdict = Verdict(report);
    if (report.gpuTested || report.noGpu.empty()) return verdict;
    return verdict + (verdict == "passed" ? " on the CPU; " : "; ") + "no graphics card tested: " + report.noGpu;
}

std::string Format(Report const& report, Redactor const& redact)
{
    int counts[5] = {};
    for (auto const& test : report.tests) ++counts[int(test.status)];
    std::ostringstream text;
    text << kHeading << "\n\nResult: " << redact(ResultLine(report)) << " (" << counts[int(Status::Passed)]
         << " passed, " << counts[int(Status::Warning)] << " warnings, " << counts[int(Status::Failed)]
         << " failed, " << counts[int(Status::Skipped)] << " skipped)\n";
    if (report.timedOut)
        text << "The run reached its time limit, and the tests after it were skipped.\n";
    else if (!report.complete)
        text << "The run is not finished. If this is the final file, the process ended during the test marked\n"
                "\"did not finish\".\n";
    for (auto const& section : report.sections) {
        text << "\n== " << redact(section.title) << " ==\n";
        for (auto const& [key, value] : section.entries)
            text << redact(key) << ": " << indented(redact(value)) << '\n';
    }
    text << "\n== Tests ==\n";
    for (auto const& test : report.tests) {
        text << '[' << StatusName(test.status) << "] " << test.device << ' ' << test.name << " (" << number(test.seconds)
             << " s)";
        for (auto const& [key, value] : test.numbers) text << ' ' << key << '=' << number(value);
        text << '\n';
        if (!test.message.empty()) text << "      " << indented(redact(test.message)) << '\n';
        for (auto const& line : test.log) text << "      log: " << indented(redact(line)) << '\n';
    }

    text << "\n== JSON ==\n{\n  \"format\": 1,\n  \"result\": " << json(Verdict(report))
         << ",\n  \"gpu_tested\": " << (report.gpuTested ? "true" : "false")
         << ",\n  \"gpu_note\": " << json(redact(report.noGpu)) << ",\n";
    for (auto const& section : report.sections) {
        text << "  " << json(redact(section.title)) << ": {";
        for (size_t i = 0; i < section.entries.size(); ++i)
            text << (i ? "," : "") << "\n    " << json(redact(section.entries[i].first)) << ": "
                 << json(redact(section.entries[i].second));
        text << "\n  },\n";
    }
    text << "  \"tests\": [";
    for (size_t t = 0; t < report.tests.size(); ++t) {
        TestResult const& test = report.tests[t];
        text << (t ? "," : "") << "\n    {\"name\": " << json(test.name) << ", \"device\": " << json(test.device)
             << ", \"status\": " << json(StatusName(test.status)) << ", \"seconds\": " << number(test.seconds)
             << ", \"numbers\": {";
        for (size_t i = 0; i < test.numbers.size(); ++i)
            text << (i ? ", " : "") << json(test.numbers[i].first) << ": " << number(test.numbers[i].second);
        text << "}, \"message\": " << json(redact(test.message)) << ", \"log\": [";
        for (size_t i = 0; i < test.log.size(); ++i) text << (i ? ", " : "") << json(redact(test.log[i]));
        text << "]}";
    }
    text << "\n  ]\n}\n";
    return text.str();
}

bool MayReplace(std::filesystem::path const& file)
{
    std::error_code error;
    const auto status = std::filesystem::status(file, error);
    if (status.type() == std::filesystem::file_type::not_found) return true;
    if (!std::filesystem::is_regular_file(status)) return false;
    std::ifstream stream(file, std::ios::binary);
    char head[sizeof kHeading - 1] = {};
    stream.read(head, sizeof head);
    if (stream.gcount() == 0) return stream.eof();
    return stream.gcount() == sizeof head && std::memcmp(head, kHeading, sizeof head) == 0;
}

namespace {

// Writes and flushes to disk, so that a freeze after the rename leaves the text.
bool put(std::filesystem::path const& file, std::string const& text)
{
#ifdef _WIN32
    const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(handle, text.data(), DWORD(text.size()), &written, nullptr) && written == text.size();
    FlushFileBuffers(handle);
    return CloseHandle(handle) && ok;
#else
    const int handle = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (handle < 0) return false;
    size_t done = 0;
    while (done < text.size()) {
        const auto written = write(handle, text.data() + done, text.size() - done);
        if (written <= 0) break;
        done += size_t(written);
    }
    fsync(handle);
    return close(handle) == 0 && done == text.size();
#endif
}

} // namespace

bool Write(std::filesystem::path const& file, std::string const& text)
{
    // Through a second file, so that a crash while writing keeps the last one.
    std::filesystem::path next = file;
    next += ".tmp";
    std::error_code error;
    if (put(next, text)) {
        std::filesystem::rename(next, file, error);
        if (!error) return true;
    }
    std::filesystem::remove(next, error);
    return put(file, text);
}

} // namespace prism::selftest
