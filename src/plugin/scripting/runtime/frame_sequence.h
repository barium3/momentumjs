// Append-only history. Published prefixes share completed blocks; extending a
// partial block after publication detaches only that block.
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace momentum {

template <class T, std::size_t BlockSize = 32>
class FrameSequence {
 public:
  std::size_t size() const { return count_; }
  bool empty() const { return count_ == 0; }
  const T& operator[](std::size_t i) const { return (*blocks_[i / BlockSize])[i % BlockSize]; }
  const T& front() const { return (*this)[0]; }
  const T& back() const { return (*this)[count_ - 1]; }

  void clear() {
    blocks_.clear();
    count_ = 0;
  }

  void push_back(T value) {
    const auto used = count_ % BlockSize;
    if (used == 0) {
      auto block = std::make_shared<Block>();
      block->reserve(BlockSize);
      block->push_back(std::move(value));
      blocks_.push_back(std::move(block));
      ++count_;
      return;
    }
    if (blocks_.back().use_count() > 1 || blocks_.back()->size() != used) {
      const auto& old = *blocks_.back();
      blocks_.back() = std::make_shared<Block>(old.begin(), old.begin() + used);
    }
    blocks_.back()->push_back(std::move(value));
    ++count_;
  }

  FrameSequence prefix(std::size_t count) const {
    FrameSequence view;
    view.count_ = std::min(count, count_);
    const auto numBlocks = (view.count_ + BlockSize - 1) / BlockSize;
    view.blocks_.assign(blocks_.begin(), blocks_.begin() + numBlocks);
    return view;
  }

 private:
  using Block = std::vector<T>;
  std::vector<std::shared_ptr<Block>> blocks_;
  std::size_t count_ = 0;
};

}  // namespace momentum
