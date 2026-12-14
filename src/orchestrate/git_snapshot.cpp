#include "orchestrate/git_snapshot.hpp"

#include "core/process.hpp"

namespace hermit {

namespace {

ProcessResult runGit(const fs::path& root, const std::vector<std::string>& args, const fs::path& index) {
  std::vector<std::string> argv;
  if (!index.empty()) argv = {"env", "GIT_INDEX_FILE=" + index.string()};
  // Stable, script-friendly output regardless of the user's git config.
  for (const char* a : {"git", "-c", "core.quotepath=off", "-c", "core.safecrlf=false", "-c", "color.ui=never"}) argv.push_back(a);
  argv.insert(argv.end(), args.begin(), args.end());
  ProcessOptions opts;
  opts.cwd = root;
  opts.timeoutMs = 300000;
  opts.maxOutputBytes = 64u << 20;
  return runProcess(argv, opts);
}

bool isObjectId(const std::string& s) {
  if (s.size() != 40 && s.size() != 64) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

std::vector<std::string> nulSplit(const std::string& text) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start < text.size()) {
    std::size_t end = text.find('\0', start);
    if (end == std::string::npos) end = text.size();
    if (end > start) out.push_back(text.substr(start, end - start));
    start = end + 1;
  }
  return out;
}

}  // namespace

bool GitSnapshots::available(const fs::path& root) {
  try {
    ProcessResult r = runGit(root, {"rev-parse", "--is-inside-work-tree"}, {});
    return r.exitCode == 0 && str::trim(r.output) == "true";
  } catch (const std::exception&) {
    return false;
  }
}

GitSnapshots::GitSnapshots(fs::path root) : root_(std::move(root)) {
  Out gitDir = git({"rev-parse", "--absolute-git-dir"});
  if (gitDir.code != 0) throw GitError("not a git repository: " + root_.string());
  stateDir_ = fs::path(str::trim(gitDir.text)) / "hermit";
  std::error_code ec;
  fs::create_directories(stateDir_, ec);
  index_ = stateDir_ / ("index-" + randomHex(4));
}

GitSnapshots::Out GitSnapshots::git(const std::vector<std::string>& args, bool privateIndex) {
  ProcessResult r = runGit(root_, args, privateIndex ? index_ : fs::path());
  return {r.exitCode, std::move(r.output)};
}

std::string GitSnapshots::gitOk(const std::vector<std::string>& args, bool privateIndex) {
  Out out = git(args, privateIndex);
  if (out.code != 0) {
    std::string cmd = "git";
    for (const auto& a : args) cmd += " " + a;
    throw GitError(cmd + " failed: " + str::trim(out.text).substr(0, 500));
  }
  return out.text;
}

std::string GitSnapshots::snapshot() {
  std::error_code ec;
  fs::remove(index_, ec);
  // Start from HEAD (if any) so unchanged files are not re-hashed. Tracked
  // files are recorded even if ignored; untracked ignored files are not.
  if (git({"rev-parse", "--verify", "-q", "HEAD"}).code == 0) gitOk({"read-tree", "HEAD"}, true);
  // Interpreter caches show up as soon as tests run, even in repositories
  // without a .gitignore; they are never part of the work.
  gitOk({"add", "--all", "--", ".", ":(exclude,glob)**/__pycache__/**", ":(exclude,glob)**/*.pyc",
         ":(exclude,glob)**/.pytest_cache/**", ":(exclude,glob)**/.mypy_cache/**"},
        true);
  const std::string tree = str::trim(gitOk({"write-tree"}, true));
  fs::remove(index_, ec);
  if (!isObjectId(tree)) throw GitError("git write-tree returned an unexpected value: " + tree.substr(0, 80));
  return tree;
}

std::string GitSnapshots::diff(const std::string& fromTree, const std::string& toTree, bool statOnly) {
  std::vector<std::string> args = {"diff", "--no-ext-diff", "--find-renames"};
  args.push_back(statOnly ? "--stat" : "--unified=3");
  args.push_back(fromTree);
  args.push_back(toTree);
  return gitOk(args);
}

void GitSnapshots::restore(const std::string& tree) {
  if (!isObjectId(tree)) throw GitError("invalid snapshot id");
  const std::string current = snapshot();
  if (current == tree) return;
  // Files that exist now but not in the target snapshot.
  const std::string added = gitOk({"diff", "--name-only", "-z", "--no-renames", "--diff-filter=A", tree, current});
  for (const auto& rel : nulSplit(added)) {
    const fs::path p = root_ / rel;
    if (!fsutil::isWithin(root_, p)) continue;
    std::error_code ec;
    fs::remove(p, ec);
    // Drop directories that became empty, up to the root.
    for (fs::path dir = p.parent_path(); dir != root_ && fsutil::isWithin(root_, dir); dir = dir.parent_path())
      if (!fs::remove(dir, ec)) break;
  }
  // Write back the files that were changed or deleted since (only those, so
  // untouched files keep their mtimes and builds stay incremental).
  const std::string changed = gitOk({"diff", "--name-only", "-z", "--no-renames", "--diff-filter=DMT", tree, current});
  const auto paths = nulSplit(changed);
  if (paths.empty()) return;
  std::error_code ec;
  fs::remove(index_, ec);
  gitOk({"read-tree", tree}, true);
  for (std::size_t i = 0; i < paths.size(); i += 200) {
    std::vector<std::string> args = {"checkout-index", "--force", "--"};
    for (std::size_t j = i; j < paths.size() && j < i + 200; ++j) args.push_back(paths[j]);
    gitOk(args, true);
  }
  fs::remove(index_, ec);
}

}  // namespace hermit
