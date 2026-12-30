// Interfaces between NPC Motion callbacks. Game memory and command state stay with their owners.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>

#include "bone_history.hpp"
#include "common/part.hpp"

namespace npcmotion::runtime {

extern ff7r::Part g_part;
extern std::atomic<bool> g_enabled;
extern std::atomic<uint64_t> g_presents;

Stats LastFrame(uint64_t* frames);
void SetMotionDispatchHooks();
void RegisterMotion();
void ConfigurePatches();
void RegisterPatches();
void UnregisterPatches();
void RestorePatches();
void PatchKeys();
void PatchControls();
void HoldRenderSize();
bool AnimationBudgetEnabled();

void InitializeReflection();
void RegisterSkinPipelines();
size_t PipelineCount();
size_t ReflectionFailures();
const char* ReflectionError();

}  // namespace npcmotion::runtime
