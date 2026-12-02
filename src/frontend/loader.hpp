#pragma once

#include "core/diag.hpp"
#include "core/source.hpp"
#include "frontend/ast.hpp"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aw::fe {

struct LoadedModule {
    FileId file = FileId::invalid();
    std::string canonical_path;
    std::vector<DeclId> decls;
    std::vector<uint32_t> imported_module_indices;
};

class ModuleLoader {
public:
    ModuleLoader(SourceManager& sm, AstContext& ast, DiagEngine& diag,
                 std::vector<std::string> include_dirs = {});

    // Load from file on disk; returns root module index or invalid on fatal I/O error.
    [[nodiscard]] Result<uint32_t> load_file(const std::string& path);

    // Load from in-memory source (useful for unit tests / stdin).
    [[nodiscard]] Result<uint32_t> load_memory(const std::string& virtual_path,
                                               std::string content);

    [[nodiscard]] std::span<const LoadedModule> modules() const noexcept { return modules_; }

private:
    Result<uint32_t> parse_and_resolve_imports(FileId fid, const std::string& canonical,
                                               const std::filesystem::path& base_dir);
    std::optional<std::filesystem::path> find_import(std::string_view rel_path,
                                                     const std::filesystem::path& from_dir) const;

    SourceManager& sm_;
    AstContext& ast_;
    DiagEngine& diag_;
    std::vector<std::string> include_dirs_;
    std::vector<LoadedModule> modules_;
    std::unordered_map<std::string, uint32_t> path_to_idx_;
    std::unordered_set<std::string> active_stack_;
};

}  // namespace aw::fe
