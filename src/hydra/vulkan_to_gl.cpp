#include "vulkan_to_gl.h"

#include "card_copy_check.h"
#include "device/card_picture.h"

#if defined(_WIN32) || defined(__linux__)

#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/hgi/tokens.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <format>
#include <initializer_list>
#include <string_view>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {

namespace {

using prism::device::SharedHandle;

// What differs between the systems: the thread's current OpenGL context, and the import of a
// handle. An import error is left to glGetError.
#if defined(_WIN32)
using Context = HGLRC;
Context CurrentContext() { return wglGetCurrentContext(); }
bool HasContext(Context context) { return context != nullptr; }

bool ImportsHandles() { return GARCH_GL_EXT_memory_object_win32 && GARCH_GL_EXT_semaphore_win32; }
// An imported handle is still the caller's to close.
constexpr bool kImportTakesHandle = false;
void ImportMemory(GLuint memory, GLuint64 bytes, SharedHandle const &handle)
{
    glImportMemoryWin32HandleEXT(memory, bytes, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT, handle.Get());
}
void ImportSemaphore(GLuint semaphore, SharedHandle const &handle)
{
    glImportSemaphoreWin32HandleEXT(semaphore, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT, handle.Get());
}
#else
// A host draws through GLX or, on Wayland, through EGL. Asked of the libraries that the process
// has loaded: the delegate needs neither of its own.
struct Context {
    void *glx = nullptr, *egl = nullptr;
    bool operator==(Context const &) const = default;
};
void *CallLoaded(std::initializer_list<const char *> libraries, const char *function)
{
    for (const char *name : libraries) {
        void *library = dlopen(name, RTLD_LAZY | RTLD_NOLOAD);
        if (!library) continue;
        auto *call = reinterpret_cast<void *(*)()>(dlsym(library, function));
        void *result = call ? call() : nullptr;
        dlclose(library);
        if (call) return result;
    }
    return nullptr;
}
Context CurrentContext()
{
    return {CallLoaded({"libGLX.so.0", "libGL.so.1"}, "glXGetCurrentContext"),
            CallLoaded({"libEGL.so.1"}, "eglGetCurrentContext")};
}
bool HasContext(Context const &context) { return context.glx || context.egl; }

bool ImportsHandles() { return GARCH_GL_EXT_memory_object_fd && GARCH_GL_EXT_semaphore_fd; }
// An imported descriptor is OpenGL's, which closes it; after an error it is still the caller's.
constexpr bool kImportTakesHandle = true;
void ImportMemory(GLuint memory, GLuint64 bytes, SharedHandle const &handle)
{
    glImportMemoryFdEXT(memory, bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT, handle.Get());
}
void ImportSemaphore(GLuint semaphore, SharedHandle const &handle)
{
    glImportSemaphoreFdEXT(semaphore, GL_HANDLE_TYPE_OPAQUE_FD_EXT, handle.Get());
}
#endif

// One memory of the device as OpenGL objects.
struct Import {
    uint64_t id = 0;
    unsigned width = 0, height = 0;
    GLuint memory = 0, buffer = 0, semaphore = 0;
    std::weak_ptr<const void> alive; // the device's side
    CardCopyCheck check;
};
// A copy that the card may still run.
struct Pending {
    GLsync fence = nullptr;
    std::shared_ptr<prism::device::CardPicture> picture;
    std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    unsigned looks = 0;
};

// The state that a copy between a texture and a buffer needs, and the host's again after it.
class PixelState {
public:
    // `target`: GL_PIXEL_UNPACK_BUFFER into a texture, GL_PIXEL_PACK_BUFFER out of one.
    PixelState(GLenum target, GLuint buffer) : _target(target), _names(target == GL_PIXEL_PACK_BUFFER ? kPack : kUnpack)
    {
        glGetIntegerv(target == GL_PIXEL_PACK_BUFFER ? GL_PIXEL_PACK_BUFFER_BINDING : GL_PIXEL_UNPACK_BUFFER_BINDING,
                      &_buffer);
        for (size_t i = 0; i < kCount; ++i) {
            glGetIntegerv(_names[i], &_values[i]);
            glPixelStorei(_names[i], i == 0 ? 4 : 0);
        }
        glBindBuffer(target, buffer);
    }
    ~PixelState()
    {
        glBindBuffer(_target, GLuint(_buffer));
        for (size_t i = 0; i < kCount; ++i) glPixelStorei(_names[i], _values[i]);
    }

private:
    static constexpr size_t kCount = 6;
    static constexpr GLenum kUnpack[kCount] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
                                               GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST};
    static constexpr GLenum kPack[kCount] = {GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS,
                                             GL_PACK_SKIP_PIXELS, GL_PACK_SWAP_BYTES, GL_PACK_LSB_FIRST};
    GLenum _target;
    GLenum const *_names;
    GLint _buffer = 0;
    GLint _values[kCount] = {};
};

