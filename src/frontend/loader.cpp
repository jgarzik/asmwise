#include "frontend/loader.hpp"

#include "diag_table.hpp"
#include "frontend/lexer.hpp"
#include "frontend/parser.hpp"

#include <format>
#include <fstream>
#include <sstream>

namespace aw::fe {

ModuleLoader::ModuleLoader(SourceManager& sm, AstContext& ast, DiagEngine& diag,
                           std::vector<std::string> include_dirs)
    : sm_(sm), ast_(ast), diag_(diag), include_dirs_(std::move(include_dirs)) {}

std::optional<std::filesystem::path> ModuleLoader::find_import(
    std::string_view rel_path, const std::filesystem::path& from_dir) const {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p(rel_path);
    if (p.is_absolute() && fs::exists(p, ec) && !ec) {
        fs::path canon = fs::weakly_canonical(p, ec);
        return ec ? p : canon;
    }

    ec.clear();
    fs::path local = from_dir / p;
    if (fs::exists(local, ec) && !ec) {
        fs::path canon = fs::weakly_canonical(local, ec);
        return ec ? local : canon;
    }

    for (const auto& inc : include_dirs_) {
        ec.clear();
        fs::path cand = fs::path(inc) / p;
        if (fs::exists(cand, ec) && !ec) {
            fs::path canon = fs::weakly_canonical(cand, ec);
            return ec ? cand : canon;
        }
    }
    return std::nullopt;
}

Result<uint32_t> ModuleLoader::load_file(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path canonical_p = fs::weakly_canonical(path, ec);
    std::string key = ec ? path : canonical_p.string();

    if (auto it = path_to_idx_.find(key); it != path_to_idx_.end()) {
        return it->second;
    }
    if (active_stack_.contains(key)) {
        return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0101), SourceSpan{},
                                      std::format("cyclic module import involving '{}'", path)));
    }

    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0100), SourceSpan{},
                                      std::format("cannot open source file '{}'", path)));
    }
    auto sz = ifs.tellg();
    std::string content;
    if (sz > 0) {
        content.resize(static_cast<std::size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        ifs.read(content.data(), sz);
        content.resize(static_cast<std::size_t>(ifs.gcount()));
    } else if (sz < 0) {
        ifs.clear();
        std::ostringstream ss;
        ss << ifs.rdbuf();
        content = std::move(ss).str();
    }
    FileId fid = sm_.add_file(path, std::move(content));
    return parse_and_resolve_imports(fid, key, canonical_p.parent_path());
}

Result<uint32_t> ModuleLoader::load_memory(const std::string& virtual_path, std::string content) {
    namespace fs = std::filesystem;
    if (auto it = path_to_idx_.find(virtual_path); it != path_to_idx_.end()) {
        return it->second;
    }
    FileId fid = sm_.add_file(virtual_path, std::move(content));
    return parse_and_resolve_imports(fid, virtual_path, fs::path(virtual_path).parent_path());
}

Result<uint32_t> ModuleLoader::parse_and_resolve_imports(
    FileId fid, const std::string& canonical, const std::filesystem::path& base_dir) {
    active_stack_.insert(canonical);

    Lexer lex(sm_, fid, diag_);
    auto toks = lex.tokenize();
    std::vector<DeclId> decls;
    Parser parser(toks, ast_, diag_);
    parser.parse_file(decls);

    uint32_t my_idx = static_cast<uint32_t>(modules_.size());
    modules_.push_back(LoadedModule{fid, canonical, decls, {}});
    path_to_idx_.emplace(canonical, my_idx);

    std::vector<uint32_t> imported;
    for (DeclId did : decls) {
        if (auto* imp = std::get_if<ImportDecl>(&ast_.decls[did].kind)) {
            auto found = find_import(imp->path, base_dir);
            if (!found) {
                diag_.error(gen::diag_id(gen::DiagCode::E0100), ast_.decls[did].span,
                            std::format("imported file '{}' not found", imp->path));
                continue;
            }
            std::string imp_key = found->string();
            if (active_stack_.contains(imp_key)) {
                diag_.error(gen::diag_id(gen::DiagCode::E0101), ast_.decls[did].span,
                            std::format("cyclic import of '{}'", imp->path));
                continue;
            }
            auto res = load_file(imp_key);
            if (res.has_value()) {
                imported.push_back(*res);
            }
        }
    }
    modules_[my_idx].imported_module_indices = std::move(imported);
    active_stack_.erase(canonical);
    return my_idx;
}

}  // namespace aw::fe
