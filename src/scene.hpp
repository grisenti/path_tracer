#pragma once

#include "common.hpp"

#include <memory>
#include <optional>

#include "primitives.hpp"
#include "core/ray.hpp"

class Integrator;
class Camera;
class Sampler;

class SceneParseException : public std::runtime_error
{
public:
  template <typename... Args>
  SceneParseException(std::format_string<Args...> fmt_string, Args &&...args)
      : std::runtime_error(
            std::format(fmt_string, std::forward<Args>(args)...))
  {
  }
};

struct SceneOverrides
{
  std::optional<uint32_t> spp = {};
  std::optional<std::string> tlas = {};
  // should always be > 0
  Real render_scale = 1;
};

struct Scene
{
  static std::span<const std::string_view> tlas_types();
  static Scene read_from_file(
      std::string_view path, SceneOverrides const &overrides);

  Primitive top_level_primitive = Primitive::new_invalid_primitive();
  std::unique_ptr<Integrator> integrator;
  std::unique_ptr<Camera> camera;
  std::unique_ptr<Sampler> sampler;
  std::vector<Emitter> lights;
  uint32_t image_width;
  uint32_t image_height;
  uint32_t spp;

  std::optional<PrimitiveIntersection> intersect(Ray const &r) const
  {
    return top_level_primitive.intersect(r);
  }

  bool is_hit_by(Ray const &r) const
  {
    return top_level_primitive.is_hit_by(r);
  }
};