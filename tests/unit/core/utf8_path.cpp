// Paths from and to UTF-8 text (src/core/utf8_path.h), in a process that keeps
// the code page of the system.
#include "core/utf8_path.h"

#include <iostream>

namespace {
int failures = 0;
void check(bool condition, const char* what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}
} // namespace

int main()
{
    using namespace prism;

    // Characters inside and outside the Windows code page.
    const std::string name = "/Szene \xC3\xBC \xC3\xA9 \xE5\xA0\xB4\xE9\x9D\xA2/map.png";
    const std::filesystem::path path = u8"/Szene \u00fc \u00e9 \u5834\u9762/map.png";
    check(Utf8Path(name) == path, "the path of UTF-8 text");
    check(Utf8(path) == name, "the text of a path");
    check(Utf8Generic(path.parent_path() / "a" / "b") == name.substr(0, name.rfind('/')) + "/a/b", "generic text");
    check(Utf8Text(name) == name && Utf8Text("").empty(), "UTF-8 text stays as it is");

    // A name in an older encoding, as OBJ and MTL files have.
    const std::string old = "caf\xE9.png";
#ifdef _WIN32
    const std::string text = Utf8Text(old);
    check(text != old && text.starts_with("caf") && text.ends_with(".png"), "older text becomes UTF-8");
    check(Utf8Path(old) == Utf8Path(text), "older text names the same file as its UTF-8 text");
    check(Utf8Text(old + " in " + name) == text + " in " + name, "older text beside UTF-8 text");
#else
    check(Utf8(Utf8Path(old)) == old, "a path keeps its bytes");
#endif

    if (failures) return 1;
    std::cout << "utf8_path_test: ok\n";
    return 0;
}
