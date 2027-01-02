#include <falcon/download.hpp>

#include <falcon/protocols/builtin_handlers.hpp>

namespace falcon {

std::unique_ptr<DownloadEngine> create_download_engine() {
    return create_download_engine(EngineConfig{});
}

std::unique_ptr<DownloadEngine> create_download_engine(const EngineConfig& config) {
    auto engine = std::make_unique<DownloadEngine>(config);
    engine->register_builtin_handlers(register_builtin_protocol_handlers);
    return engine;
}  // GCOVR_EXCL_LINE

} // namespace falcon
