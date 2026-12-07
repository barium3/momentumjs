#include "scripting/runtime/frame_sequence.h"
#include <iostream>

int main() {
  momentum::FrameSequence<int, 3> source;
  for (int i = 0; i < 7; ++i) source.push_back(i);
  auto early = source.prefix(2);
  auto later = source.prefix(7);
  if (&early[0] != &source[0] || &later[6] != &source[6]) return 1;
  source.push_back(7);
  if (early.size() != 2 || later.size() != 7 || later.back() != 6) return 2;
  early.push_back(99);
  if (early.back() != 99 || source[2] != 2 || later[2] != 2) return 3;
  source.clear();
  if (later[3] != 3 || early[0] != 0 || !source.empty()) return 4;
  std::cout << "Frame sequence snapshots share storage and preserve old prefixes.\n";
}
