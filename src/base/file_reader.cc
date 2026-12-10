// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "base/file_reader.h"

#include <fstream>
#include <utility>

#include "third_party/kaliber/base/thread_pool.h"

FileReader::FileReader(std::function<void(bool)> busy_callback)
    : busy_callback_(std::move(busy_callback)),
      shared_(std::make_shared<Shared>()) {}

FileReader::~FileReader() {
  // A read in progress stops at its next line.
  Stop();
}

int FileReader::NextGeneration() {
  std::scoped_lock lock(shared_->lock);
  // Drop what the previous read showed right away, along with what it pushed
  // but wasn't merged yet. Reads only push holding |lock|, so none can push in
  // between.
  shared_->buffer.Reset();
  shared_->buffer.Clear();
  return ++shared_->generation;
}

void FileReader::Read(const std::filesystem::path& path) {
  int generation = NextGeneration();
  done_ = false;
  failed_ = false;
  // The previous read, if still busy, ends first, so the calls stay balanced
  // and the caller can tell which file is being read.
  ClearBusy();
  busy_ = true;
  busy_callback_(true);
  base::ThreadPool::Get().PostTaskAndReply(
      HERE,
      [shared = shared_, generation, path]() {
        bool failed = true;
        // Only regular files, also behind a symlink: a FIFO would block the
        // open, and a device such as /dev/zero never ends, so the read would
        // never finish, or run out of memory on one endless line.
        std::error_code ec;
        std::ifstream in;
        if (std::filesystem::is_regular_file(path, ec))
          in.open(path, std::ios::binary);
        if (in.is_open()) {
          std::string line;
          bool superseded = false;
          while (!superseded && std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r')
              line.pop_back();
            std::scoped_lock lock(shared->lock);
            superseded = generation != shared->generation;
            if (!superseded)
              shared->buffer.Push(std::move(line));
          }
          failed = in.bad();
        }
        std::scoped_lock lock(shared->lock);
        if (generation == shared->generation) {
          shared->finished = generation;
          shared->failed = failed;
        }
      },
      // On the main thread, whether or not Update() is still called. A read
      // that was superseded or stopped, also by the destructor, leaves busy
      // to the latest one and doesn't touch this object.
      [this, shared = shared_, generation] {
        bool latest;
        {
          std::scoped_lock lock(shared->lock);
          latest = generation == shared->generation;
        }
        if (latest)
          ClearBusy();
      });
}

void FileReader::Stop() {
  int generation = NextGeneration();
  {
    std::scoped_lock lock(shared_->lock);
    shared_->finished = generation;
    shared_->failed = false;
  }
  done_ = true;
  failed_ = false;
  ClearBusy();
}

void FileReader::Update() {
  // Read before merging: a read pushes all its lines before it reports
  // finishing, so the merge below takes them in.
  bool finished;
  bool failed;
  {
    std::scoped_lock lock(shared_->lock);
    finished = shared_->finished == shared_->generation;
    failed = shared_->failed;
  }
  shared_->buffer.Merge();
  if (finished) {
    done_ = true;
    failed_ = failed;
  }
}

// Not called with |lock| held: the callback may call back into this object.
void FileReader::ClearBusy() {
  if (!std::exchange(busy_, false))
    return;
  busy_callback_(false);
}
