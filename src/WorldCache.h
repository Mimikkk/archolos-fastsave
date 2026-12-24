#pragma once
#include <cstdint>
#include <functional>
#include <vector>
namespace Gothic_II_Addon {
  // one remembered trace; the first 28 bytes are the question
  enum TraceState { T_EMPTY, T_MISS, T_HIT };
  struct TraceSlot { unsigned p[6]; int flags; int state; void* poly; unsigned at[3]; };
  TraceSlot* Trace_Find(const TraceSlot& key, bool* found);
  void Trace_Add(TraceSlot* slot, const TraceSlot& value);

  // a light: position, range and the leaves of the BSP tree it touches
  struct LightKey {
    unsigned pos[3], range, leafCount, unused; uint64_t leaves;
    bool operator==(const LightKey& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
  };
  // WorldOpts.cpp; polygons in the order in which the original finds them
  void Light_FromFile(const LightKey& key, const std::vector<void*>& polys);
  void Light_ForFile(std::function<void(const LightKey&, const std::vector<void*>&)> each);

  bool WorldCache_Use(void* tree);         // false = the answers of this tree are not remembered
  void WorldCache_Drop(void* tree);
  void WorldCache_NewLight();
  bool WorldCache_WantsLights();
  void WorldCache_SessionEnd();
}
