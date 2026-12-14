// Benign, independent upstream evidence/performance driver; not a production
// CLI.
#include "CallGraphPTA.h"
#include "ProjectionFingerprint.h"
#include "InterCFG.h"
#include "Profiling.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/resource.h>

using namespace wpgkit;
using Clock = std::chrono::steady_clock;

namespace {
std::uint64_t ns(Clock::time_point begin) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() -
                                                              begin)
      .count();
}

llvm::json::Object queryCosts(const CallGraphResult &g) {
  std::vector<DataNodeId> ids;
  std::uint64_t counts[3] = {}, sink = 0;
  unsigned sampled[11] = {};
  const auto legacyCount = g.dataFlow->nodes().size() -
                           g.dataFlow->pointerProjectionStats().addedNodes;
  for (std::size_t i = 0; i < g.dataFlow->nodes().size(); ++i) {
    auto id = DataNodeId{i + 1};
    auto p = g.pointerTargets(id);
    ++counts[unsigned(p.status)];
    const auto kind = g.dataFlow->nodes()[i].kind;
    const bool relevant =
        kind == DataNodeKind::Argument || kind == DataNodeKind::Definition ||
        kind == DataNodeKind::Parameter || kind == DataNodeKind::Return ||
        kind == DataNodeKind::Memory;
    if (i < legacyCount && relevant && sampled[unsigned(kind)] < 8) {
      ids.push_back(id);
      ++sampled[unsigned(kind)];
    }
  }
  llvm::json::Object result;
  llvm::json::Array queryIds;
  for (auto id : ids)
    queryIds.push_back(std::int64_t(id.value()));
  result["ids"] = std::move(queryIds);
  for (bool enumerate : {false, true}) {
    const auto begin = Clock::now();
    for (unsigned repeat = 0; repeat < 500; ++repeat)
      for (auto id : ids) {
        auto p = g.pointerTargets(id);
        sink += p.targets.size() + p.reasons + unsigned(p.status);
        if (enumerate)
          for (auto target : p.targets)
            sink += target.value();
      }
    result[enumerate ? "enumeration_ns" : "lookup_ns"] =
        std::int64_t(ns(begin));
  }
  result["queries_per_measurement"] = std::int64_t(ids.size() * 500);
  result["unavailable"] = std::int64_t(counts[0]);
  result["partial"] = std::int64_t(counts[1]);
  result["complete"] = std::int64_t(counts[2]);
  result["checksum"] = std::to_string(sink);
  return result;
}
} // namespace

int main(int argc, char **argv) {
  if (argc != 3)
    return 2;
  const bool enabled = std::string(argv[1]) == "on";
  std::ifstream file(argv[2]);
  std::stringstream code;
  code << file.rdbuf();
  Profiler profiler;
  const auto begin = Clock::now();
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      code.str(), {"-std=c++20"}, "benign.cpp");
  if (!ast || ast->getDiagnostics().hasErrorOccurred())
    return 1;
  CallGraphSession session(&profiler, {}, {},
                           {.retainPointerTargets = enabled});
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = std::move(session).finalize({"entry"});
  if (!result) {
    std::cerr << llvm::toString(result.takeError());
    return 1;
  }
  const auto elapsed = ns(begin);
  rusage usage{};
  getrusage(RUSAGE_SELF, &usage);
  auto stats = result->dataFlow->pointerProjectionStats();
  llvm::json::Object out{
      {"enabled", enabled},
      {"elapsed_ns", std::int64_t(elapsed)},
      {"peak_rss_kib", std::int64_t(usage.ru_maxrss)},
      {"graph_fingerprint",
       projection_test::fingerprint(*result, result->dataFlow->nodes().size() -
                                                 stats.addedNodes)},
      {"V", std::int64_t(stats.values)},
      {"P", std::int64_t(stats.sets)},
      {"T", std::int64_t(stats.targets)},
      {"O", std::int64_t(stats.addedNodes)},
      {"projection_capacity_bytes", std::int64_t(stats.allocatedBytes)},
      {"added_node_bytes", std::int64_t(stats.addedNodeBytes)},
      {"graph_node_capacity_bytes", std::int64_t(stats.graphNodeCapacityBytes)},
      {"constraints", std::int64_t(result->statistics.pointerConstraints)},
      {"processed_constraints",
       std::int64_t(result->statistics.processedPointerConstraints)},
      {"pta_nodes", std::int64_t(result->pointerStorage.nodes)},
      {"pta_targets", std::int64_t(result->pointerStorage.targetRelations)},
      {"query", queryCosts(*result)}};
  llvm::json::Object phases;
  for (const auto &s : profiler.statistics())
    phases[s.component] = std::int64_t(s.elapsedNanoseconds);
  out["phases_ns"] = std::move(phases);
  llvm::outs() << llvm::json::Value(std::move(out)) << '\n';
}
