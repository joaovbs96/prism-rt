#include "cached_document.h"
#include "material_resource.h"

namespace prism::materialx::resource_detail {

std::shared_ptr<void> LockPublication(const std::filesystem::path& path)
{
    try {
        return std::make_shared<PublicationLock>(path);
    } catch (const std::exception&) {
        return {};
    }
}

} // namespace prism::materialx::resource_detail
