// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_REF_DECORATIONS_H
#define GEL_REF_DECORATIONS_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "gel/commands/git_peel_tags.h"
#include "gel/commands/git_refs.h"

// Branch, tag and stash labels for commits, loaded separately from git log.
// Letting git log decorate its output (%d) makes it read every ref's object
// before printing the first commit, which takes seconds on a cold cache in
// repositories with many refs. Instead, refs are listed by GitRefs and
// annotated tags are resolved to their commits in the background by
// GitPeelTags. Both stream their results, so labels show up as soon as they
// are available. Resolved tags are cached, so later refreshes only resolve new
// tags.
class RefDecorations {
 public:
  struct BranchInfo {
    std::string name;
    bool is_remote = false;
  };

  struct Decoration {
    std::vector<std::string> tags;
    std::vector<BranchInfo> branches;
    // True when "refs/stash" points here, i.e. the tip of the stash stack.
    bool is_stash = false;
  };

  // What "git show" prints of an annotated tag, without the signature.
  struct TagMessage {
    // False while loading.
    bool loaded = false;
    // "Name <email>", empty if the tag has no tagger.
    std::string tagger;
    // Local time, as in the commit list.
    std::string date;
    // Cut to a size that fits a tooltip.
    std::string message;
    bool truncated = false;
  };

  explicit RefDecorations(std::function<void(bool)> busy_callback);
  ~RefDecorations();

  RefDecorations(RefDecorations const&) = delete;
  RefDecorations& operator=(RefDecorations const&) = delete;

  // Starts reloading the refs and the remotes.
  void Run();

  // Main thread: merges new data from the background workers.
  void Update();

  // Returns the labels for |commit|, or nullptr if it has none.
  const Decoration* Find(const std::string& commit) const;

  // True if tag |name| is an annotated tag, i.e. points to a tag object, as
  // of the last refresh. False for a tag not resolved yet, whose label isn't
  // shown on a commit.
  bool IsAnnotatedTag(const std::string& name) const;

  // The tagger, date and message of annotated tag |name|, read in the
  // background on the first call. Null if it isn't an annotated tag (see
  // IsAnnotatedTag()). Left empty if it couldn't be read.
  const TagMessage* GetTagMessage(const std::string& name);

  // Ref |name| of |kind|, short as listed, as a revision for git commands:
  // |name|, or the full ref name if a ref of another kind has the same short
  // name, which git could take instead (e.g. tag "v1" rather than branch
  // "v1"). The full name only when needed, as git puts the name as given in
  // messages, e.g. "Merge branch 'refs/heads/v1'".
  std::string RevisionName(GitRefs::Ref::Kind kind,
                           const std::string& name) const;

  // The checked-out branch, empty when HEAD is detached.
  const std::string& head_branch() const { return head_branch_; }

  // The remote-tracking branch local branch |branch| tracks, e.g.
  // "origin/main". Empty if it has none or it doesn't exist.
  const std::string& GetUpstream(const std::string& branch) const;

  // Names of the remotes, as listed by "git remote".
  const std::vector<std::string>& remotes() const { return remotes_; }
  // Set once "git remote" has listed |remotes()|.
  bool remotes_known() const { return remotes_known_; }

  // True when there is a stash, i.e. "refs/stash" exists.
  bool has_stash() const { return refs_.contains({Ref::Kind::kStash, {}}); }

  // Objects whose labels changed since the last call, moved into |objects|.
  // Mostly commits; an annotated tag not resolved yet is keyed by its tag
  // object. Lets a consumer that caches something derived from the labels
  // (e.g. the commit search) refresh just those.
  void ConsumeChangedObjects(std::vector<std::string>& objects) {
    objects.swap(changed_objects_);
    changed_objects_.clear();
  }

 private:
  using Ref = GitRefs::Ref;

  struct RefKey {
    Ref::Kind kind;
    std::string name;

    bool operator==(const RefKey&) const = default;
  };

  struct RefKeyHash {
    size_t operator()(const RefKey& key) const {
      return std::hash<std::string>()(key.name) ^ static_cast<size_t>(key.kind);
    }
  };

  struct RefState {
    // The object the ref points to.
    std::string object;
    // The GitRefs run that last listed the ref.
    uint32_t generation = 0;
  };

  GitRefs git_refs_;
  GitPeelTags git_peel_tags_;

  // Labels keyed by commit. Annotated tags stay keyed by their tag object
  // until resolved.
  std::unordered_map<std::string, Decoration> decorations_;
  std::string head_branch_;
  // Local branch -> the remote-tracking branch it tracks.
  std::unordered_map<std::string, std::string> upstreams_;

  // All known refs. Refs not listed again by a completed GitRefs run have been
  // deleted and their labels are removed.
  std::unordered_map<RefKey, RefState, RefKeyHash> refs_;

  // Tag object -> peeled object. Empty if it could not be resolved. Persists
  // across runs since tag objects are immutable.
  std::unordered_map<std::string, std::string> peeled_;

  // Tag object -> its message, for the tags GetTagMessage() was called for.
  // Kept, as tag objects are immutable.
  std::unordered_map<std::string, TagMessage> tag_messages_;

  // State of the current GitRefs run.
  uint32_t generation_ = 0;
  size_t refs_consumed_ = 0;
  bool run_complete_ = false;
  std::string run_head_branch_;
  std::unordered_map<std::string, std::string> run_upstreams_;
  std::vector<std::string> unresolved_;
  std::unordered_set<std::string> unresolved_set_;

  // Number of results of the current GitPeelTags run already applied.
  size_t peeled_consumed_ = 0;

  // See ConsumeChangedObjects().
  std::vector<std::string> changed_objects_;

  std::vector<std::string> remotes_;
  bool remotes_known_ = false;
  // Dropped by replies of the remotes query outliving this object.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  void ApplyRef(const Ref& ref);
  void OnRunComplete();

  // Returns the commit the labels of refs pointing to |object| are shown on.
  const std::string& Locate(const std::string& object) const;
  // The result may refer to |object|, so it must outlive the call.
  const std::string& Locate(std::string&& object) const = delete;

  void AddLabel(const std::string& object, const RefKey& key);
  void RemoveLabel(const std::string& object, const RefKey& key);

  // Moves the labels keyed by tag object |object| to |peeled|.
  void ApplyPeeled(const std::string& object, const std::string& peeled);
};

#endif  // GEL_REF_DECORATIONS_H
