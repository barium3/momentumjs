#pragma once
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace momentum {
// Lossless runs for sparse/flat shape receipts; noisy images keep raw words.
struct GetterPackedPixels {
  std::size_t count = 0;
  bool runs = false;
  std::vector<std::uint32_t> words;
  static GetterPackedPixels Pack(const std::vector<std::uint32_t>& pixels) {
    GetterPackedPixels out;
    out.count = pixels.size();
    for (std::size_t i=0;i<pixels.size();) {
      std::size_t end=i+1;
      while(end<pixels.size() && pixels[end]==pixels[i] && end-i<UINT32_MAX)++end;
      out.words.push_back(static_cast<std::uint32_t>(end-i));
      out.words.push_back(pixels[i]);
      if(out.words.size()>=pixels.size()) { out.words=pixels; return out; }
      i=end;
    }
    out.runs=true;
    return out;
  }
  std::vector<std::uint32_t> Unpack() const {
    if(!runs)return words;
    std::vector<std::uint32_t> pixels;
    pixels.reserve(count);
    for(std::size_t i=0;i+1<words.size();i+=2)pixels.insert(pixels.end(),words[i],words[i+1]);
    return pixels;
  }
};

// Lookup returns an owning pin: eviction or invalidation cannot remove data
// promised to an in-flight PreRender/SmartRender pair. Never hold this mutex
// while calling the host or running JavaScript.
template<class T> class GetterFrameCache {
 public:
  explicit GetterFrameCache(std::size_t budget):budget_(budget){}
  std::shared_ptr<const T> Find(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found=entries_.find(key);
    if(found==entries_.end())return {};
    order_.splice(order_.begin(),order_,found->second.order);
    return found->second.value;
  }
  void Put(const std::string& key,std::shared_ptr<const T> value,std::size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    if(!value || bytes>budget_ || entries_.count(key))return;
    while(!order_.empty() && (used_>budget_-bytes || entries_.size()>=4096)) {
      auto old=entries_.find(order_.back());used_-=old->second.bytes;
      entries_.erase(old);order_.pop_back();
    }
    order_.push_front(key);entries_.emplace(key,Entry{std::move(value),bytes,order_.begin()});used_+=bytes;
  }
  void Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();order_.clear();used_=0;
  }
 private:
  struct Entry { std::shared_ptr<const T> value; std::size_t bytes; std::list<std::string>::iterator order; };
  std::size_t budget_,used_=0;
  std::mutex mutex_;
  std::list<std::string> order_;
  std::unordered_map<std::string,Entry> entries_;
};
} // namespace momentum
