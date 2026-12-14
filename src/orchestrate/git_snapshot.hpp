// Invisible checkpoints of a git working tree.
//
// A snapshot is a git tree object of every non-ignored file in the working
// tree, written through a private index file. Nothing is committed and the
// user's index, branch, stash and reflog are left alone; unreachable trees are
// cleaned up by git gc like any other loose object.
#pragma once

#include <string>
#include <vector>

#include "core/util.hpp"

namespace hermit {

class GitError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class GitSnapshots {
 public:
  explicit GitSnapshots(fs::path root);

  // True when root is inside a git work tree and git is available.
  static bool available(const fs::path& root);

  // Returns the tree id of the current working tree. Throws GitError.
  std::string snapshot();
  // Unified diff from one snapshot to another.
  std::string diff(const std::string& fromTree, const std::string& toTree, bool statOnly = false);
  // Makes the working tree match `tree` for every non-ignored file: files
  // created since are removed, changed and deleted files are restored.
  void restore(const std::string& tree);
  // Where hermit keeps its scratch files (inside .git, never committed).
  const fs::path& stateDir() const { return stateDir_; }

 private:
  struct Out {
    int code;
    std::string text;
  };
  Out git(const std::vector<std::string>& args, bool privateIndex = false);
  std::string gitOk(const std::vector<std::string>& args, bool privateIndex = false);

  fs::path root_;
  fs::path stateDir_;
  fs::path index_;
};

}  // namespace hermit
