// Character and prop draw capture, caster tracking, and OnDraw / OnDrawIndexed entry points.
// SPDX-License-Identifier: MIT

#include "addon_passes_internal.hpp"

namespace ff7rt::addon {

namespace {

// What the game draws of a mesh section by a mask is a section of ours apart from what it draws of it solid: the ground
// of Chapter 10's airstrip is drawn twice in every pass, a rock's material and over it the sand's, which cuts itself
// out (docs/recon.md, "Props drawn twice"). In every pass a section is drawn the same ways.
constexpr uint64_t kCutOutDraws = 0xD6E8FEB86659FD93ull;

uint64_t SectionKey(uint64_t index_buffer, uint64_t first_byte, uint32_t index_count) {
  uint64_t h = index_buffer * 0x9E3779B97F4A7C15ull;
  h ^= first_byte + 0x632BE59BD9B4E019ull + (h << 6) + (h >> 2);
  h ^= uint64_t{index_count} + 0x85EBCA77C2B2AE63ull + (h << 6) + (h >> 2);
  return h;
}

// Lock-free: whether g_caster_table holds the section; unknown where it may have had no room for it.
enum class Listed : uint8_t { kNo, kYes, kUnknown };
Listed InCasterTable(uint64_t key) {
  const uint64_t k = key != 0 ? key : 1;
  size_t idx = static_cast<size_t>(k ^ (k >> 30)) & kCasterTableMask;
  for (size_t probe = 0; probe < 64; ++probe) {
    const uint64_t held = g_caster_table[idx].load(std::memory_order_acquire);
    if (held == k) return Listed::kYes;
    if (held == 0) return g_caster_table_overflow.load(std::memory_order_acquire) ? Listed::kUnknown : Listed::kNo;
    idx = (idx + 1) & kCasterTableMask;
  }
  return Listed::kUnknown;
}

void NoteCaster(const CommandListData& data, uint32_t first_index, uint32_t index_count) {
  const CommandListData::VertexBuffer& ib = data.index_buffer;
  if (ib.buffer == 0) return;
  const uint64_t key = SectionKey(ib.buffer, ib.offset + uint64_t{first_index} * ib.stride, index_count);
  ++g_caster_draws;
  if (InCasterTable(key) == Listed::kYes) return;
  std::lock_guard lock(g_casters_mutex);
  if (!g_casters.insert(key).second) return;
  const uint64_t k = key != 0 ? key : 1;
  size_t idx = static_cast<size_t>(k ^ (k >> 30)) & kCasterTableMask;
  size_t probe = 0;
  for (; probe < 64 && g_caster_table[idx].load(std::memory_order_relaxed) != 0; ++probe)
    idx = (idx + 1) & kCasterTableMask;
  if (probe < 64) g_caster_table[idx].store(k, std::memory_order_release);
  else g_caster_table_overflow.store(true, std::memory_order_release);
  g_casters_nonempty.store(true, std::memory_order_release);
}

// Whether a shadow pass has drawn the section; before the first shadow pass everything casts.
bool Casts(uint64_t key) {
  if (!g_casters_nonempty.load(std::memory_order_acquire)) return true;
  const Listed listed = InCasterTable(key);
  if (listed != Listed::kUnknown) return listed == Listed::kYes;
  std::lock_guard lock(g_casters_mutex);
  return g_casters.count(key) != 0;
}

void SkipDraw(const char* why) {
  ++g_draws_skipped;
  std::lock_guard lock(g_draw_skip_mutex);
  g_draw_skip_why = why;
}

void ResolveBuffer(CommandListData::VertexBuffer& vb) {
  if (vb.resolved) return;
  if (vb.buffer != 0) {
    auto* r = reinterpret_cast<ID3D12Resource*>(vb.buffer);
    vb.gpu_va = r->GetGPUVirtualAddress();
    vb.buffer_size = r->GetDesc().Width;
  } else {
    vb.gpu_va = 0;
    vb.buffer_size = 0;
  }
  vb.resolved = true;
}

// A skinned or GPU scene draw of the base pass, or of a shadow pass (`shadow`: a caster, maybe out of view), in a frame
// whose draws are wanted: what our passes need, all of it checked against the buffers' sizes (our root views have no
// bounds checks). A base pass section that casts nothing in the game is taken for a check (WantsNonCasters), or every
// frame when its kind is wanted so (capture::Manager::TakesDraw: the non-casting props for reflections, the skinned
// ones for the characters' faces).
void RecordDraw(command_list* cmd_list, CommandListData& data, uint32_t index_count, uint32_t instance_count,
                uint32_t first_index, int32_t vertex_offset, uint32_t first_instance, bool shadow) {
  const Timer timer(kCbDraw);
  const DrawLayout& l = data.current.layout;
  if (!l.ok) return SkipDraw("its pipeline's inputs are not the known ones");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::capture::DrawRecord r;
  r.skinned = data.current.draw == Draw::skinned;
  ff7rt::draws::Geometry& g = r.geometry;
  // Positions: float3, a stream of their own.
  CommandListData::VertexBuffer& pos = data.vertex_buffers[l.pos_slot];
  ResolveBuffer(pos);
  if (pos.buffer == 0 || pos.stride != 12 || pos.offset % 4 != 0 || pos.offset >= pos.buffer_size)
    return SkipDraw("no float3 position stream");
  g.positions = pos.gpu_va + pos.offset;
  g.vertex_count = static_cast<uint32_t>(std::min<uint64_t>((pos.buffer_size - pos.offset) / 12, 0xFFFFFFFFu));
  // Indices: 16 or 32 bits, from a 4-byte aligned address.
  CommandListData::VertexBuffer& ib = data.index_buffer;
  ResolveBuffer(ib);
  const uint64_t first = ib.offset + uint64_t{first_index} * ib.stride;
  if (ib.buffer == 0 || (ib.stride != 2 && ib.stride != 4) ||
      first + uint64_t{index_count} * ib.stride > ib.buffer_size ||
      ib.buffer_size - (first & ~uint64_t{3}) > 0xFFFFFFFFu)
    return SkipDraw("no index buffer in range");
  const uint64_t mesh = SectionKey(ib.buffer, first, index_count);
  r.section = l.cut_out ? mesh ^ kCutOutDraws : mesh;
  if (l.cut_out && !r.skinned) r.over = mesh;
  const bool may_mask = l.cut_out && l.has_uvs();
  r.shadow = shadow;
  r.may_mask = l.cut_out;
  if (l.model != DrawLayout::kNoModel)
    r.cut = l.model == DrawLayout::kHairModel ? ff7rt::capture::DrawRecord::Cut::kHair
                                              : ff7rt::capture::DrawRecord::Cut::kOther;
  r.body = l.of_body();
  r.one_sided = l.one_sided;
  r.material = data.current.material;
  r.casts = shadow || Casts(mesh);
  if (!g_manager.TakesDraw(r.casts, r.skinned)) {
    ++g_draws_noncasting_left_out;
    return;
  }
  g.indices = ib.gpu_va + (first & ~uint64_t{3});
  g.index_byte_offset = static_cast<uint32_t>(first & 3);
  g.index_bytes = static_cast<uint32_t>(ib.buffer_size - (first & ~uint64_t{3}));
  g.index_count = index_count;
  g.index_size = ib.stride;
  g.base_vertex = vertex_offset;
  // Cached descriptor/root-CBV locations for (current_pipeline, graphics.layout) in this command list.
  const uint64_t pipe_key = data.current_pipeline, layout_key = data.graphics.layout.handle;
  CommandListData::DrawBindCache* bind = nullptr;
  for (auto& e : data.draw_bind_cache)
    if (e.pipeline == pipe_key && e.layout == layout_key && pipe_key != 0) {
      bind = &e;
      break;
    }
  if (bind == nullptr) {
    bind = &data.draw_bind_cache[data.draw_bind_next++ & 7u];
    *bind = {};
    bind->pipeline = pipe_key;
    bind->layout = layout_key;
    bind->has_srv = layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::vertex,
                                                  l.srv.reg, l.srv.space, &bind->srv);
    uint32_t param = 0;
    if (layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::vertex, l.view.reg, l.view.space, &param))
      bind->view_param = param;
    if (r.skinned && layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::vertex, l.primitive.reg,
                                                       l.primitive.space, &param))
      bind->primitive_param = param;
    if (may_mask)
      bind->has_mask = layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::pixel,
                                                     l.mask.reg, l.mask.space, &bind->mask);
    if (may_mask && l.uv_slot == 0xFF) {
      bind->has_uvs = layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::vertex,
                                                    l.uv_fetch.reg, l.uv_fetch.space, &bind->uvs);
      if (layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::vertex, l.vertex_factory.reg,
                                            l.vertex_factory.space, &param))
        bind->factory_param = param;
    }
  }
  ff7r::Layouts::Slot slot = bind->srv;
  if (!bind->has_srv || slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0) {
    if (!layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::vertex, l.srv.reg,
                                       l.srv.space, &slot) ||
        slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0)
      return SkipDraw("its BoneMatrices or GPU scene is in no bound table");
    bind->srv = slot;
    bind->has_srv = true;
  }
  const D3D12_GPU_DESCRIPTOR_HANDLE srv = {data.graphics.tables[slot.param].handle +
                                           uint64_t{slot.binding} * g_srv_increment};
  r.heap = HeapOfCached(dev, data, srv.ptr);
  if (r.heap == nullptr) return SkipDraw("its descriptor is in no known heap");
  const auto param_range = [&](uint32_t param) -> const buffer_range* {
    if (param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
      return nullptr;
    return &data.graphics.buffers[param].range;
  };
  const buffer_range* view = param_range(bind->view_param);
  r.view = view != nullptr ? Address(*view) : 0;
  if (r.view == 0) return SkipDraw("no View constant buffer");
  ViewIdentityOf(data, *view);
  r.view_key = data.view_key;
  r.view_frame = data.view_frame;
  if (r.skinned) {
    CommandListData::VertexBuffer& skin = data.vertex_buffers[l.skin_slot];
    ResolveBuffer(skin);
    if (skin.buffer == 0 || skin.stride == 0 || skin.stride % 4 != 0 || skin.offset % 4 != 0 ||
        skin.offset >= skin.buffer_size || skin.buffer_size - skin.offset > 0xFFFFFFFFu)
      return SkipDraw("no skin stream");
    g.skin = skin.gpu_va + skin.offset;
    g.skin_stride = skin.stride;
    g.skin_bytes = static_cast<uint32_t>(skin.buffer_size - skin.offset);
    g.index_at = l.index_at;
    g.weight_at = l.weight_at;
    g.extra_index_at = l.extra_index_at;
    g.extra_weight_at = l.extra_weight_at;
    g.bones = srv;
    const buffer_range* prim = param_range(bind->primitive_param);
    r.primitive = prim != nullptr ? Address(*prim) : 0;
    if (r.primitive == 0) return SkipDraw("no Primitive constant buffer");
  } else {
    CommandListData::VertexBuffer& ids = data.vertex_buffers[l.id_slot];
    ResolveBuffer(ids);
    const uint64_t at = ids.offset + uint64_t{first_instance} * ids.stride + l.id_offset;
    if (ids.buffer == 0 || ids.stride < 4 || at % 4 != 0 || instance_count == 0 ||
        at + uint64_t{instance_count - 1} * ids.stride + 4 > ids.buffer_size || ids.buffer_size - at > 0xFFFFFFFFu)
      return SkipDraw("no primitive ID stream in range");
    r.ids = ids.gpu_va + at;
    r.id_stride = ids.stride;
    r.id_bytes = static_cast<uint32_t>(ids.buffer_size - at);
    r.instance_count = instance_count;
    r.scene = srv;
  }
  // What cuts it out: this pass's descriptor of the mask and its UVs, a character's from a vertex stream, a prop's from
  // the buffer its vertex shader fetches them from.
  if (may_mask) {
    // A descriptor of the draw's own, by its slot as found before in this list or looked for again; 0: not in this
    // heap.
    const auto descriptor = [&](ff7r::Layouts::Slot* slot, bool* known, shader_stage stage, const ff7r::Binding& at) {
      const auto bound = [&](const ff7r::Layouts::Slot& s) {
        return s.param < data.graphics.tables.size() && data.graphics.tables[s.param].handle != 0;
      };
      if (!*known || !bound(*slot)) {
        ff7r::Layouts::Slot found;
        if (!layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, stage, at.reg, at.space,
                                           &found) ||
            !bound(found))
          return D3D12_GPU_DESCRIPTOR_HANDLE{};
        *slot = found;
        *known = true;
      }
      const D3D12_GPU_DESCRIPTOR_HANDLE handle = {data.graphics.tables[slot->param].handle +
                                                  uint64_t{slot->binding} * g_srv_increment};
      return HeapOfCached(dev, data, handle.ptr) == r.heap ? handle : D3D12_GPU_DESCRIPTOR_HANDLE{};
    };
    bool uvs = false;
    if (l.uv_slot != 0xFF) {
      CommandListData::VertexBuffer& uv = data.vertex_buffers[l.uv_slot];
      ResolveBuffer(uv);
      const uint64_t from = uv.offset + l.uv_at;
      uvs = uv.buffer != 0 && uv.stride >= 4 && from % 4 == 0 && from + 4 <= uv.buffer_size;
      if (uvs) {
        g.uvs = uv.gpu_va + from;
        g.uv_stride = uv.stride;
        g.uv_bytes = static_cast<uint32_t>(std::min<uint64_t>(uv.buffer_size - from, 0xFFFFFFFFu));
      }
    } else {
      const buffer_range* const factory = param_range(bind->factory_param);
      r.uv_fetch.buffer = descriptor(&bind->uvs, &bind->has_uvs, shader_stage::vertex, l.uv_fetch);
      r.uv_fetch.factory = factory != nullptr ? Address(*factory) : 0;
      uvs = r.uv_fetch.buffer.ptr != 0 && r.uv_fetch.factory != 0;
    }
    r.mask = descriptor(&bind->mask, &bind->has_mask, shader_stage::pixel, l.mask);
    r.masked = uvs && r.mask.ptr != 0;
    if (r.masked && l.strands_at != DrawLayout::kNoStrands)
      r.strands = {descriptor(&bind->strands, &bind->has_strands, shader_stage::pixel, l.strands),
                   descriptor(&bind->strands_where, &bind->has_strands_where, shader_stage::pixel, l.strands_where),
                   l.strands_at};
  }
  g_manager.AtDraw(&data.work, r);
  ++g_draws_recorded;
  if (shadow) ++g_draws_shadow;
  if (!r.casts) ++g_draws_not_casting;
  if (r.masked) ++g_draws_masked;
}

}  // namespace

