#pragma once

#include <string>

namespace falcon {

/// Publishes a completed temporary file through a durable intent. Sources in
/// another directory are copied to a destination-side staging file first.
/// The intent remains beside the destination after publication until complete()
/// acknowledges the durable task completion record. recover() reconciles an
/// interrupted publication.
class OutputCommitter final {
public:
    /// Commit source_path to final_path. Returns true if this call published
    /// the file or found that a previous commit already published it.
    static bool commit(const std::string& source_path,
                       const std::string& final_path,
                       std::string* error = nullptr);

    /// Remove the durable intent after the task completion record is durable.
    static bool complete(const std::string& final_path,
                         std::string* error = nullptr);

    /// Resume a pending publication described by final_path's intent file.
    /// keep_intent is for callers that must persist task completion first.
    static bool recover(const std::string& final_path,
                        std::string* error = nullptr,
                        bool keep_intent = false);
};

} // namespace falcon
