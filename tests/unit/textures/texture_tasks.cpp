// Texture preparations in tasks: a thread that waits in a loop of its own preparation must not
// start another task, which would wait for the memory budget or the lock that it holds itself.
#include "../waiting_loop.h"
#include "renderer/renderer_options.h"
#include "renderer/runtime.h"
#include "texture/texture_service.h"

#include <OpenImageIO/imageio.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

void require(bool condition, char const *message)
{
    if (!condition) throw std::runtime_error(message);
}

// Called once, by the next read of an image.
std::function<void()> duringRead;

// An image format whose reader can wait: 256 x 256 RGBA filled with the file's first byte.
class LoopInput final : public OIIO::ImageInput {
public:
    char const *format_name() const override { return "prismloop"; }
    bool open(std::string const &name, OIIO::ImageSpec &spec) override
    {
        std::ifstream(name, std::ios::binary).get(m_value);
        m_spec = OIIO::ImageSpec(256, 256, 4, OIIO::TypeDesc::UINT8);
        spec = m_spec;
        return true;
    }
    bool close() override { return true; }
    bool read_native_scanline(int, int, int, int, void *data) override
    {
        if (auto wait = std::exchange(duringRead, nullptr)) wait();
        std::memset(data, m_value, m_spec.scanline_bytes());
        return true;
    }

private:
    char m_value = 0;
};

int run(std::string const &what, std::filesystem::path const &root)
{
    // The built-in formats are only listed while the table is empty.
    (void)OIIO::get_string_attribute("format_list");
    static char const *extensions[] = {"prismloop", nullptr};
    OIIO::declare_imageio_format("prismloop", [] { return static_cast<OIIO::ImageInput *>(new LoopInput); },
                                 extensions, nullptr, nullptr, "1");
    // One image fills the budget.
    prism::RendererOptions renderer;
    renderer.cacheDirectory = root / "cache";
    renderer.limits.texturePrepareMiB = 1;
    prism::Runtime::Instance().Configure(renderer);
    prism::TextureServiceOptions options;
    options.cacheDirectory = root / "cache";
    const auto service = prism::TextureService::Create(options);

    std::array<std::filesystem::path, 6> images;
    for (size_t i = 0; i < images.size(); ++i) {
        images[i] = root / ("image" + std::to_string(i) + ".prismloop");
        std::ofstream(images[i], std::ios::binary) << char('a' + i);
    }
    WaitingLoop loop;
    std::atomic<int> done{0};
    std::function<void(int)> work;
    if (what == "budget") {
        work = [&](int i) { if (service->prepare(images[size_t(i)])) ++done; };
    } else if (what == "image") {
        work = [&](int) { if (service->prepare(images[0])) ++done; };
    } else {
        require(what == "copy", "usage: prism_texture_tasks_test budget|image|copy");
        const auto resource = service->prepare(images[0]);
        work = [&, resource](int) { if (!service->gpuImage(*resource, 16, nullptr).empty()) ++done; };
    }
    duringRead = [&] { loop.wait(); };
    require(loop.run(int(images.size()), work), "no thread joined the reader's loop");
    require(done == int(images.size()), "a texture is missing");
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    const std::string what = argc > 1 ? argv[1] : "";
    // GPU copies come from the source image, so that they use the test's reader.
#ifdef _WIN32
    _putenv_s("PRISM_GPU_COPY_FROM_SOURCE", "1");
#else
    setenv("PRISM_GPU_COPY_FROM_SOURCE", "1", 1);
#endif
    const auto root = std::filesystem::temp_directory_path() / ("prism-texture-tasks-" + what);
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    try {
        std::filesystem::create_directories(root);
        auto finished = std::async(std::launch::async, [&] { return run(what, root); });
        if (finished.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
            std::cerr << "texture tasks test (" << what << "): a thread waits for what it holds itself" << std::endl;
            std::_Exit(1);
        }
        finished.get();
    } catch (std::exception const &error) {
        std::cerr << "texture tasks test (" << what << "): " << error.what() << '\n';
        return 1;
    }
    std::filesystem::remove_all(root, ignored);
    std::cout << "texture tasks test (" << what << ") passed\n";
    return 0;
}