GLuint TextureName(HgiTextureHandle const &texture) { return GLuint(texture->GetRawResource()); }

// Test hook: PRISM_TEST_GPU_PRESENTATION_FAULT=colour or depth leaves that part of a checked copy
// out, stale keeps the depth of the picture before, and late lets the check run out of time.
std::string_view Fault()
{
    const char *const fault = std::getenv("PRISM_TEST_GPU_PRESENTATION_FAULT");
    return fault ? fault : "";
}

// Errors of the host's own calls are not this copy's.
void DropErrors()
{
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
}

class GlCardImporter final : public CardImporter {
public:
    GlCardImporter() : _context(CurrentContext())
    {
        GLint count = 0;
        glGetIntegerv(GL_NUM_DEVICE_UUIDS_EXT, &count);
        _devices.resize(size_t(std::clamp(count, 0, 8)));
        for (size_t i = 0; i < _devices.size(); ++i)
            glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, GLuint(i), _devices[i].bytes);
        glGetUnsignedBytevEXT(GL_DRIVER_UUID_EXT, _driver.bytes);
        DropErrors();
    }
    ~GlCardImporter() override
    {
        // Without its context the names stay: deleting them could delete another context's.
        const bool current = CurrentContext() == _context;
        if (current) Trim();
        RetirePending(current);
    }

    bool InContext() const override { return CurrentContext() == _context; }

    Result Copy(std::shared_ptr<prism::device::CardPicture> const &picture, HgiTextureHandle const &colour,
                HgiTextureHandle const &depth, std::string *reason) override
    {
        auto const &shared = picture->SharedMemory();
        if (CurrentContext() != _context) {
            *reason = "the viewport draws in another OpenGL context";
            return Result::Failed;
        }
        const bool sameDevice = std::ranges::any_of(_devices, [&](Uuid const &id) {
            return std::memcmp(id.bytes, shared.deviceId, sizeof(id.bytes)) == 0;
        });
        if (!sameDevice || std::memcmp(_driver.bytes, shared.driverId, sizeof(_driver.bytes)) != 0) {
            *reason = "the viewport draws on another graphics device";
            return Result::OtherDevice;
        }
        Release();
        if (_stuck) {
            *reason = "OpenGL does not end a copy on the card";
            return Result::Failed;
        }
        DropErrors();
        Import *import = Imported(*picture, reason);
        if (!import) return Result::Failed;
        if (!picture->TakeSignal()) return Result::Taken;
        glWaitSemaphoreEXT(import->semaphore, 1, &import->buffer, 0, nullptr, nullptr);
        const bool check = import->check.Due(picture->Samples(), bool(depth));
        const std::string_view fault = check ? Fault() : std::string_view();
        const GLsizei width = GLsizei(shared.width), height = GLsizei(shared.height);
        {
            const PixelState unpack(GL_PIXEL_UNPACK_BUFFER, 0);
            // What the textures hold already must not pass for a copy.
            const float noColour[4] = {CardCopyCheck::kNoColour, CardCopyCheck::kNoColour, CardCopyCheck::kNoColour,
                                       CardCopyCheck::kNoColour};
            const float noDepth = check ? CardCopyCheck::NoDepth(picture->Samples()) : 0.0f;
            if (check) glClearTexImage(TextureName(colour), 0, GL_RGBA, GL_FLOAT, noColour);
            if (check && depth) glClearTexImage(TextureName(depth), 0, GL_DEPTH_COMPONENT, GL_FLOAT, &noDepth);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, import->buffer);
            if (fault != "colour")
                glTextureSubImage2D(TextureName(colour), 0, 0, 0, width, height, GL_RGBA, GL_FLOAT,
                                    reinterpret_cast<void const *>(uintptr_t(shared.colourOffset)));
            if (depth) {
                // Through a buffer that OpenGL writes itself: straight from Vulkan's, NVIDIA's driver keeps
                // the depth of an earlier picture.
                const GLsizeiptr bytes = GLsizeiptr(width) * height * GLsizeiptr(sizeof(float));
                if (_depthBytes != bytes) {
                    glDeleteBuffers(1, &_depth);
                    glCreateBuffers(1, &_depth);
                    glNamedBufferStorage(_depth, bytes, nullptr, 0);
                    _depthBytes = bytes;
                }
                const bool stale = fault == "stale" && !import->check.Fresh();
                if (check && !stale) glClearNamedBufferData(_depth, GL_R32F, GL_RED, GL_FLOAT, &noDepth);
                if (fault != "depth" && !stale)
                    glCopyNamedBufferSubData(import->buffer, _depth, GLintptr(shared.depthOffset), 0, bytes);
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, _depth);
                glTextureSubImage2D(TextureName(depth), 0, 0, 0, width, height, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            }
        }
        const GLuint copied = check ? ReadSamples(TextureName(colour), depth ? TextureName(depth) : 0, width, height) : 0;
        GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        // The wait and the copy reach the card now, whenever the host swaps.
        glFlush();
        const GLenum error = glGetError();
        if (fence) _pending.push_back({fence, picture});
        if (error != GL_NO_ERROR || !fence) {
            glDeleteBuffers(1, &copied);
            picture->Retire();
            *reason = std::format("OpenGL error {:#x} in a copy on the card", unsigned(error));
            return Result::Failed;
        }
        if (!check) return Result::Copied;
        const bool inTime = fault != "late" && Ends(fence);
        const bool holds = inTime && Holds(copied, picture->Samples(), bool(depth), width, height, reason);
        glDeleteBuffers(1, &copied);
        DropErrors();
        if (!inTime) {
            if (!_late.Late()) return Result::Late;
            *reason = std::format("{} copies on the card in a row were late", LateCopies::kInARow);
            return Result::Failed;
        }
        _late.InTime();
        if (!holds) return Result::Wrong;
        import->check.Passed(picture->Samples(), bool(depth));
        return Result::Copied;
    }

    void Release() override
    {
        if (CurrentContext() != _context) return;
        Forget([](Import const &import) { return import.alive.expired(); });
        while (!_pending.empty()) {
            const GLenum state = glClientWaitSync(_pending.front().fence, 0, 0);
            if (state != GL_ALREADY_SIGNALED && state != GL_CONDITION_SATISFIED) break;
            glDeleteSync(_pending.front().fence);
            _pending.pop_front();
        }
        if (_pending.empty()) return;
        // A fence that never passes would keep every picture's memory in use.
        Pending &first = _pending.front();
        if (++first.looks < kStuckLooks || std::chrono::steady_clock::now() - first.begin < kStuckTime) return;
        _stuck = true;
        RetirePending(true);
    }

    void Trim() override
    {
        if (CurrentContext() != _context) return;
        Forget([](Import const &) { return true; });
        Release();
        DropErrors();
    }

    void ReadBack(HgiTextureHandle const &colour, HgiTextureHandle const &depth, std::vector<float> *colourPixels,
                  std::vector<float> *depthPixels) override
    {
        const PixelState pack(GL_PIXEL_PACK_BUFFER, 0);
        auto const size = colour->GetDescriptor().dimensions;
        const size_t pixels = size_t(size[0]) * size_t(size[1]);
        colourPixels->resize(pixels * 4);
        glGetTextureImage(TextureName(colour), 0, GL_RGBA, GL_FLOAT, GLsizei(pixels * 16), colourPixels->data());
        if (!depth) return;
        depthPixels->resize(pixels);
        glGetTextureImage(TextureName(depth), 0, GL_DEPTH_COMPONENT, GL_FLOAT, GLsizei(pixels * 4),
                          depthPixels->data());
    }

