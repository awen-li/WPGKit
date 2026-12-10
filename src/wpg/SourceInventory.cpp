#include "ProgramConstruction.h"
#include "ProgramInputSupport.h"
#include "Profiling.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"
#include <array>

namespace wpgkit {
namespace {
using Digest = std::array<uint8_t, 32>;

llvm::Expected<Digest> digest(const std::string &path) {
  auto buffer = llvm::MemoryBuffer::getFile(path);
  if (!buffer)
    return llvm::createStringError(
        buffer.getError(), "cannot read inventory input: %s", path.c_str());
  llvm::SHA256 hash;
  hash.update((*buffer)->getBuffer());
  return hash.final();
}

class Definitions final : public clang::RecursiveASTVisitor<Definitions> {
public:
  Definitions(clang::ASTContext &context, std::string source,
              std::vector<SourceDefinition> &output)
      : names_(context), source_(std::move(source)), output_(output) {}

  bool shouldVisitTemplateInstantiations() const {
    return true;
  }

  bool VisitFunctionDecl(clang::FunctionDecl *decl) {
    if (decl->doesThisDeclarationHaveABody() && !decl->isDependentContext())
      add(decl, SourceDefinition::Kind::Function);
    return true;
  }

  bool VisitVarDecl(clang::VarDecl *decl) {
    if (decl->isFileVarDecl() &&
        !decl->getDeclContext()->isDependentContext() &&
        !decl->getDescribedVarTemplate() &&
        !llvm::isa<clang::VarTemplatePartialSpecializationDecl>(decl) &&
        !decl->getType()->isDependentType() &&
        decl->isThisDeclarationADefinition() != clang::VarDecl::DeclarationOnly)
      add(decl, SourceDefinition::Kind::Global);
    return true;
  }

private:
  void add(clang::NamedDecl *decl, SourceDefinition::Kind kind) {
    // Clang may visit the same instantiated variable both through its template
    // and through the enclosing declaration context.
    if (!seen_.insert(decl).second)
      return;
    std::vector<std::string> symbols;
    if (decl->isExternallyVisible()) {
      symbols = names_.getAllManglings(decl);
      if (symbols.empty())
        symbols.push_back(names_.getName(decl));
    }
    if (symbols.empty())
      symbols.emplace_back();
    const auto &manager = decl->getASTContext().getSourceManager();
    const auto location = manager.getSpellingLoc(decl->getLocation());
    for (auto &symbol : symbols)
      output_.push_back(
          {kind, decl->getQualifiedNameAsString(), std::move(symbol), source_,
           manager.getFilename(location).str(),
           location.isValid() ? manager.getFileOffset(location) : 0});
  }

  std::set<const clang::NamedDecl *>
      seen_; // Borrowed only during this TU scan.
  clang::ASTNameGenerator names_;
  std::string source_;
  std::vector<SourceDefinition> &output_;
};
} // namespace

struct SourceInventory::Data {
  std::vector<clang::tooling::CompileCommand> commands;
  std::vector<SourceDefinition> definitions;
  std::string provenance;
  std::map<std::string, Digest> inputs;
  bool scanned = false;
};

SourceInventory::SourceInventory(std::shared_ptr<const Data> data)
    : data_(std::move(data)) {}

llvm::Expected<SourceInventory>
SourceInventory::fromDatabase(const std::string &directory,
                              std::string provenance,
                              std::vector<SourceDefinition> definitions,
                              const std::vector<std::string> &selected) {
  if (provenance.empty())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "inventory provenance is required");
  auto database = input::loadDatabase(directory);
  if (!database)
    return database.takeError();
  auto data = std::make_shared<Data>();
  data->provenance = std::move(provenance);
  const auto base = std::filesystem::absolute(directory);
  const auto databasePath = (base / "compile_commands.json").string();
  auto fingerprint = digest(databasePath);
  if (!fingerprint)
    return fingerprint.takeError();
  data->inputs.emplace(databasePath, *fingerprint);
  std::set<std::string> requested;
  for (const auto &source : selected)
    requested.insert(input::resolved(base, source));
  std::set<std::string> sources;
  for (auto command : (*database)->getAllCompileCommands()) {
    command.Directory = input::resolved(base, command.Directory);
    command.Filename = input::resolved(command.Directory, command.Filename);
    if (!requested.empty() && !requested.contains(command.Filename))
      continue;
    if (!sources.insert(command.Filename).second)
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "ambiguous compilation command: %s",
                                     command.Filename.c_str());
    data->commands.push_back(std::move(command));
  }
  if (!requested.empty() && sources != requested)
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "selected source has no compilation command");
  if (sources.empty())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "inventory has no compilation commands");
  for (auto &definition : definitions) {
    definition.source = input::resolved(base, definition.source);
    if (!sources.contains(definition.source) || definition.name.empty() ||
        (definition.kind != SourceDefinition::Kind::Function &&
         definition.kind != SourceDefinition::Kind::Global))
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "invalid definition inventory record");
  }
  data->definitions = std::move(definitions);
  return SourceInventory(std::move(data));
}

llvm::Expected<SourceInventory>
SourceInventory::scan(const std::string &directory, std::string provenance,
                      Profiler *profiler,
                      const std::vector<std::string> &sources) {
  Profiler::Scope phase(profiler, "inventory_scan");
  auto base = fromDatabase(directory, std::move(provenance), {}, sources);
  if (!base)
    return base.takeError();
  auto data = std::make_shared<Data>(*base->data_);
  for (const auto &command : data->commands) {
    auto unit = input::parseUnit(command, profiler);
    if (!unit)
      return unit.takeError();
    auto &context = (*unit)->getASTContext();
    Definitions visitor(context, command.Filename, data->definitions);
    if (!visitor.TraverseDecl(context.getTranslationUnitDecl()))
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "definition inventory traversal failed");
    const auto &manager = context.getSourceManager();
    for (auto it = manager.fileinfo_begin(); it != manager.fileinfo_end();
         ++it) {
      const auto path =
          input::resolved(command.Directory, it->first.getName().str());
      auto fingerprint = digest(path);
      if (!fingerprint)
        return fingerprint.takeError();
      const auto [found, inserted] = data->inputs.emplace(path, *fingerprint);
      if (!inserted && found->second != *fingerprint)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "inventory input changed during scan: %s", path.c_str());
    }
    input::releaseAST(*unit, profiler);
  }
  data->scanned = true;
  SourceInventory result(std::move(data));
  if (auto error = result.validate())
    return std::move(error);
  return result;
}

llvm::Error SourceInventory::validate() const {
  for (const auto &[path, expected] : data_->inputs) {
    auto actual = digest(path);
    if (!actual)
      return actual.takeError();
    if (*actual != expected)
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "stale source inventory: %s",
                                     path.c_str());
  }
  return llvm::Error::success();
}

const std::vector<clang::tooling::CompileCommand> &
SourceInventory::commands() const {
  return data_->commands;
}

const std::vector<SourceDefinition> &SourceInventory::definitions() const {
  return data_->definitions;
}

const std::string &SourceInventory::provenance() const {
  return data_->provenance;
}

bool SourceInventory::scanned() const {
  return data_->scanned;
}
} // namespace wpgkit
