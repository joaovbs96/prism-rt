#pragma once

// MaterialX documents read from files named in UTF-8. On Windows MaterialX
// itself opens files and lists folders in the code page of the process, so
// these do the work of its readFromXmlFile and loadLibraries there.

#include "core/utf8_path.h"

#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>

#ifdef _WIN32
#include <cwchar>
#include <fstream>
#include <set>
#include <vector>
#endif

namespace prism::materialx {

#ifndef _WIN32

inline void ReadDocumentFile(MaterialX::DocumentPtr doc, const MaterialX::FilePath& file,
                             const MaterialX::FileSearchPath& search = {})
{
    MaterialX::readFromXmlFile(doc, file, search);
}

inline void LoadLibraryDocuments(const MaterialX::FileSearchPath& search, MaterialX::DocumentPtr doc)
{
    MaterialX::loadLibraries({}, search, doc);
}

#else

// `search` followed by the folders of MATERIALX_SEARCH_PATH.
inline MaterialX::FileSearchPath WithEnvironmentPath(MaterialX::FileSearchPath search)
{
    if (const char* folders = Utf8Getenv("MATERIALX_SEARCH_PATH")) search.append(MaterialX::FileSearchPath(folders));
    return search;
}

inline MaterialX::FilePath FindDocumentFile(const MaterialX::FilePath& file, const MaterialX::FileSearchPath& search)
{
    if (file.isAbsolute() || file.isEmpty()) return file;
    std::error_code error;
    for (const auto& folder : search)
        if (std::filesystem::exists(Utf8Path((folder / file).asString()), error)) return folder / file;
    return file;
}

inline void ReadDocumentFile(MaterialX::DocumentPtr doc, const MaterialX::FilePath& file,
                             const MaterialX::FileSearchPath& search = {},
                             const MaterialX::XmlReadOptions* options = nullptr)
{
    MaterialX::FileSearchPath folders = WithEnvironmentPath(search);
    const MaterialX::FilePath found = FindDocumentFile(file, folders);
    std::ifstream stream(Utf8Path(found.asString()), std::ios::binary);
    if (!stream) throw MaterialX::ExceptionFileMissing("Failed to open file for reading: " + found.asString());

    MaterialX::XmlReadOptions read = options ? *options : MaterialX::XmlReadOptions();
    if (read.readXIncludeFunction) read.readXIncludeFunction = ReadDocumentFile;
    // An included document keeps the name of the outermost include, and its own
    // includes are relative to it.
    MaterialX::FilePath source = read.parentXIncludes.empty() ? found : MaterialX::FilePath(read.parentXIncludes[0]);
    doc->setSourceUri(source);
    folders.prepend(FindDocumentFile(source, folders).getParentPath());
    try {
        MaterialX::readFromXmlStream(doc, stream, folders, &read);
    } catch (const MaterialX::ExceptionParseError& error) {
        throw MaterialX::ExceptionParseError(found.asString() + ": " + error.what());
    }
}

// The documents of the folders of `search`, each folder's before those of its
// subfolders, imported into `doc`.
inline void LoadLibraryDocuments(const MaterialX::FileSearchPath& search, MaterialX::DocumentPtr doc)
{
    std::set<std::filesystem::path> loaded;
    auto load = [&](auto const& self, const std::filesystem::path& folder) -> void {
        std::error_code error;
        std::vector<std::filesystem::path> subfolders;
        for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
            if (entry.is_directory()) {
                subfolders.push_back(entry.path());
            } else if (_wcsicmp(entry.path().extension().c_str(), L".mtlx") == 0 &&
                       loaded.insert(entry.path()).second) {
                auto library = MaterialX::createDocument();
                ReadDocumentFile(library, Utf8(entry.path()), search);
                doc->importLibrary(library);
            }
        }
        for (const auto& subfolder : subfolders) self(self, subfolder);
    };
    for (const auto& folder : WithEnvironmentPath(search)) load(load, Utf8Path(folder.asString()));
}

#endif

} // namespace prism::materialx