bool OnDraw(command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
            uint32_t first_instance) {
  if (!OursLive()) return false;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return false;
  if (data->current.water) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    if (AtWaterDraw(cmd_list, *data,
                    [&] { list->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance); }))
      return true;
  }
  if (data->current.blur != Blur::none) AtBlur(cmd_list, *data);
  if (data->current.subsurface) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    if (AtSubsurfaceDraw(cmd_list, *data,
                         [&] { list->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance); }))
      return true;
  }
  const ff7rt::screen::DrawCall draw = {false, vertex_count, instance_count, first_vertex, 0, first_instance};
  bool suppress = false;
  AtLightingDraw(cmd_list, *data, draw, &suppress);
  return suppress;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                   int32_t vertex_offset, uint32_t first_instance) {
  if (!OursLive()) return false;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return false;
  if (data->current.water) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    if (AtWaterDraw(cmd_list, *data, [&] {
          list->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
        }))
      return true;
  }
  if (data->current.blur != Blur::none) AtBlur(cmd_list, *data);
  if (data->current.subsurface) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    if (AtSubsurfaceDraw(cmd_list, *data, [&] {
          list->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
        }))
      return true;
  }
  const ff7rt::screen::DrawCall draw = {true, index_count, instance_count, first_index, vertex_offset, first_instance};
  bool suppress = false;
  if (AtLightingDraw(cmd_list, *data, draw, &suppress)) return suppress;
  const bool shadow = data->current.shadow_depth;
  bool skip = false;
  if (shadow) {
    NoteCaster(*data, first_index, index_count);
    if (data->current.draw == Draw::none) ++g_shadow_draws_other;
    skip = SkipShadow(cmd_list, *data);
    if (skip) ++g_skipped_shadow_draws;
  }
  if (data->current.draw == Draw::none) return skip;
  ++g_draws[static_cast<int>(data->current.draw)];
  // The base pass draws into the G-buffer (seven targets); the shadow passes (ShadowDepthPass) draw every caster near
  // enough to shadow the picture, in view and out of it, with the base pass's View frame and translation
  // (docs/recon.md, "The sun's shadow passes' draws"); prepass and velocity draws bind at most one target and no
  // ShadowDepthPass.
  if (g_manager_ready && data->usable && (data->render_targets >= 4 || shadow) && g_manager.WantsDraws())
    RecordDraw(cmd_list, *data, index_count, instance_count, first_index, vertex_offset, first_instance, shadow);
  return skip;
}

}  // namespace ff7rt::addon
