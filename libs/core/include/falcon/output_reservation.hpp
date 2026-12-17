#pragma once

#include <memory>
#include <string>

namespace falcon {

/// Holds exclusive ownership of one final output path for the lifetime of a
/// task and prepares its same-directory resumable temporary file.
class OutputReservation final {
public:
    static std::shared_ptr<OutputReservation> acquire(
        const std::string& final_path, bool allow_existing_final);

    ~OutputReservation();
    OutputReservation(const OutputReservation&) = delete;
    OutputReservation& operator=(const OutputReservation&) = delete;

    [[nodiscard]] const std::string& final_path() const noexcept;
    [[nodiscard]] const std::string& temporary_path() const noexcept;

private:
    struct Impl;
    explicit OutputReservation(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
