// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <string>

namespace ff7r {
struct Part;
}

namespace framelimit::engine {
// Install once before callbacks. Call Restore after they stop. The caller serializes
// settings changes and reads. Reflex may be available even when the limiter is not.
void Install(ff7r::Part& part, bool reflex, int64_t frequency, const std::string& limit, bool disabled);
void Restore();
bool Active();
const std::string& Status();
float GameValue();
void SetLimit(float rendered);
bool HasCounter();
uint64_t Frames();
int32_t FrameGeneration();
bool HasSync();
int32_t SyncInterval();
int32_t OriginalSync();
void ApplySyncInterval(ff7r::Part& part, bool ours, bool dynamic_sync);
bool HasReflex();
bool ReflexEnabled();
std::string ReflexNow();
void SetReflex(ff7r::Part& part, bool on);
}  // namespace framelimit::engine
