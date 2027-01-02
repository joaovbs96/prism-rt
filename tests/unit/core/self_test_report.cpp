// The self-test's report: its content, and that no planted user name, host
// name, folder or address gets into it.
#include "selftest/report.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

using namespace prism::selftest;

namespace {

int failures = 0;

void check(bool ok, std::string const& what)
{
    if (ok) return;
    ++failures;
    std::printf("FAILED: %s\n", what.c_str());
}

bool contains(std::string const& text, char const* what) { return text.find(what) != std::string::npos; }

// The paths here are invented; "{X}" stands for the drive X and "{home}" for
// that folder name, so that the source holds no absolute user path.
std::string drives(std::string text)
{
    for (size_t at = text.find('{'); at != std::string::npos; at = text.find('{', at + 1))
        if (at + 2 < text.size() && text[at + 2] == '}') text.replace(at, 3, std::string{text[at + 1], ':'});
    for (char const* folder : {"home", "Users"}) {
        const std::string mark = std::string("{") + folder + "}";
        for (size_t at = text.find(mark); at != std::string::npos; at = text.find(mark)) text.replace(at, mark.size(), folder);
    }
    return text;
}

void redaction()
{
    const Redactor redact({"jdoe", "WORKBOX-7", "Zed Quill"}, {drives("{C}\\Profiles\\Zed Quill"), "/srv/people/jdoe"});
    // Nothing of a planted name or folder is left.
    char const* const personal[] = {
        "cannot open {C}\\Profiles\\Zed Quill\\Documents\\Acme Corp\\shot.mtlx: denied",
        "cannot open {c}/profiles/zed quill/AppData/Local/x",
        "{C}\\Profiles\\Zed Quill",
        "{D}\\work\\Acme Corp\\Zed Quill notes",
        "{C}\\Program Files (x86)\\Acme Corp\\bin\\tool.exe failed",
        "{D}\\O'Brien files\\Acme\\a.usda",
        "\\\\WORKBOX-7\\share\\Acme\\a.exr",
        "open \"/srv/people/jdoe/Acme Corp/a.usda\" failed",
        "in /mnt/projects/Acme/a.usda line 3",
        "host workbox-7 refused user JDOE",
        "jdoe_cache is full",
        "mail zed.quill@acme.example for help",
        "cannot open //workbox-9/share/Acme/a.exr",
        "cannot open \\\\?\\UNC\\fileserver\\Acme\\a.exr",
        "cannot open //?/UNC/fileserver/Acme/a.exr",
        "cannot open \\\\?\\{C}\\Acme\\a.exr",
        "open file://fileserver/Acme/a.usda failed",
        "PRISM_MDL_SDK_ROOT ({C}\\deps\\mdl) overrides the MDL SDK this build was configured with ({D}\\Acme\\Zed\\mdl)",
        "cannot load the OpenColorIO config '{D}\\Client's Acme Show\\config.ocio'",
        "tried: '/Volumes/Bob's AcmeDisk/prism/lib/x.dylib' (code signature invalid)",
        "cannot load the OpenColorIO config '..\\AcmeShow\\config.ocio'",
        "cannot load the OpenColorIO config 'Acme Show/config.ocio'",
        "ask jane@acme.com.",
        "ask jane.zed@acme",
        "\xe2\x80\x9c{D}\\Acme\\a.usda\xe2\x80\x9d",
        "\xe6\x96\x87{D}\\Acme\\a.usda",
        "-I{D}\\Acme\\inc",
        "-I{C}\\Users\\jdoe\\Acme",
        "{D}\\work\\shot.v2 AcmeClient.usda",
        "see smb://server/Acme and http://host.acme.local:8080 and s3://acme",
        "\\Acme\\a and \\Device\\HarddiskVolume3\\Acme\\a.exe and {D}Acme\\a",
        "/Acme.usda then /Acme Secret/a then ~/acme.usda then <file>/mnt/Acme/a.usda",
        "cache of jdoe2 on WORKBOX-7b",
        "\\\\?\\{C}\\Acme Corp\\Zed Quill\\a",
        "file:///{C}/Acme%20Corp/a.usda",
        "/{home}/zed/Acme Corp/a.usda and /{Users}/Zed Quill/a and /mnt/c/{Users}/Zed/a",
        "{D}\\Acme Caf\xc3\xa9\\Zed Quill\\sc\xc3\xa8ne.usda",
        "the user jdoe on the machine WORKBOX-7 has no rights",
        "{D}/Acme/shot_Acme.mtlx",
    };
    for (char const* text : personal) {
        const std::string out = redact(drives(text));
        for (char const* secret : {"Zed", "zed", "Quill", "quill", "jdoe", "JDOE", "WORKBOX", "workbox", "Acme",
                                   "acme", "Brien"})
            check(!contains(out, secret), std::string(text) + " -> " + out);
    }
    // What a maintainer needs stays.
    check(redact(drives("{C}\\Profiles\\x\\AppData\\gpu_backend.hlsl:12:3: error: no")) ==
              "<path>/gpu_backend.hlsl:12:3: error: no", "a shader's file name and line stay");
    check(redact("in /usr/lib/x86_64/libvulkan.so: missing") == "in <path>", "unix library path");
#ifdef _WIN32
    check(redact("n\xe3o") == "n\xc3\xa3o", "a message in the ANSI code page");
#endif
    for (char const* text : {"driver 32.0.15.7283", "NVIDIA GeForce RTX 3080 Ti", "maxPerStageResources 4294967295",
                             "Debian GNU/Linux 12 (bookworm)", "Example CPU @ 3.40GHz",
                             "Module '::materialx::PrismMaterial_1f' was already loaded",
                             "the device's driver failed: error: out of memory"})
        check(redact(text) == text, std::string("unchanged: ") + text + " -> " + redact(text));
}

void replacing()
{
    const std::filesystem::path file = "self_test_replace_test.txt";
    std::filesystem::remove(file);
    check(MayReplace(file), "a new file may be written");
    check(Write(file, "") && MayReplace(file), "an empty file may be replaced");
    check(Write(file, "#usda 1.0\n") && !MayReplace(file), "another file is kept");
    check(Write(file, Format(Report{}, Redactor({}, {}))) && MayReplace(file), "a report may be replaced");
    check(!MayReplace("."), "a folder is kept");
    std::filesystem::remove(file);
}

void resultLine()
{
    Report report;
    report.complete = true;
    report.noGpu = "vulkan: no Vulkan device";
    check(ResultLine(report) == "passed on the CPU; no graphics card tested: vulkan: no Vulkan device",
          "no card tested: " + ResultLine(report));
    report.gpuTested = true;
    check(ResultLine(report) == "passed", "a card tested");
    report.tests.push_back({"glass", "vulkan", Status::Warning, 0, {}, "", {}});
    check(ResultLine(report) == "passed with 1 warning", "warnings show: " + ResultLine(report));
}

void content()
{
    const Redactor redact({"jdoe", "WORKBOX-7"}, {});
    Report report;
    report.sections = {{"System", {{"cpu", "Example CPU"}, {"note", "on WORKBOX-7"}}}};
    report.tests.push_back({"diffuse", "cpu", Status::Passed, 1.5, {{"nrmse", 0.25}}, "", {}});
    report.tests.push_back({"glass", "vulkan", Status::Running, 0, {}, "", {}});
    std::string text = Format(report, redact);
    check(contains(text, "Result: incomplete"), "an unfinished run says so");
    check(contains(text, "[did not finish] vulkan glass"), "the step in progress is named");
    check(contains(text, "[passed] cpu diffuse (1.5 s) nrmse=0.25"), "a result with its numbers");
    check(contains(text, "\n== JSON ==\n{"), "the JSON follows");
    check(contains(text, "\"nrmse\": 0.25"), "numbers in the JSON");

    report.timedOut = true;
    check(contains(Format(report, redact), "reached its time limit"), "a run out of time says so");
    report.timedOut = false;

    report.complete = true;
    report.tests[1].status = Status::Failed;
    report.tests[1].message = drives("{C}\\Profiles\\jdoe\\a \"quoted\"\nsecond line of jdoe");
    report.tests[1].log = {"gpu: jdoe on WORKBOX-7"};
    text = Format(report, redact);
    check(contains(text, "Result: failed (1 passed, 0 warnings, 1 failed, 0 skipped)"), "the summary");
    check(!contains(text, "jdoe") && !contains(text, "WORKBOX"), "no planted name anywhere:\n" + text);
    check(contains(text, "second line"), "a message keeps its lines");

    const std::filesystem::path file = "self_test_report_test.txt";
    check(Write(file, "old") && Write(file, text), "the report is written and rewritten");
    std::ifstream in(file, std::ios::binary);
    const std::string read((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    check(read == text, "the file holds the report");
    in.close();
    std::filesystem::remove(file);
}

// The names of the machine the test runs on, planted through the environment.
void thisMachine()
{
#ifdef _WIN32
    _putenv_s("USERNAME", "plantedperson");
    _putenv_s("USERPROFILE", drives("{Q}\\Homes\\plantedhome").c_str());
#else
    setenv("USER", "plantedperson", 1);
    setenv("HOME", "/homes/plantedhome", 1);
#endif
    const std::string out = Redactor::ForThisMachine()(drives("plantedperson plantedhome {Q}\\Homes\\plantedhome\\a"));
    check(!contains(out, "planted"), "the environment's names: " + out);
}

} // namespace

int main()
{
    redaction();
    content();
    replacing();
    resultLine();
    thisMachine();
    std::printf(failures ? "%d checks failed\n" : "self-test report: ok\n", failures);
    return failures ? 1 : 0;
}
