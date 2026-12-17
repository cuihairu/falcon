#include <falcon/download.hpp>

#include <falcon/protocols/builtin_handlers.hpp>

namespace falcon {

std::unique_ptr<DownloadEngine> create_download_engine() {
    auto engine = std::make_unique<DownloadEngine>();
    engine->register_builtin_handlers(register_builtin_protocol_handlers);
    return engine;
}

} // namespace falcon
