// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ref_decorations.h"

#include <algorithm>

#include "base/exec.h"
#include "third_party/kaliber/base/thread_pool.h"

namespace {

// Lists the remotes with "git remote", which also sees remotes from included
// config files. Blocks: for background threads.
std::vector<std::string> ListRemotes() {
  Exec exec;
  if (!exec.Start({"git", "remote"}))
    return {};
  while (exec.Poll()) {
  }
  if (exec.GetStatus() != Exec::Status::EXITED || exec.GetResult() != 0)
    return {};
  const std::string& out = exec.GetOut();
  std::vector<std::string> remotes;
  size_t pos = 0;
  while (pos < out.size()) {
    size_t nl = out.find('\n', pos);
    if (nl == std::string::npos)
      nl = out.size();
    std::string name = out.substr(pos, nl - pos);
    while (!name.empty() && name.back() == '\r')
      name.pop_back();
    if (!name.empty())
      remotes.push_back(std::move(name));
    pos = nl + 1;
  }
  return remotes;
}

}  // namespace

RefDecorations::RefDecorations(std::function<void(bool)> busy_callback)
    : git_refs_(busy_callback), git_peel_tags_(busy_callback) {}

RefDecorations::~RefDecorations() = default;

void RefDecorations::Run() {
  git_refs_.Run();
  std::weak_ptr<bool> alive = alive_;
  base::ThreadPool::Get().PostTaskAndReplyWithResult<std::vector<std::string>>(
      HERE, ListRemotes, [this, alive](std::vector<std::string> remotes) {
        if (alive.expired())
          return;
        remotes_ = std::move(remotes);
        remotes_known_ = true;
      });
}

void RefDecorations::Update() {
  git_refs_.Update();
  if (git_refs_.DidClear()) {
    ++generation_;
    refs_consumed_ = 0;
    run_complete_ = false;
    run_head_branch_.clear();
    run_upstreams_.clear();
    unresolved_.clear();
    unresolved_set_.clear();
  }
  auto refs = git_refs_.GetRefs();
  for (; refs_consumed_ < refs.size(); ++refs_consumed_)
    ApplyRef(refs[refs_consumed_]);
  if (!run_complete_ && git_refs_.IsComplete()) {
    run_complete_ = true;
    OnRunComplete();
  }

  git_peel_tags_.Update();
  if (git_peel_tags_.DidClear())
    peeled_consumed_ = 0;
  auto peeled = git_peel_tags_.GetPeeled();
  for (; peeled_consumed_ < peeled.size(); ++peeled_consumed_) {
    const auto& [object, target] = peeled[peeled_consumed_];
    // A superseded run may have resolved the object already.
    if (peeled_.try_emplace(object, target).second)
      ApplyPeeled(object, target);
  }
}

bool RefDecorations::IsAnnotatedTag(const std::string& name) const {
  auto ref = refs_.find({Ref::Kind::kTag, name});
  if (ref == refs_.end())
    return false;
  // A lightweight tag's object peels to itself.
  auto peeled = peeled_.find(ref->second.object);
  return peeled != peeled_.end() && !peeled->second.empty() &&
         peeled->second != ref->second.object;
}

std::string RefDecorations::RevisionName(Ref::Kind kind,
                                         const std::string& name) const {
  constexpr std::pair<Ref::Kind, const char*> kPrefixes[] = {
      {Ref::Kind::kTag, "refs/tags/"},
      {Ref::Kind::kBranch, "refs/heads/"},
      {Ref::Kind::kRemoteBranch, "refs/remotes/"}};
  const char* prefix = nullptr;
  bool ambiguous = false;
  for (const auto& [k, p] : kPrefixes) {
    if (k == kind)
      prefix = p;
    else if (refs_.contains({k, name}))
      ambiguous = true;
  }
  return ambiguous && prefix ? prefix + name : name;
}

const RefDecorations::Decoration* RefDecorations::Find(
    const std::string& commit) const {
  if (decorations_.empty())
    return nullptr;
  auto it = decorations_.find(commit);
  return it == decorations_.end() ? nullptr : &it->second;
}

const std::string& RefDecorations::GetUpstream(
    const std::string& branch) const {
  static const std::string kNone;
  auto it = upstreams_.find(branch);
  if (it == upstreams_.end())
    return kNone;
  // The upstream stays configured after its remote branch is deleted.
  if (!refs_.contains({Ref::Kind::kRemoteBranch, it->second}))
    return kNone;
  return it->second;
}

