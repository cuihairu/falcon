#include <falcon/download_output.hpp>

#include <falcon/positioned_output.hpp>

namespace falcon {

namespace {

class FileOutput final : public IDownloadOutput {
public:
    explicit FileOutput(const std::filesystem::path& path) : output_(path) {}

    void write_at(std::uint64_t offset, const void* data, std::size_t size) override {
        output_.write_at(offset, data, size);
    }
    void flush_durable() override { output_.flush_durable(); }
    [[nodiscard]] Bytes written_bytes() const override { return output_.written_bytes(); }

private:
    PositionedOutput output_;
};

} // namespace

std::unique_ptr<IDownloadOutput> make_file_output(const std::filesystem::path& path) {
    return std::make_unique<FileOutput>(path);
}

} // namespace falcon
