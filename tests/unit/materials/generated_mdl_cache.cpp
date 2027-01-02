#include "material/materialx/generated_cache.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using prism::materialx::GeneratedTemplateArtifact;
using prism::materialx::GeneratedTemplateDiskCache;

void require(bool condition,char const* message) {
    if(!condition)throw std::runtime_error(message);
}

// The state of a published entry that its writer cannot reload: the file
// system's view of it and the error of an open like the cache's.
std::string Describe(std::filesystem::path const& path) {
    std::error_code ec;
    std::string text=path.filename().string();
    const bool exists=std::filesystem::exists(path,ec);
    text+=ec?" exists: "+ec.message():exists?" exists":" is missing";
    const auto bytes=std::filesystem::file_size(path,ec);
    text+=ec?", size: "+ec.message():", "+std::to_string(bytes)+" bytes";
#ifdef _WIN32
    const HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)text+=", open: error "+std::to_string(GetLastError());
    else {CloseHandle(file);text+=", opens";}
#endif
    size_t others=0;
    for(auto const& entry:std::filesystem::directory_iterator(path.parent_path(),ec))
        if(entry.path()!=path)++others;
    return text+", "+std::to_string(others)+" other files beside it";
}

GeneratedTemplateArtifact fixture() {
    GeneratedTemplateArtifact artifact;
    artifact.moduleName="::materialx::test";
    artifact.source="export material test(color c = color(0.000000, 0.000000, 0.000000)) = material();";
    artifact.texturePaths={"texture.exr"};
    const auto begin=artifact.source.find("color(");
    const auto end=artifact.source.find(')',begin)+1;
    artifact.spans={{"Surface/base_color",{begin,end}}};
    artifact.uniforms.push_back({"Surface_base_color",
        "Surface/base_color", "color3"});
    return artifact;
}

int main(int argc,char** argv) {
    try {
        if(argc==3&&std::string(argv[1])=="--writer") {
            const auto artifact=fixture();
            GeneratedTemplateDiskCache cache(argv[2],1024*1024);
            // Every writer races the others on each key in turn. A writer's
            // reread must succeed while the others still publish: none may
            // replace the valid file (on Windows its readers fail meanwhile).
            for(int i=0;i<100;++i) {
                const auto key=prism::materialx::GeneratedTemplateKey(
                    {"concurrent-process-fixture",std::to_string(i)});
                require(cache.store(key,artifact),"process writer failed to publish");
                if(!cache.load(key)) {
                    std::string state=Describe(cache.pathForTesting(key));
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    state+=cache.load(key)?"; reloads after 100 ms":"; still fails after 100 ms";
                    throw std::runtime_error("process writer cannot reload winner (key "+
                                             std::to_string(i)+"): "+state);
                }
            }
            return 0;
        }
        const auto root=std::filesystem::temp_directory_path()/
            ("prism-generated-cache-test-"+std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root/"library");
        const auto library=root/"library"/"definition.mtlx";
        {std::ofstream out(library);out<<"first-content";}
        const auto timestamp=std::filesystem::last_write_time(library);
        const auto digestA=prism::materialx::MaterialXLibraryDigest(root/"library");
        {std::ofstream out(library,std::ios::trunc);out<<"other-content";}
        std::filesystem::last_write_time(library,timestamp);
        const auto digestB=prism::materialx::MaterialXLibraryDigest(root/"library");
        require(digestA!=digestB,"library digest trusted size/timestamp instead of contents");

        const auto artifact=fixture();
        const auto key=prism::materialx::GeneratedTemplateKey({"recipe",digestB,"graph"});
        GeneratedTemplateDiskCache cache(root,1024*1024);
        require(cache.store(key,artifact),"cannot store generated artifact");
        const auto loaded=cache.load(key);
        require(loaded&&loaded->source==artifact.source&&loaded->spans==artifact.spans&&
                    loaded->uniforms.size()==1&&
                    loaded->uniforms.front().name==artifact.uniforms.front().name&&
                    loaded->uniforms.front().path==artifact.uniforms.front().path&&
                    loaded->uniforms.front().type==artifact.uniforms.front().type,
                "generated artifact did not round-trip");

        const auto path=cache.pathForTesting(key);
#ifdef _WIN32
        // A writer's rename holds delete access to the entry until it returns;
        // other processes must be able to load it meanwhile.
        const HANDLE renaming=CreateFileW(path.c_str(),DELETE,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,nullptr);
        require(renaming!=INVALID_HANDLE_VALUE,"cannot hold the artifact as its writer does");
        const bool loadedWhileHeld=cache.load(key).has_value();
        CloseHandle(renaming);
        require(loadedWhileHeld,"an artifact its writer still holds was not loaded");
#endif
        {std::fstream file(path,std::ios::binary|std::ios::in|std::ios::out);
         file.seekp(32);char value=0;file.write(&value,1);}
        require(!cache.load(key),"corrupted generated artifact was accepted");

        require(cache.store(key,artifact),"corrupted artifact was not replaced safely");
        const auto artifactBytes=std::filesystem::file_size(path);
        {std::filesystem::resize_file(path,artifactBytes/2);}
        require(!cache.load(key),"truncated generated artifact was accepted");

        auto badSpan=artifact;
        badSpan.spans.front().second.second=badSpan.source.size()+1;
        require(!cache.store(prism::materialx::GeneratedTemplateKey({"bad-span"}),badSpan),
                "out-of-range generated span was accepted");

        GeneratedTemplateDiskCache exact(root/"exact",artifactBytes);
        require(exact.store(key,artifact),"artifact equal to quota was rejected");
        GeneratedTemplateDiskCache oneByteShort(root/"short",artifactBytes-1);
        require(!oneByteShort.store(key,artifact),"artifact larger than quota was published");

        GeneratedTemplateDiskCache concurrent(root/"concurrent",1024*1024);
        std::vector<std::thread> writers;
        std::vector<int> results(8);
        for(size_t i=0;i<results.size();++i)
            writers.emplace_back([&,i]{results[i]=concurrent.store(key,artifact);});
        for(auto& writer:writers)writer.join();
        for(bool result:results)require(result,"concurrent artifact publication failed");
        require(concurrent.load(key).has_value(),"concurrent publication left no valid artifact");

        GeneratedTemplateDiskCache tiny(root/"tiny",32);
        require(!tiny.store(key,artifact),"oversized artifact ignored zero/tiny allowance");
        std::error_code ec;std::filesystem::remove_all(root,ec);
        return 0;
    } catch(std::exception const& error) {
        std::cerr<<error.what()<<'\n';return 1;
    }
}