private:
    struct Uuid { GLubyte bytes[16] = {}; };
    static constexpr unsigned kStuckLooks = 64;
    static constexpr std::chrono::seconds kStuckTime{2};

    // Asks for the texture rows with samples, colour then depth: a buffer that the caller reads
    // and deletes after its fence.
    static GLuint ReadSamples(GLuint colour, GLuint depth, GLsizei width, GLsizei height)
    {
        constexpr unsigned side = prism::device::CardSamples::kSide;
        const GLsizei colourRow = width * 16, depthRow = width * 4;
        GLuint buffer = 0;
        glCreateBuffers(1, &buffer);
        glNamedBufferStorage(buffer, GLsizeiptr(side) * (colourRow + depthRow), nullptr, 0);
        const PixelState pack(GL_PIXEL_PACK_BUFFER, buffer);
        for (unsigned i = 0; i < side; ++i) {
            const GLint y = GLint(prism::device::CardSamples::Place(i, unsigned(height)));
            glGetTextureSubImage(colour, 0, 0, y, 0, width, 1, 1, GL_RGBA, GL_FLOAT, colourRow,
                                 reinterpret_cast<void *>(uintptr_t(i) * colourRow));
            if (depth)
                glGetTextureSubImage(depth, 0, 0, y, 0, width, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, depthRow,
                                     reinterpret_cast<void *>(uintptr_t(side) * colourRow + uintptr_t(i) * depthRow));
        }
        return buffer;
    }
    // Whether the card ends a checked copy in time.
    static bool Ends(GLsync fence)
    {
        const GLenum state = glClientWaitSync(fence, 0, std::chrono::nanoseconds(LateCopies::kLimit).count());
        return state == GL_ALREADY_SIGNALED || state == GL_CONDITION_SATISFIED;
    }
    // Whether the textures held the picture's samples. The copy has ended.
    static bool Holds(GLuint buffer, prism::device::CardSamples const &expected, bool depth, GLsizei width,
                      GLsizei height, std::string *reason)
    {
        using Samples = prism::device::CardSamples;
        std::vector<float> rows(size_t(Samples::kSide) * size_t(width) * 5);
        glGetNamedBufferSubData(buffer, 0, GLsizeiptr(rows.size() * sizeof(float)), rows.data());
        Samples copied;
        float const *const depths = rows.data() + size_t(Samples::kSide) * size_t(width) * 4;
        for (size_t sample = 0; sample < copied.depth.size(); ++sample) {
            const size_t row = sample / Samples::kSide * size_t(width);
            const size_t x = Samples::Place(unsigned(sample % Samples::kSide), unsigned(width));
            std::copy_n(rows.data() + 4 * (row + x), 4, copied.colour.data() + 4 * sample);
            copied.depth[sample] = depths[row + x];
        }
        const bool colours = CardCopyCheck::Holds(expected.colour, copied.colour, false);
        if (colours && (!depth || CardCopyCheck::Holds(expected.depth, copied.depth, true))) return true;
        *reason = std::format("the graphics driver changes the {} of a {}x{} picture copied on the card",
                              colours ? "depth" : "colour", width, height);
        return false;
    }

    // Lets go of the pictures that the card may still copy: their memory is not written again.
    void RetirePending(bool deleteFences)
    {
        for (Pending &pending : _pending) {
            pending.picture->Retire();
            if (deleteFences) glDeleteSync(pending.fence);
        }
        _pending.clear();
    }

    // OpenGL keeps a buffer that a copy still reads until it is done.
    void Forget(bool (*of)(Import const &))
    {
        std::erase_if(_imports, [&](Import &import) {
            if (!of(import)) return false;
            Delete(import);
            return true;
        });
        if (!_imports.empty() || !_depth) return;
        glDeleteBuffers(1, &_depth);
        _depth = 0;
        _depthBytes = 0;
    }

    static void Delete(Import &import)
    {
        if (import.buffer) glDeleteBuffers(1, &import.buffer);
        if (import.memory) glDeleteMemoryObjectsEXT(1, &import.memory);
        if (import.semaphore) glDeleteSemaphoresEXT(1, &import.semaphore);
        import = {};
    }

    Import *Imported(prism::device::CardPicture const &picture, std::string *reason)
    {
        auto const &shared = picture.SharedMemory();
        for (Import &import : _imports)
            if (import.id == shared.id) return &import;
        // Pictures of another size replace the ones before. OpenGL keeps a buffer that a copy
        // still reads until it is done.
        std::erase_if(_imports, [&](Import &import) {
            if (import.width == shared.width && import.height == shared.height && _imports.size() < 8) return false;
            Delete(import);
            return true;
        });
        SharedHandle memory, semaphore;
        if (!picture.ExportHandles(&memory, &semaphore, reason)) return nullptr;
        Import import;
        import.id = shared.id;
        import.width = shared.width;
        import.height = shared.height;
        import.alive = shared.alive;
        glCreateMemoryObjectsEXT(1, &import.memory);
        if (shared.dedicated) {
            const GLint yes = GL_TRUE;
            glMemoryObjectParameterivEXT(import.memory, GL_DEDICATED_MEMORY_OBJECT_EXT, &yes);
        }
        glGenSemaphoresEXT(1, &import.semaphore);
        // Each import has its own check: it decides who closes the handle.
        GLenum error = glGetError();
        auto imported = [&error](SharedHandle &handle) {
            error = glGetError();
            if (kImportTakesHandle && error == GL_NO_ERROR) handle.Release();
            return error == GL_NO_ERROR;
        };
        if (error == GL_NO_ERROR) {
            ImportMemory(import.memory, shared.allocationBytes, memory);
            if (imported(memory)) {
                ImportSemaphore(import.semaphore, semaphore);
                if (imported(semaphore)) {
                    glCreateBuffers(1, &import.buffer);
                    glNamedBufferStorageMemEXT(import.buffer, GLsizeiptr(shared.bytes), import.memory, 0);
                    error = glGetError();
                }
            }
        }
        if (error != GL_NO_ERROR) {
            Delete(import);
            DropErrors();
            *reason = std::format("OpenGL error {:#x} in importing a picture", unsigned(error));
            return nullptr;
        }
        _imports.push_back(import);
        return &_imports.back();
    }

    Context _context;
    std::vector<Uuid> _devices;
    Uuid _driver;
    std::vector<Import> _imports;
    GLuint _depth = 0; // the last picture's depth
    GLsizeiptr _depthBytes = 0;
    std::deque<Pending> _pending;
    bool _stuck = false; // a copy did not end
    LateCopies _late;
};

} // namespace

std::unique_ptr<CardImporter> CardImporter::Create(Hgi *hgi, std::string *reason, bool *notNow)
{
    if (notNow) *notNow = false;
    if (!hgi || hgi->GetAPIName() != HgiTokens->OpenGL) {
        *reason = "the viewport does not draw with OpenGL";
        if (notNow) *notNow = true;
        return nullptr;
    }
    if (!HasContext(CurrentContext())) {
        *reason = "the thread that draws has no OpenGL context";
        if (notNow) *notNow = true;
        return nullptr;
    }
    if (!GarchGLApiLoad() || !GARCH_GL_EXT_memory_object ||
        !GARCH_GL_EXT_semaphore || !ImportsHandles() || !GARCH_GL_VERSION_4_5) {
        *reason = "the viewport's OpenGL cannot import memory";
        return nullptr;
    }
    return std::make_unique<GlCardImporter>();
}

} // namespace prism::hydra

#elif !PRISM_HAS_HGI_METAL

namespace prism::hydra {

std::unique_ptr<CardImporter> CardImporter::Create(pxr::Hgi *, std::string *reason, bool *notNow)
{
    if (notNow) *notNow = true;
    *reason = "not on this platform";
    return nullptr;
}

} // namespace prism::hydra

#endif
