#include "scene.hpp"

#include <algorithm>
#include <filesystem>

#include <stb_image.h>

#include "cameras.hpp"
#include "integrators.hpp"
#include "core/utils.hpp"
#include "scene/toml_helpers.hpp"
#include "scene/mesh_decoder.hpp"
#include "scene/properties.hpp"

namespace
{

std::vector<uint32_t> read_indices(toml::array const &list)
{
  std::vector<uint32_t> result;
  result.reserve(list.size());
  std::ranges::transform(list, std::back_insert_iterator(result),
      [](toml::node const &node) -> uint32_t
      {
        if (auto const value_ptr = node.as<int64_t>())
          return as<uint32_t>(static_cast<int64_t>(*value_ptr));
        throw SceneParseException(
            "index array should only contain integers (line: {})",
            node.source().begin.line);
      });
  return result;
}

template <ModifiableArray A>
  requires std::is_same_v<ComponentT<A>, Real>
std::vector<A> read_list_of_arrays(toml::array const &list)
{
  if (list.size() % A::SIZE != 0)
  {
    throw SceneParseException("array size is not divisible by {} at line {}",
        A::SIZE, list.source().begin.line);
  }

  std::vector<A> result;
  for (size_t i = 0; i < list.size(); i += A::SIZE)
  {
    A arr;
    for (size_t j = 0; j < A::SIZE; ++j)
      arr[j] = to_float(list[i + j]);
    result.push_back(arr);
  }
  return result;
}

std::vector<Shape> read_triangle_mesh(toml::table const &table)
{
  auto indices = read_indices(get_as<toml::array>(table, "indices"));
  auto positions
      = read_list_of_arrays<Point3f>(get_as<toml::array>(table, "positions"));
  if (positions.size() < 3)
  {
    throw SceneParseException("positions field of triangle mesh should have "
                              "at least 3 elements (line {})",
        table.source().begin.line);
  }

  if (auto const transform = read_object_transform_opt(table, "to_world"))
  {
    for (auto &p : positions)
      p = *transform * p;
  }

  TriangleMesh mesh(std::move(indices), std::move(positions), {}, {});
  return Shape::new_triangles(std::move(mesh));
}

Texture load_texture(
    std::string const &path_str, bool const convert_to_linear_space)
{
  int width;
  int height;
  int channels;
  auto const data = stbi_load(path_str.c_str(), &width, &height, &channels, 3);
  if (!data)
    throw SceneParseException("invalid image at {}", path_str);
  std::vector<Color3f> image_data;
  image_data.reserve(as<size_t>(width * height));
  for (int i = 0; i < height; ++i)
  {
    auto row_ptr = data + i * width * 3;
    for (int j = 0; j < width; ++j)
    {
      auto color = color_from_uint_rgb(
          row_ptr[j * 3], row_ptr[j * 3 + 1], row_ptr[j * 3 + 2]);
      if (convert_to_linear_space)
        color = to_linear(color);
      image_data.push_back(color);
    }
  }
  stbi_image_free(data);

  return Texture::new_image_texture(ImageTexture(
      as<uint32_t>(width), as<uint32_t>(height), std::move(image_data)));
}

class SceneParser
{
public:
  SceneParser(std::filesystem::path const &file_path,
      SceneOverrides const *scene_overrides)
      : _scene_config(parse_toml_file(file_path)),
        _base_path(file_path.parent_path()), _scene_overrides(scene_overrides)
  {
  }

  // only meant to be called once
  Scene parse();

  std::filesystem::path resolve_asset_path(std::string_view filename) const
  {
    return _base_path / filename;
  }

