// Draw grouping, BLAS scheduling and rollback. Command emission lives in capture_draws.cpp.
// SPDX-License-Identifier: MIT
#include <algorithm>

#include "capture/capture.hpp"
#include "capture/capture_internal.hpp"
#include "gpu/accel.hpp"

namespace ff7rt::capture {
using namespace internal;

namespace {
// A character's cut-out cards: tested by their masks, and each given to a ray once, as the cards of hair it passes are
// counted (hair_light.hlsli).
constexpr D3D12_RAYTRACING_GEOMETRY_FLAGS kMaskedCharacter =
    D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION;
}  // namespace

void Manager::Impl::GroupDraws(const std::vector<DrawRecord>& records, const std::vector<uint64_t>& serials,
                               Occurrences& occ) {
  const auto serial_of = [&](const DrawRecord& d) {
    return serials.empty() ? uint64_t{0} : serials[static_cast<size_t>(&d - records.data())];
  };
  // Sections sharing a Primitive can share its one instance once both lists have been submitted to the same
  // queue. Before submission keep their ownership separate: FillScene may still exclude either list.
  const auto together = [&](uint64_t a, uint64_t b) {
    if (a == b) return true;
    const auto x = kept_lists_.find(a), y = kept_lists_.find(b);
    return x != kept_lists_.end() && y != kept_lists_.end() && x->second.queue != nullptr &&
           x->second.queue == y->second.queue;
  };
  uint32_t list_instances = 0;
  // The view of the records (the first's: a pass, or a batch, of one view); records of another view are left out.
  const uint64_t list_view_key = records.front().view_key;
  using Work = DrawWork;
  using Item = DrawItem;  // its `taken`: d.CharacterKey()
  using Member = DrawMember;
  std::vector<Item>& items = draw_items_;  // build 3 (5f): their storage kept between calls
  std::vector<Member>& members = draw_members_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>& geometries = draw_geometries_;
  items.clear();
  members.clear();
  geometries.clear();
  items.reserve(records.size());
  members.reserve(records.size());
  draw_character_items_.Clear();
  // A set's sections go into two instances, those drawn from their front alone apart; a person's stay together.
  draw_people_.Clear();
  for (const DrawRecord& d : records)
    if (d.skinned && d.primitive != 0 && bodies_.count(d.section) != 0) draw_people_[d.primitive] = 1;
  // 1. Each record. A character's section drawn with its Primitive buffer, as a caster, goes to its character's item
  // (build 3 (5d): one BLAS per primitive for compatible lists, decided in 2). Every other
  // record is a section of its own, decided last: a prop's, a non-caster's (taken for a check), a character's with no
  // Primitive buffer, or a section whose list may run separately from its character's first section.
  for (const DrawRecord& d : records) {
    const uint32_t triangles = d.geometry.index_count / 3;
    const uint32_t instances = d.skinned ? 1 : d.instance_count;
    if (triangles == 0 || instances == 0) continue;
    if (d.view_key != list_view_key) {
      ++stats_.draws_other_view;
      continue;
    }
    stats_.draws_shadow += d.shadow;
    if (!TakesDraw(d.casts, d.skinned)) {
      ++stats_.draws_noncasting_left_out;
      continue;
    }
    if (d.stage == DrawRecord::kNoStage) continue;  // nothing staged for it at its list's close (counted there)
    // A character already taken in this frame (another list's draw of it, in a shadow pass or the base pass): the first
    // stands for the others (its instance, its BLAS refit once).
    if (d.skinned && d.primitive != 0 && occ.taken.Contains(d.CharacterKey())) {
      ++stats_.draws_repeated;
      continue;
    }
    // A masked section's mask: its pool slot, once a list's close copied it there (StageDraws); until then opaque. A
    // prop's also once its UVs are in its soup, or staged for a build now; and whether or not this draw of it names the
    // mask (its descriptors may not have been found): a section's draws share one BLAS, which is cut out or solid.
    CutOutSection cut;
    const StagedUvs* uvs = nullptr;
    if (d.masked || !d.skinned) {
      const auto m = draw_masks_.find(d.MaskKey());
      bool there = m != draw_masks_.end() && m->second.copied != 0;
      if (there && !(d.masked && d.geometry.uvs != 0)) {
        uvs = StagedUvsOf(d.section, triangles, kDrawBlockPresents);
        const auto s = sections_.find(d.section);
        there = uvs != nullptr || (s != sections_.end() && s->second.built != 0 && s->second.uv_triangles == triangles);
      }
      if (there) {
        const DrawMask& mask = m->second;
        cut.mask_record =
            0xC0000000u | (draws::kMaskGrid - 1) << 21 | (draws::kMaskGrid - 1) << 12 | (mask.slot & 0xFFFu);
        if (d.skinned) {
          cut.strands_at = mask.strands_at;
          cut.flags =
              (mask.clothes ? kClothesSection : 0) | (mask.strands_at != draws::kNoStrands ? kStrandsSection : 0);
          if (mask.slots == draws::kHairMaskSlots && !mask.clothes) cut.flags |= kHairSection;
          // (Judged once the list that copied the mask has surely run.)
          cut.mask_slot = mask.slot;
          if (mask.clothes && mask.judged != mask.copied && frame_ - mask.copied >= kDrawBlockPresents)
            cut.judge = mask.copied;
          if (mask.clothes && mask.judged != 0 && mask.of == triangles) {
            if (mask.whole == triangles) cut.mask_record = 0;
            else cut.split = uint64_t{mask.whole} * kSplitShare >= triangles;
          }
        }
      }
      stats_.draws_mask_lent += there && !d.masked;
    }
    if (d.skinned && d.primitive != 0 && d.casts) {
      const bool apart = draw_people_[d.primitive] == 0 && OneSided(d.section);
      // Its character's item + 1 (0: none yet in this batch).
      uint32_t& index = draw_character_items_[d.primitive ^ (apart ? 1ull << 63 : 0)];
      if (index == 0 && list_instances + 1 <= kMaxDrawInstances) {
        Item it;
        it.d = &d;
        it.serial = serial_of(d);
        it.work = Work::kRefit;  // decided in 2, with its identity (its BLAS: it.c)
        it.one_sided = apart;
        items.push_back(std::move(it));
        index = static_cast<uint32_t>(items.size());
        list_instances += 1;  // its one instance (the block's room)
      }
      if (index == 0) {
        ++stats_.draws_no_room;
        continue;
      }
      if (together(items[index - 1].serial, serial_of(d))) {
        Member m;  // its key and section: in 2, with its character's identity
        m.d = &d;
        m.item = index - 1;
        m.triangles = triangles;
        m.cut = cut;
        m.opaque = cut.mask_record == 0;
        m.taken = d.CharacterKey();
        occ.taken.Insert(m.taken);
        members.push_back(m);
        continue;
      }
    }
    if (list_instances + instances > kMaxDrawInstances) {
      ++stats_.draws_no_room;
      continue;
    }
    Item it;
    it.d = &d;
    it.triangles = triangles;
    it.cut = cut;
    it.cut.split = false;  // (a section alone has one geometry and one mesh record)
    if (uvs != nullptr) it.uvs = *uvs;
    it.serial = serial_of(d);
    list_instances += instances;
    if (d.skinned && d.primitive != 0) {
      it.taken = d.CharacterKey();
      occ.taken.Insert(it.taken);
    }
    items.push_back(std::move(it));
  }
}

template <class Shape>
bool Manager::Impl::PendingBuild(Shape& shape, uint32_t slot) {
  if (shape.build_slot != kNoWord && shape.build_slot != slot && slots_[shape.build_slot].use == shape.build_use &&
      slots_[shape.build_slot].state == SlotState::kRecorded)
    return true;
  if (shape.prior.bytes != 0) {
    blas_alloc_.Free(shape.prior, frame_);
    shape.prior = Range{};
  }
  return false;
}

template <class Shape>
void Manager::Impl::AccountBuild(Shape& shape, uint32_t slot, uint64_t key, uint32_t triangles, uint64_t period) {
  ++builds_this_frame_;
  triangles_this_frame_ += triangles;
  // Spread maintenance for shapes that first appeared together.
  shape.rebuild_after = static_cast<uint32_t>(period + (shape.built == 0 ? (key >> 17) % period : 0));
  shape.uses = 0;
  shape.built = frame_;
  shape.build_slot = slot;
  shape.build_use = slots_[slot].use;
  shape.triangles = triangles;
}

void Manager::Impl::PlanCharacters(Occurrences& occ, uint32_t slot) {
  using Item = DrawItem;  // its `taken`: d.CharacterKey()
  using Member = DrawMember;
  std::vector<Item>& items = draw_items_;  // build 3 (5f): their storage kept between calls
  std::vector<Member>& members = draw_members_;
  // 2. Each character (build 3 (5d)): its sections in the order of their mesh sections, one BLAS of a geometry each
  // (opaque unless masked), built, refit or left out for this frame as a section's BLAS is below; one instance. Its
  // identity across frames is its sections (DrawRecord::section, in order) and its occurrence among the frame's
  // characters with the same sections, as a section's own key counts its occurrences: not its Primitive buffer, which
  // the game gives another address every frame (session 24: built anew every frame, the soup run out).
  std::sort(members.begin(), members.end(), [](const Member& a, const Member& b) {
    return a.item != b.item ? a.item < b.item : a.d->section < b.d->section;
  });
  auto& plans = character_plans_;
  plans.clear();
  for (size_t at = 0; at < members.size();) {
    Item& it = items[members[at].item];
    it.member_first = static_cast<uint32_t>(at);
    size_t end = at;
    uint64_t identity = 0xCBF29CE484222325ull;  // FNV-1a over its mesh sections, in order
    for (; end < members.size() && members[end].item == members[at].item; ++end)
      identity = (identity ^ members[end].d->section) * 0x100000001B3ull;
    const uint32_t occurrence = occ.counts[identity ^ 0x6A09E667F3BCC909ull]++;
    it.key = (identity ^ (0x9E3779B97F4A7C15ull * (uint64_t{occurrence} + 1))) * 0xBF58476D1CE4E5B9ull;
    it.c = &characters_[it.key];
    for (size_t k = at; k < end; ++k) it.body |= TakeBody(members[k].d->section);
    it.c->body = it.body;
    for (size_t k = at; k < end && it.body; ++k) bodies_[members[k].d->section] = draw_frames_;
    for (size_t k = at; k < end; ++k) {  // its sections, by its key and their mesh section: its own every frame
      Member& m = members[k];
      m.key = (it.key ^ (m.d->section * 0x9E3779B97F4A7C15ull)) * 0xBF58476D1CE4E5B9ull;
      m.s = &sections_[m.key];
      m.s->last = draw_frames_;
      m.s->caster = true;
      m.s->triangles = m.triangles;  // for the log and the guards' notes (its BLAS is its character's)
      m.s->skinned = true;
      m.s->opaque = m.opaque;
    }
    // Its signature: its sections' keys, triangle counts and opacities, in order (FNV-1a over them).
    uint64_t signature = 0xCBF29CE484222325ull;
    uint32_t triangles = 0;
    bool masked = false, soups = true;
    for (; at < members.size() && members[at].item == members[it.member_first].item; ++at) {
      const Member& m = members[at];
      for (const uint64_t v : {m.key, uint64_t{m.triangles} << 2 | (m.cut.split ? 2u : 0u) | (m.opaque ? 0u : 1u)})
        signature = (signature ^ v) * 0x100000001B3ull;
      triangles += m.triangles;
      masked |= !m.opaque;
      // A section dropped and taken again has none, one found to have strands too little: built again.
      soups = soups && m.s->soup.bytes >= m.cut.SoupSlots(m.triangles);
    }
    it.member_count = static_cast<uint32_t>(at) - it.member_first;
    it.triangles = triangles;
    it.opaque = !masked;
    Character& c = *it.c;
    c.last = draw_frames_;
    const bool changed = c.built == 0 || c.signature != signature || !soups;
    const bool pending = PendingBuild(c, slot);
    if (pending && (c.prior.bytes == 0 || c.prior_signature != signature || !soups)) {
      stats_.sections_pending += it.member_count;
      it.skip = true;
      continue;
    }
    it.prior = pending;
    plans.push_back({members[it.member_first].item, signature, changed});
  }
}

void Manager::Impl::ScheduleCharacters(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS soup_va) {
  using Work = DrawWork;
  using Item = DrawItem;  // its `taken`: d.CharacterKey()
  using Member = DrawMember;
  std::vector<Item>& items = draw_items_;  // build 3 (5f): their storage kept between calls
  std::vector<Member>& members = draw_members_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>& geometries = draw_geometries_;
  auto& plans = character_plans_;
  // A cut can introduce a character larger than the triangle budget. Only the first build may
  // exceed it. Give new shapes that chance before maintenance or props, largest first. The order
  // used to assign occurrences, instance slots and list ownership stays unchanged.
  std::sort(plans.begin(), plans.end(), [&](const CharacterPlan& a, const CharacterPlan& b) {
    return CharacterOrder(a.changed, items[a.item].triangles, a.item) <
           CharacterOrder(b.changed, items[b.item].triangles, b.item);
  });
  for (const auto& [index, signature, changed] : plans) {
    Item& it = items[index];
    Character& c = *it.c;
    const uint32_t triangles = it.triangles;
    const bool masked = !it.opaque;
    const bool due = c.uses >= c.rebuild_after;
    const DrawBudget budget{builds_this_frame_, settings_.blas_builds_per_frame, triangles_this_frame_,
                            settings_.blas_triangles_per_frame};
    it.work = budget.Schedule(first_build_, {it.key, ShapeKind::kCharacter}, triangles, it.prior, changed, due, true);
    if (it.work == Work::kWait) {
      stats_.sections_waiting += it.member_count;
      it.skip = true;
      continue;
    }
    if (it.work == Work::kBuild) {  // its sections' triangles: a build may need more room than the last one had
      bool room = true;
      for (uint32_t k = it.member_first; k < it.member_first + it.member_count && room; ++k) {
        Section& s = *members[k].s;
        const uint32_t slots = members[k].cut.SoupSlots(members[k].triangles);
        if (s.soup.bytes >= slots) continue;
        if (s.soup.bytes != 0) soup_alloc_.Free(s.soup, frame_);
        s.soup = Range{};
        room = RoomForSection(slots, &s.soup);
      }
      if (!room) {
        UndoCharacterBuild(c, false);
        it.skip = true;
        continue;
      }
    }
    it.geometry_first = static_cast<uint32_t>(geometries.size());
    for (uint32_t k = it.member_first; k < it.member_first + it.member_count; ++k) {
      const Member& m = members[k];
      for (uint32_t part = 0; part < m.cut.Geometries(); ++part) {  // a split one's triangles without a hole first
        const bool solid = m.opaque || (m.cut.split && part == 0);
        D3D12_RAYTRACING_GEOMETRY_DESC desc = {};
        const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = accel::BlasInput(
            {soup_va + (uint64_t{m.s->soup.offset} + uint64_t{part} * m.triangles) * 36, m.triangles}, &desc,
            accel::kCharacterBlas, solid ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : kMaskedCharacter);
        if (geometries.size() == it.geometry_first) it.inputs = inputs;
        geometries.push_back(desc);
      }
    }
    it.geometry_count = static_cast<uint32_t>(geometries.size()) - it.geometry_first;
    it.inputs.NumDescs = it.geometry_count;
    it.inputs.pGeometryDescs = geometries.data() + it.geometry_first;  // again once `geometries` stops growing
    // The sizes depend on its geometries alone: asked when its signature changes, kept for its refits.
    if (c.prebuild_signature != signature) {
      c.prebuild = {};
      device5_->GetRaytracingAccelerationStructurePrebuildInfo(&it.inputs, &c.prebuild);
      c.prebuild_signature = signature;
    }
    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO& info = c.prebuild;
    if (it.work == Work::kBuild) {  // as a section's (below)
      const bool stands = c.built != 0 && c.blas.bytes != 0;
      Range room;
      if (!stands && c.blas.bytes >= info.ResultDataMaxSizeInBytes) {
      } else if (RoomForBlas(info.ResultDataMaxSizeInBytes, &room)) {
        if (stands) {
          if (c.prior.bytes != 0) blas_alloc_.Free(c.prior, frame_);
          c.prior = c.blas;
          c.prior_signature = c.signature;
        } else if (c.blas.bytes != 0) {
          blas_alloc_.Free(c.blas, frame_);
        }
        c.blas = room;
        it.fresh = true;
      } else if (changed) {
        if (c.blas.bytes != 0) blas_alloc_.Free(c.blas, frame_);
        c.blas = Range{};
        UndoCharacterBuild(c, false);
        it.skip = true;
        continue;
      } else {
        c.uses = 0;
        it.work = Work::kRefit;
      }
    }
    const uint64_t scratch = it.work == Work::kBuild ? info.ScratchDataSizeInBytes : info.UpdateScratchDataSizeInBytes;
    if (scratch > accel::ScratchTurns::Room(scratch_bytes_)) {
      ++stats_.draws_no_room;
      if (it.work == Work::kBuild) UndoCharacterBuild(c, it.fresh);
      it.skip = true;
      continue;
    }
    it.scratch.bytes = static_cast<uint32_t>((std::max<uint64_t>(scratch, 256) + 255) & ~uint64_t{255});
    if (it.work == Work::kBuild) {
      AccountBuild(c, slot, it.key, triangles, std::max<uint32_t>(settings_.character_rebuild_frames, 1));
      c.signature = signature;
      c.sections = it.member_count;
    } else {
      ++c.uses;  // a frame it was taken in, toward its next build
    }
    // Its mesh records: one a geometry from its instance's ID on (alpha.hlsli: a masked geometry's UVs and mask;
    // stage 4: each section's albedo record beside it). Without room it stays without records: its masked geometries
    // then keep every candidate, and its sections have no albedo.
    if (c.records.bytes < 8 * it.geometry_count) {
      if (c.records.bytes != 0) records_alloc_.Free(c.records, frame_);
      c.records = Range{};
      if (!records_alloc_.Allocate(8 * it.geometry_count, &c.records)) {
        stats_.draw_masks_no_room += masked;
        ++stats_.draw_records_no_room;
      }
    }
    stats_.sections_prior += it.prior ? it.member_count : 0;
  }
}

void Manager::Impl::ScheduleSections(Occurrences& occ, uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS soup_va) {
  using Work = DrawWork;
  using Item = DrawItem;                   // its `taken`: d.CharacterKey()
  std::vector<Item>& items = draw_items_;  // build 3 (5f): their storage kept between calls
  // Decide the remaining sections in their original order, after the characters. A skipped item is
  // removed in the same compaction as a skipped character, keeping each list's instances consecutive.
  for (Item& it : items) {
    if (it.c != nullptr) continue;
    it.skip = true;
    const DrawRecord& d = *it.d;
    const uint32_t triangles = it.triangles;
    // Its section.
    uint64_t key = d.section;
    if (d.skinned) {
      const uint32_t before = occ.counts[d.section]++;
      key = (d.section ^ (0x9E3779B97F4A7C15ull * (uint64_t{before} + 1))) * 0xBF58476D1CE4E5B9ull;
    }
    it.body = d.skinned && TakeBody(d.section);
    it.one_sided = !it.body && OneSided(d.section);
    Section& s = sections_[key];
    s.last = draw_frames_;
    (d.shadow ? s.last_shadow : s.last_base) = draw_frames_;
    s.game_casts = d.casts;
    s.game_masked = d.masked;
    s.may_mask = d.may_mask;
    s.material = d.material;
    s.caster = d.casts || EveryFrame(d.skinned);
    if (!d.casts) s.last_check = check_serial_;
    // Its mesh record (alpha.hlsli: a masked section's UVs and mask; stage 4: every section's albedo record beside
    // it), one for as long as the section is kept. Without room its instance names none: drawn opaque, no albedo.
    if (s.record.bytes == 0 && !records_alloc_.Allocate(8, &s.record)) {
      stats_.draw_masks_no_room += it.cut.mask_record != 0;
      ++stats_.draw_records_no_room;
      it.cut = {};
    }
    const bool opaque = it.cut.mask_record == 0;
    const uint32_t soup_slots = it.cut.SoupSlots(triangles);
    const bool other = s.triangles != triangles || s.skinned != d.skinned || s.opaque != opaque ||
                       (s.built != 0 && s.soup.bytes < soup_slots);  // found to have strands since
    // One build a batch, whatever its other draws say of it: two into one BLAS in one list, with nothing between them,
    // hang the GPU (tests/prop_masks_test.cpp, 2026-12-25).
    const bool built_here = s.build_slot == slot && s.build_use == slots_[slot].use;
    if (built_here && other) {
      ++stats_.sections_at_odds;
      continue;
    }
    const bool changed = s.built == 0 || other;
    const bool due = !built_here && s.uses >= s.rebuild_after;
    // A BLAS that a list not yet submitted builds: that list may run on the GPU after this one (lists of two frames
    // close interleaved), so this one keeps to the BLAS before that build (Section::prior) when it is of this draw's
    // shape, and leaves the section out otherwise (one frame without it).
    const bool pending = PendingBuild(s, slot);
    if (pending && (s.prior.bytes == 0 || s.prior_triangles != triangles || s.prior_opaque != opaque ||
                    s.skinned != d.skinned || s.soup.bytes < soup_slots)) {
      ++stats_.sections_pending;
      continue;
    }
    it.prior = pending;
    const DrawBudget budget{builds_this_frame_, settings_.blas_builds_per_frame, triangles_this_frame_,
                            settings_.blas_triangles_per_frame};
    it.work = budget.Schedule(first_build_, {key, ShapeKind::kSection}, triangles, it.prior, changed, due, d.skinned);
    if (it.work == Work::kWait) {
      ++stats_.sections_waiting;
      continue;
    }
    it.opaque = opaque;
    // Its BLAS's inputs: a character's allows updates; a masked one is not opaque (its candidates test the mask).
    if (it.work != Work::kKeep) {
      if (it.work == Work::kBuild && s.soup.bytes < soup_slots) {
        if (s.soup.bytes != 0) soup_alloc_.Free(s.soup, frame_);
        s.soup = Range{};
        s.uv_triangles = 0;
        if (!RoomForSection(soup_slots, &s.soup)) {
          s.built = 0;
          continue;
        }
      }
      const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags =
          d.skinned ? accel::kCharacterBlas : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
      it.inputs = accel::BlasInput({soup_va + uint64_t{s.soup.offset} * 36, triangles}, &it.desc, flags,
                                   opaque      ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE
                                   : d.skinned ? kMaskedCharacter
                                               : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
      // The sizes depend on the triangle count and the flags alone (one geometry): asked once per triple, and kept in
      // the section for its refits.
      const uint64_t prebuild_key = uint64_t{triangles} * 4 + (opaque ? 0 : 1) + (d.skinned ? 2 : 0);
      if (s.prebuild_key != prebuild_key) {
        auto known = draw_prebuilds_.find(prebuild_key);
        if (known == draw_prebuilds_.end()) {
          D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
          device5_->GetRaytracingAccelerationStructurePrebuildInfo(&it.inputs, &info);
          known = draw_prebuilds_.emplace(prebuild_key, info).first;
        }
        s.prebuild_key = prebuild_key;
        s.prebuild = known->second;
      }
      const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO& info = s.prebuild;
      // Built again: into a range of its own, the BLAS before kept as the prior for the lists that close before this
      // one is submitted (instances written before also keep a BLAS of their own opacity, as their IDs say). Built
      // first (or after a failed build): into its range when that is big enough (no list takes it meanwhile). Without
      // room one that is only due keeps the BLAS it has until its turn comes again. (Until 2026-12-25 it was given up
      // for the room first, and what was drawn stood without it for a while in every period.)
      if (it.work == Work::kBuild) {
        const bool stands = s.built != 0 && s.blas.bytes != 0;
        Range room;
        if (!stands && s.blas.bytes >= info.ResultDataMaxSizeInBytes) {
        } else if (RoomForBlas(info.ResultDataMaxSizeInBytes, &room)) {
          if (stands) {
            if (s.prior.bytes != 0) blas_alloc_.Free(s.prior, frame_);
            s.prior = s.blas;
            s.prior_opaque = s.opaque;
            s.prior_triangles = s.triangles;
          } else if (s.blas.bytes != 0) {
            blas_alloc_.Free(s.blas, frame_);
          }
          s.blas = room;
          it.fresh = true;
        } else if (changed) {
          if (s.blas.bytes != 0) blas_alloc_.Free(s.blas, frame_);
          s.blas = Range{};
          UndoBuild(s, false);
          continue;
        } else {
          s.uses = 0;
          it.work = d.skinned ? Work::kRefit : Work::kKeep;
        }
      }
    }
    if (it.work != Work::kKeep) {
      const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO& info = s.prebuild;
      const uint64_t scratch =
          it.work == Work::kBuild ? info.ScratchDataSizeInBytes : info.UpdateScratchDataSizeInBytes;
      if (scratch > accel::ScratchTurns::Room(scratch_bytes_)) {
        ++stats_.draws_no_room;
        if (it.work == Work::kBuild) UndoBuild(s, it.fresh);  // built when there is room
        continue;
      }
      it.scratch.bytes = static_cast<uint32_t>((std::max<uint64_t>(scratch, 256) + 255) & ~uint64_t{255});
      if (it.work == Work::kBuild) {
        const uint64_t period =
            d.skinned ? std::max<uint32_t>(settings_.character_rebuild_frames, 1) : kPropRefreshFrames;
        AccountBuild(s, slot, key, triangles, period);
        s.skinned = d.skinned;
        s.opaque = opaque;
        if (!opaque) s.uv_triangles = triangles;  // staged for this build, in its own stream, or there already
      }
    } else if ((it.prior ? s.prior : s.blas).bytes == 0) {
      continue;  // never built
    }
    stats_.sections_prior += it.prior;
    it.s = &s;
    it.key = key;
    it.skip = false;
    if (it.work != Work::kBuild) ++s.uses;  // a draw it was taken for (refit or placed), toward its next build
  }
}

bool Manager::Impl::RoomForBlas(uint64_t bytes, Range* room) {
  if (bytes <= blas_bytes_ && blas_alloc_.Allocate(static_cast<uint32_t>(bytes), room)) return true;
  ++stats_.draws_no_room;
  NoRoom("BLAS memory", bytes, blas_bytes_);
  return false;
}

bool Manager::Impl::RoomForSection(uint32_t slots, Range* room) {
  if (soup_alloc_.Allocate(slots, room)) return true;
  ++stats_.draws_no_room;
  NoRoom("soup", uint64_t{slots} * 36, uint64_t{soup_triangles_} * 36);
  return false;
}

template <class Shape>
bool Manager::Impl::RestoreBlas(Shape& shape, bool fresh) {
  if (fresh && shape.blas.bytes != 0) {
    blas_alloc_.FreeNow(shape.blas);
    shape.blas = Range{};
  }
  shape.build_slot = kNoWord;
  if (shape.prior.bytes == 0) {
    shape.built = 0;
    return false;
  }
  shape.blas = shape.prior;
  shape.prior = Range{};
  return true;
}

void Manager::Impl::UndoCharacterBuild(Character& c, bool fresh) {
  if (RestoreBlas(c, fresh)) {
    c.signature = c.prior_signature;
    c.prebuild_signature = 0;  // asked again for the shape it has
  }
}

void Manager::Impl::UndoBuild(Section& s, bool fresh) {
  if (RestoreBlas(s, fresh)) {
    s.opaque = s.prior_opaque;
    s.triangles = s.prior_triangles;
  }
  // Its geometry pass goes with it: the soup has UVs only where the BLAS that stands had them.
  if (s.built == 0 || s.opaque || s.uv_triangles != s.triangles) s.uv_triangles = 0;
}

}  // namespace ff7rt::capture
