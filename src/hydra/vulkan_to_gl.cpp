#include "vulkan_to_gl.h"

#include "device/card_picture.h"

#if defined(_WIN32)

#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/hgi/tokens.h>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {

namespace {

// One memory of the device as OpenGL objects.
struct Import {
    uint64_t id = 0;
    unsigned width = 0, height = 0;
    GLuint memory = 0, buffer = 0, semaphore = 0;
    std::weak_ptr<const void> alive; // the device's side
};
// A copy that the card may still run.
struct Pending {
    GLsync fence = nullptr;
    std::shared_ptr<prism::device::CardPicture> picture;
    std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    unsigned looks = 0;
};

// The unpack state that a copy from a buffer needs, and the host's again after it.
class UnpackState {
public:
    explicit UnpackState(GLuint buffer)
    {
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &_buffer);
        for (size_t i = 0; i < std::size(kNames); ++i) {
            glGetIntegerv(kNames[i], &_values[i]);
            glPixelStorei(kNames[i], kNames[i] == GL_UNPACK_ALIGNMENT ? 4 : 0);
        }
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
    }
    ~UnpackState()
    {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, GLuint(_buffer));
        for (size_t i = 0; i < std::size(kNames); ++i) glPixelStorei(kNames[i], _values[i]);
    }

private:
    static constexpr GLenum kNames[] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
                                        GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST};
    GLint _buffer = 0;
    GLint _values[std::size(kNames)] = {};
};

GLuint TextureName(HgiTextureHandle const &texture) { return GLuint(texture->GetRawResource()); }

// Errors of the host's own calls are not this copy's.
void DropErrors()
{
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
}

class GlCardImporter final : public CardImporter {
public:
    GlCardImporter() : _context(wglGetCurrentContext())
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
        const bool current = wglGetCurrentContext() == _context;
        if (current) Trim();
        RetirePending(current);
    }

    Result Copy(std::shared_ptr<prism::device::CardPicture> const &picture, HgiTextureHandle const &colour,
                HgiTextureHandle const &depth, std::string *reason) override
    {
        auto const &shared = picture->SharedMemory();
        if (wglGetCurrentContext() != _context) {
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
        Import const *import = Imported(*picture, reason);
        if (!import) return Result::Failed;
        if (!picture->TakeSignal()) return Result::Taken;
        glWaitSemaphoreEXT(import->semaphore, 1, &import->buffer, 0, nullptr, nullptr);
        {
            const UnpackState unpack(import->buffer);
            const GLsizei width = GLsizei(shared.width), height = GLsizei(shared.height);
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
                glCopyNamedBufferSubData(import->buffer, _depth, GLintptr(shared.depthOffset), 0, bytes);
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, _depth);
                glTextureSubImage2D(TextureName(depth), 0, 0, 0, width, height, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            }
        }
        GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        // The wait and the copy reach the card now, whenever the host swaps.
        glFlush();
        const GLenum error = glGetError();
        if (fence) _pending.push_back({fence, picture});
        if (error == GL_NO_ERROR && fence) return Result::Copied;
        picture->Retire();
        *reason = std::format("OpenGL error {:#x} in a copy on the card", unsigned(error));
        return Result::Failed;
    }

    void Release() override
    {
        if (wglGetCurrentContext() != _context) return;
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
        if (wglGetCurrentContext() != _context) return;
        Forget([](Import const &) { return true; });
        Release();
        DropErrors();
    }

    void ReadBack(HgiTextureHandle const &colour, HgiTextureHandle const &depth, std::vector<float> *colourPixels,
                  std::vector<float> *depthPixels) override
    {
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

    Import const *Imported(prism::device::CardPicture const &picture, std::string *reason)
    {
        auto const &shared = picture.SharedMemory();
        for (Import const &import : _imports)
            if (import.id == shared.id) return &import;
        // Pictures of another size replace the ones before. OpenGL keeps a buffer that a copy
        // still reads until it is done.
        std::erase_if(_imports, [&](Import &import) {
            if (import.width == shared.width && import.height == shared.height && _imports.size() < 8) return false;
            Delete(import);
            return true;
        });
        void *memory = nullptr, *semaphore = nullptr;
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
        glImportMemoryWin32HandleEXT(import.memory, shared.allocationBytes, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT, memory);
        glCreateBuffers(1, &import.buffer);
        glNamedBufferStorageMemEXT(import.buffer, GLsizeiptr(shared.bytes), import.memory, 0);
        glGenSemaphoresEXT(1, &import.semaphore);
        glImportSemaphoreWin32HandleEXT(import.semaphore, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT, semaphore);
        CloseHandle(memory);
        CloseHandle(semaphore);
        if (const GLenum error = glGetError(); error != GL_NO_ERROR) {
            Delete(import);
            *reason = std::format("OpenGL error {:#x} in importing a picture", unsigned(error));
            return nullptr;
        }
        _imports.push_back(import);
        return &_imports.back();
    }

    HGLRC _context = nullptr;
    std::vector<Uuid> _devices;
    Uuid _driver;
    std::vector<Import> _imports;
    GLuint _depth = 0; // the last picture's depth
    GLsizeiptr _depthBytes = 0;
    std::deque<Pending> _pending;
    bool _stuck = false; // a copy did not end
};

} // namespace

std::unique_ptr<CardImporter> CardImporter::Create(Hgi *hgi, std::string *reason)
{
    if (!hgi || hgi->GetAPIName() != HgiTokens->OpenGL) {
        *reason = "the viewport does not draw with OpenGL";
        return nullptr;
    }
    if (!wglGetCurrentContext() || !GarchGLApiLoad() || !GARCH_GL_EXT_memory_object ||
        !GARCH_GL_EXT_memory_object_win32 || !GARCH_GL_EXT_semaphore || !GARCH_GL_EXT_semaphore_win32 ||
        !GARCH_GL_VERSION_4_5) {
        *reason = "the viewport's OpenGL cannot import memory";
        return nullptr;
    }
    return std::make_unique<GlCardImporter>();
}

} // namespace prism::hydra

#else

namespace prism::hydra {

std::unique_ptr<CardImporter> CardImporter::Create(pxr::Hgi *, std::string *reason)
{
    *reason = "not on this platform";
    return nullptr;
}

} // namespace prism::hydra

#endif
