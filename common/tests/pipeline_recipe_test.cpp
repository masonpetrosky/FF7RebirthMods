// The game may drop all the inputs to init_pipeline as soon as the callback returns.
// Exercise the copies used by both the vegetation and water workers without a device.
// SPDX-License-Identifier: MIT
#include "common/pipeline_recipe.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>

#include "common/background.hpp"

using namespace reshade::api;

int main() {
  static_assert(!std::is_copy_constructible_v<ff7r::PipelineRecipe>);
  int errors = 0;
  auto check = [&](bool ok, const char* message) {
    if (!ok) {
      std::printf("FAIL: %s\n", message);
      ++errors;
    }
  };
  using Type = pipeline_subobject_type;
  const pipeline_layout layout{123};
  auto recipe = std::make_shared<ff7r::PipelineRecipe>();
  {
    ff7r::BlobPool pool;
    char vs[] = "vertex", ps[] = "pixels", entry[] = "Shade", semantic[] = "TEXCOORD";
    shader_desc vertex{vs, sizeof(vs)};
    shader_desc pixel{ps, sizeof(ps), entry};
    input_element input[2]{};
    input[0].semantic = semantic;
    input[1].semantic = nullptr;
    format targets[] = {format::r32_float, format::r16_float};
    blend_desc blend{};
    blend.render_target_write_mask[1] = 3;
    pipeline_subobject objects[] = {{Type::vertex_shader, 1, &vertex},
                                    {Type::pixel_shader, 1, &pixel},
                                    {Type::input_layout, 2, input},
                                    {Type::render_target_formats, 2, targets},
                                    {Type::blend_state, 1, &blend}};
    if (!recipe->CopyFrom(layout, 5, objects, pool)) return 1;
    check(recipe->count() == 5 && recipe->layout().handle == 123, "pipeline and layout");
    check(recipe->vertex_shader()->code != vs && recipe->pixel_shader()->code != ps, "owned shader bytes");
    check(recipe->pixel_shader()->code == pool.Get(ps, sizeof(ps))->data(), "identical shaders share storage");
    check(recipe->pixel_shader()->code != pool.Get(vs, sizeof(vs))->data(), "distinct equal-sized shaders");
    std::memset(vs, 0, sizeof(vs));
    std::memset(ps, 0, sizeof(ps));
    entry[0] = semantic[0] = 0;
    pixel = vertex = {};
    input[0].semantic = nullptr;
    blend.render_target_write_mask[1] = 0;
    targets[1] = format::unknown;
    objects[0].data = nullptr;
  }

  ff7r::BackgroundQueue worker;
  worker.Start();
  worker.Post([&, recipe] {
    const auto* vertex = recipe->Get<shader_desc>(Type::vertex_shader);
    const auto* pixel = recipe->Get<shader_desc>(Type::pixel_shader);
    const auto* input = recipe->Get<input_element>(Type::input_layout);
    const auto* targets = recipe->Get<format>(Type::render_target_formats);
    const auto* blend = recipe->Get<blend_desc>(Type::blend_state);
    check(vertex && vertex == recipe->vertex_shader() && vertex->code_size == 7 &&
              !std::memcmp(vertex->code, "vertex", 7),
          "vertex shader outlives the callback");
    check(pixel && pixel == recipe->pixel_shader() && pixel->code_size == 7 && !std::memcmp(pixel->code, "pixels", 7) &&
              !std::strcmp(pixel->entry_point, "Shade"),
          "pixel shader and entry point outlive the callback");
    check(input && input[0].semantic && !std::strcmp(input[0].semantic, "TEXCOORD") && !input[1].semantic,
          "input semantics outlive the callback");
    check(targets && targets[1] == format::r16_float && blend && blend->render_target_write_mask[1] == 3,
          "render target formats and blend state outlive the callback");
    const format replacement = format::r32_float;
    recipe->Set(Type::render_target_formats, &replacement, 1);
    check(recipe->count() == 5 && recipe->data()[3].count == 1 &&
              recipe->Get<format>(Type::render_target_formats) != &replacement,
          "owned replacement");
  });
  recipe.reset();
  worker.Stop();

  ff7r::BlobPool pool;
  shader_desc ps{"ps", 3};
  pipeline_subobject object{Type::pixel_shader, 1, &ps};
  ps.spec_constants = 1;
  check(!ff7r::PipelineRecipe{}.CopyFrom(layout, 1, &object, pool), "unsupported shader constants refused");
  ps.spec_constants = 0;
  object.count = 2;
  check(!ff7r::PipelineRecipe{}.CopyFrom(layout, 1, &object, pool), "unsupported shader array refused");
  object = {Type::vertex_shader, 1, &ps};
  check(!ff7r::PipelineRecipe{}.CopyFrom(layout, 1, &object, pool), "missing pixel shader refused");
  if (!errors) std::puts("pipeline_recipe_test: PASS");
  return errors != 0;
}