void RefDecorations::ApplyRef(const Ref& ref) {
  RefKey key{ref.kind, ref.name};
  auto [it, inserted] = refs_.try_emplace(key);
  RefState& state = it->second;
  if (inserted || state.object != ref.object) {
    if (!inserted)
      RemoveLabel(state.object, key);
    state.object = ref.object;
    AddLabel(state.object, key);
  }
  state.generation = generation_;

  if (ref.is_head) {
    head_branch_ = ref.name;
    run_head_branch_ = ref.name;
  }
  if (!ref.upstream.empty()) {
    upstreams_[ref.name] = ref.upstream;
    run_upstreams_[ref.name] = ref.upstream;
  }
  if (ref.kind == Ref::Kind::kTag && !peeled_.contains(ref.object) &&
      unresolved_set_.insert(ref.object).second) {
    unresolved_.push_back(ref.object);
  }
}

void RefDecorations::OnRunComplete() {
  // Refs not listed by the completed run have been deleted.
  for (auto it = refs_.begin(); it != refs_.end();) {
    if (it->second.generation != generation_) {
      RemoveLabel(it->second.object, it->first);
      it = refs_.erase(it);
    } else {
      ++it;
    }
  }
  head_branch_ = std::move(run_head_branch_);
  upstreams_ = std::move(run_upstreams_);
  run_upstreams_.clear();

  // Results of a previous run may have arrived since the objects were listed.
  std::erase_if(unresolved_, [this](const std::string& object) {
    return peeled_.contains(object);
  });
  // Restarting a run that is still in progress loses nothing, since all
  // objects still unresolved are requested again.
  if (!unresolved_.empty())
    git_peel_tags_.Run(unresolved_);
  unresolved_.clear();
  unresolved_set_.clear();
}

const std::string& RefDecorations::Locate(const std::string& object) const {
  auto it = peeled_.find(object);
  if (it == peeled_.end() || it->second.empty())
    return object;
  return it->second;
}

void RefDecorations::AddLabel(const std::string& object, const RefKey& key) {
  const std::string& located = Locate(object);
  changed_objects_.push_back(located);
  Decoration& decoration = decorations_[located];
  switch (key.kind) {
    case Ref::Kind::kTag: {
      auto& tags = decoration.tags;
      tags.insert(std::upper_bound(tags.begin(), tags.end(), key.name),
                  key.name);
      break;
    }
    case Ref::Kind::kBranch:
    case Ref::Kind::kRemoteBranch: {
      auto& branches = decoration.branches;
      auto pos = std::upper_bound(
          branches.begin(), branches.end(), key.name,
          [](const std::string& name, const BranchInfo& branch) {
            return name < branch.name;
          });
      branches.insert(pos, {key.name, key.kind == Ref::Kind::kRemoteBranch});
      break;
    }
    case Ref::Kind::kStash:
      decoration.is_stash = true;
      break;
  }
}

void RefDecorations::RemoveLabel(const std::string& object, const RefKey& key) {
  auto it = decorations_.find(Locate(object));
  if (it == decorations_.end())
    return;
  changed_objects_.push_back(it->first);
  Decoration& decoration = it->second;
  switch (key.kind) {
    case Ref::Kind::kTag:
      std::erase(decoration.tags, key.name);
      break;
    case Ref::Kind::kBranch:
    case Ref::Kind::kRemoteBranch: {
      bool is_remote = key.kind == Ref::Kind::kRemoteBranch;
      std::erase_if(decoration.branches, [&](const BranchInfo& branch) {
        return branch.name == key.name && branch.is_remote == is_remote;
      });
      break;
    }
    case Ref::Kind::kStash:
      decoration.is_stash = false;
      break;
  }
  if (decoration.tags.empty() && decoration.branches.empty() &&
      !decoration.is_stash) {
    decorations_.erase(it);
  }
}

void RefDecorations::ApplyPeeled(const std::string& object,
                                 const std::string& peeled) {
  // Lightweight tags already point to the commit.
  if (peeled.empty() || peeled == object)
    return;
  auto node = decorations_.extract(object);
  if (node.empty())
    return;
  changed_objects_.push_back(peeled);
  Decoration& src = node.mapped();
  Decoration& dst = decorations_[peeled];
  dst.tags.insert(dst.tags.end(), std::make_move_iterator(src.tags.begin()),
                  std::make_move_iterator(src.tags.end()));
  std::sort(dst.tags.begin(), dst.tags.end());
  if (!src.branches.empty()) {
    dst.branches.insert(dst.branches.end(),
                        std::make_move_iterator(src.branches.begin()),
                        std::make_move_iterator(src.branches.end()));
    std::sort(dst.branches.begin(), dst.branches.end(),
              [](const BranchInfo& a, const BranchInfo& b) {
                return a.name < b.name;
              });
  }
  dst.is_stash |= src.is_stash;
}