  void generate_top_level_primitive(
      std::string_view tlas_type, std::string_view build_method_str);
  void process_primitive(
      std::vector<Primitive> &primitives, toml::node const &prim);
  void process_primitive_object(
      std::vector<Primitive> &primitives, toml::table const &prim_table);
  std::vector<Shape> create_shapes(toml::table const &table) const;
  BSDF read_bsdf(toml::table const &primitive_table);
  Texture read_texture(toml::node const &node);
  void read_integrator();
  void generate_camera();

private:
  toml::table _scene_config;
  std::filesystem::path _base_path;
  SceneOverrides const *_scene_overrides;
  Scene _result = {};
};

Scene SceneParser::parse()
{
  Timer timer;

  auto const image_width = get_as<int64_t>(_scene_config, "width");
  auto const image_height = get_as<int64_t>(_scene_config, "height");
  if (image_width <= 0 || image_height <= 0)
    throw SceneParseException("invalid image size");

  auto const scaled_image_width
      = std::round(as<Real>(image_width) * _scene_overrides->render_scale);
  auto const scaled_image_height
      = std::round(as<Real>(image_height) * _scene_overrides->render_scale);

  if (scaled_image_width <= 0
      || scaled_image_width > as<Real>(std::numeric_limits<uint32_t>::max())
      || scaled_image_height <= 0
      || scaled_image_height > as<Real>(std::numeric_limits<uint32_t>::max()))
  {
    throw SceneParseException("invalid scaled image size");
  }

  _result.image_width = as<uint32_t>(scaled_image_width);
  _result.image_height = as<uint32_t>(scaled_image_height);

  if (_scene_overrides->spp)
    _result.spp = _scene_overrides->spp.value();
  else
    _result.spp = as<uint32_t>(get_as<int64_t>(_scene_config, "spp"));
  _result.sampler = std::make_unique<UniformSampler>();

  auto const tlas_build_method
      = get_str_opt(_scene_config, "tlas_build_method").value_or("sah");

  if (_scene_overrides->tlas)
    generate_top_level_primitive(
        _scene_overrides->tlas.value(), tlas_build_method);
  else if (auto const tlas_type = get_str_opt(_scene_config, "tlas"))
    generate_top_level_primitive(tlas_type.value(), tlas_build_method);
  else
    generate_top_level_primitive("bvh", tlas_build_method);
  read_integrator();
  generate_camera();

  auto const time_to_read_scene = timer.check();
  std::println("reading scene took {}", duration_string(time_to_read_scene));
  return std::move(_result);
}

void SceneParser::generate_top_level_primitive(
    std::string_view tlas_type, std::string_view build_method_str)
{
  const auto primitives_config = _scene_config["primitive"].as_array();
  if (!primitives_config)
    throw SceneParseException("scene should contain at least one primitive");

  std::vector<Primitive> primitives;
  for (auto const &prim : *primitives_config)
    process_primitive(primitives, prim);

  if (tlas_type == "bvh8" && primitives.size() < Bvh8::MIN_PRIMITIVES)
  {
    std::println(
        "WARNING: selected bvh8 but the scene is too small, switching to bvh");
    tlas_type = "bvh";
  }

  if (tlas_type == "bvh8" && build_method_str == "hlbvh")
  {
    std::println("WARNING: hlbvh build mode is not supported for bvh8, "
                 "switching to bvh");
    tlas_type = "bvh";
  }

  BVHBuildMethod build_method;
  if (build_method_str == "sah")
    build_method = BVHBuildMethod::SAH;
  else if (build_method_str == "hlbvh")
    build_method = BVHBuildMethod::HLBVH;
  else
  {
    throw SceneParseException(
        "invalid build method for tlas ('{}')", build_method_str);
  }

  Timer bvh_build_timer;
  if (tlas_type == "bvh")
  {
    auto bvh = Bvh(std::move(primitives), build_method);
    auto const bvh_build_time = bvh_build_timer.check();
    bvh.print_statistics();
    std::println("BVH building took {}", duration_string(bvh_build_time));
    _result.top_level_primitive = Primitive::new_bvh_aggregate(std::move(bvh));
  }
  else if (tlas_type == "bvh8")
  {
    auto bvh = Bvh8(std::move(primitives), build_method);
    auto const bvh_build_time = bvh_build_timer.check();
    bvh.print_statistics();
    std::println("BVH building took {}", duration_string(bvh_build_time));
    _result.top_level_primitive
        = Primitive::new_bvh8_aggregate(std::move(bvh));
  }
  else
  {
    throw SceneParseException(
        "an invalid top level acceleration structure was specified ('{}')",
        tlas_type);
  }
}

void SceneParser::process_primitive(
    std::vector<Primitive> &primitives, toml::node const &prim)
{
  auto const prim_table_ptr = prim.as_table();
  if (!prim_table_ptr)
  {
    throw SceneParseException(
        "expected table at line {}", prim.source().begin.line);
  }
  auto const &prim_table = *prim.as_table();
  auto const prim_type = get_type(prim_table);
  if (prim_type == "object")
  {
    process_primitive_object(primitives, prim_table);
  }
  else
  {
    throw SceneParseException("invalid primitive type: '{}' (line {})",
        prim_type, prim_table.source().begin.line);
  }
}

void SceneParser::process_primitive_object(
    std::vector<Primitive> &primitives, toml::table const &prim_table)
{
  auto const shapes = create_shapes(get_as<toml::table>(prim_table, "shape"));
  auto const bsdf = read_bsdf(prim_table);
  auto const emitter_table_opt
      = get_as_opt<toml::table>(prim_table, "emitter");
  if (!emitter_table_opt.has_value())
  {
    for (auto const s : shapes)
    {
      primitives.push_back(Primitive::new_basic_primitive(
          BasicPrimitive(s, Emitter::new_invalid_emitter(), bsdf)));
    }
    return;
  }
  auto const &emitter_table = *emitter_table_opt.value();
  auto const type = get_type(emitter_table);
  if (type == "area")
  {
    for (auto const s : shapes)
    {
      auto const emitter = Emitter::new_area_emitter(
          AreaEmitter(Properties(&emitter_table), s));
      _result.lights.push_back(emitter);
      primitives.push_back(
          Primitive::new_basic_primitive(BasicPrimitive(s, emitter, bsdf)));
    }
  }
  else
  {
    throw SceneParseException(
        "emitter type {} has not been implemented yet", type);
  }
}

std::vector<Shape> SceneParser::create_shapes(toml::table const &table) const
{
  auto type = get_type(table);
  if (type == "sphere")
  {
    return { Shape::new_sphere(Properties(&table)) };
  }
  if (type == "triangle_mesh")
  {
    return read_triangle_mesh(table);
  }
  if (type == "obj_mesh")
  {
    auto const path
        = resolve_asset_path(get_as<std::string>(table, "filename"));
    auto const transform = read_object_transform_opt(table, "to_world");
    return Shape::new_triangles(read_obj_mesh(path, transform));
  }
  if (type == "ply_mesh")
  {
    auto const path
        = resolve_asset_path(get_as<std::string>(table, "filename"));
    auto const transform = read_object_transform_opt(table, "to_world");
    return Shape::new_triangles(read_ply_mesh(path, transform));
  }
  throw SceneParseException(
      "shape type {} has not yet been implemented", type);
}

BSDF SceneParser::read_bsdf(toml::table const &primitive_table)
{
  auto const &bsdf_table = get_as<toml::table>(primitive_table, "bsdf");
  auto const type = get_type(bsdf_table);
  Properties const props(&bsdf_table);
  if (type == "diffuse")
  {
    auto const albedo = read_texture(get_node(bsdf_table, "albedo"));
    return BSDF::new_diffuse_bsdf(Diffuse(props, albedo));
  }
  if (type == "dielectric")
    return BSDF::new_dielectric_bsdf(Dielectric(props));
  if (type == "mirror")
    return BSDF::new_mirror_bsdf(Mirror(props));
  if (type == "microfacet")
    return BSDF::new_microfacet_bsdf(Microfacet(props));
  throw SceneParseException("bsdf type {} has not been implemented yet", type);
}

Texture SceneParser::read_texture(toml::node const &node)
{
  if (node.is_array())
  {
    auto color = to_float_array<Color3f>(*node.as_array());
    return Texture::new_single_color_texture(SingleColorTexture(color));
  }

  if (node.is_table())
  {
    auto const &tex_table = *node.as_table();
    auto const type = get_type(tex_table);
    if (type == "single_color_texture")
    {
      auto const color = get_float_array<Color3f>(tex_table, "color");
      return Texture::new_single_color_texture(SingleColorTexture(color));
    }
    if (type == "image_texture")
    {
      auto const path_str
          = resolve_asset_path(get_as<std::string>(tex_table, "filename"))
                .string();
      auto const color_space
          = get_str_opt(tex_table, "color_space").value_or("srgb");
      if (color_space != "srgb" && color_space != "linear")
      {
        throw SceneParseException("{} is not a valid color space (line {})",
            color_space, node.source().begin.line);
      }
      auto const convert_to_linear_space = color_space == "srgb";
      return load_texture(path_str, convert_to_linear_space);
    }

    throw SceneParseException(
        "invalid texture type {} ({})", type, node.source().begin.line);
  }

  throw SceneParseException(
      "expected either texture node or array at {}", node.source().begin.line);
}

void SceneParser::read_integrator()
{
  auto const &integrator_config
      = get_as<toml::table>(_scene_config, "integrator");
  auto const type = get_type(integrator_config);
  if (type == "normals")
  {
    _result.integrator = std::make_unique<NormalsIntegrator>();
  }
  else if (type == "random_walk")
  {
    _result.integrator = std::make_unique<RandomWalkIntegrator>(
        Properties(&integrator_config));
  }
  else if (type == "simple_path")
  {
    _result.integrator = std::make_unique<SimplePathIntegrator>(
        Properties(&integrator_config),
        std::make_unique<UniformLightSampler>(_result));
  }
  else if (type == "path")
  {
    _result.integrator
        = std::make_unique<PathIntegrator>(Properties(&integrator_config),
            std::make_unique<UniformLightSampler>(_result));
  }
  else
  {
    throw SceneParseException(
        "integrator type '{}' has not yet been implemented", type);
  }
}

void SceneParser::generate_camera()
{
  auto const &camera_config = get_as<toml::table>(_scene_config, "camera");
  auto const type = get_type(camera_config);
  if (type == "perspective")
  {
    auto const view_transform
        = read_view_transform(camera_config, "view_transform");
    _result.camera
        = std::make_unique<PerspectiveCamera>(Properties(&camera_config),
            view_transform, _result.image_width, _result.image_height);
  }
  else if (type == "orthographic")
  {
    auto const view_transform
        = read_view_transform(camera_config, "view_transform");
    _result.camera
        = std::make_unique<OrthographicCamera>(Properties(&camera_config),
            view_transform, _result.image_width, _result.image_height);
  }
  else
  {
    throw SceneParseException("invalid camera type '{}'", type);
  }
}

std::array<std::string_view, 2> constexpr TLAS_TYPES = {
  "bvh",
  "bvh8",
};

}

std::span<const std::string_view> Scene::tlas_types()
{
  return TLAS_TYPES;
}

Scene Scene::read_from_file(
    std::string_view path, SceneOverrides const &overrides)
{
  auto parser = SceneParser(path, &overrides);
  return parser.parse();
}