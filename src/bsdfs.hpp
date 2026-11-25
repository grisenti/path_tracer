#pragma once

#include "common.hpp"
#include "textures.hpp"

#include "core/color.hpp"
#include "core/handle.hpp"

class Diffuse;
class Dielectric;
class Mirror;
class Properties;
class Microfacet;

struct BSDFParams
{
  UVec3f wi;
  UVec3f wo;
  Point2f uv;
};

enum class Measure
{
  SolidAngle,
  Discrete,
  End,
};

struct BSDFRecord
{
  BSDFParams params;
  Measure measure;
  Color3f value;
};

class BSDF
{
public:
  static BSDF new_invalid_bsdf();
  static BSDF new_diffuse_bsdf(Diffuse bsdf);
  static BSDF new_dielectric_bsdf(Dielectric bsdf);
  static BSDF new_mirror_bsdf(Mirror bsdf);
  static BSDF new_microfacet_bsdf(Microfacet bsdf);

  std::optional<BSDFRecord> sample(
      UVec3f const &wi, Point2f const &sample, Point2f const &uv) const;
  Color3f eval(BSDFParams const &params) const;
  Real pdf(BSDFParams const &params) const;
  bool is_diffuse() const;

private:
  static std::vector<Diffuse> all_diffuse_bsdfs;
  static std::vector<Dielectric> all_dielectric_bsdfs;
  static std::vector<Mirror> all_mirror_bsdfs;
  static std::vector<Microfacet> all_microface_bsdfs;

  enum class BSDFType
  {
    Diffuse,
    Dielectric,
    Mirror,
    Microfacet,
    End
  };

  BSDF(uint64_t index, BSDFType type) : _handle(index, type)
  {
  }

  Handle<BSDFType> _handle;
};

class Diffuse
{
public:
  explicit Diffuse(Properties const &props, Texture albedo);

  std::optional<BSDFRecord> sample(
      UVec3f const &wi, Point2f const &sample, Point2f const &uv) const;

  Color3f eval(BSDFParams const &params) const;

  Real pdf(BSDFParams const &params) const;

private:
  Texture _albedo;
};

class Dielectric
{
public:
  explicit Dielectric(Properties const &props);

  std::optional<BSDFRecord> sample(
      UVec3f const &wi, Point2f const &sample, Point2f const &uv) const;

  Color3f eval(BSDFParams const &params) const;

  Real pdf(BSDFParams const &params) const;

private:
  Real _int_ior;
  Real _ext_ior;
};

class Mirror
{
public:
  explicit Mirror(Properties const &props);

  std::optional<BSDFRecord> sample(
      UVec3f const &wi, Point2f const &sample, Point2f const &uv) const;

  Color3f eval(BSDFParams const &params) const;

  Real pdf(BSDFParams const &params) const;
};

// from https://wjakob.github.io/nori/
class Microfacet
{
public:
  explicit Microfacet(Properties const &props);

  std::optional<BSDFRecord> sample(
      UVec3f const &wi, Point2f const &sample, Point2f const &uv) const;

  Color3f eval(BSDFParams const &params) const;

  Real pdf(BSDFParams const &params) const;

private:
  Real _alpha;
  Real _int_ior;
  Real _ext_ior;
  Color3f _kd;
  Real _ks;
};

inline std::optional<BSDFRecord> BSDF::sample(
    UVec3f const &wi, Point2f const &sample, Point2f const &uv) const
{
  switch (_handle.type())
  {
  case BSDFType::Diffuse:
    return all_diffuse_bsdfs[_handle.index()].sample(wi, sample, uv);
  case BSDFType::Dielectric:
    return all_dielectric_bsdfs[_handle.index()].sample(wi, sample, uv);
  case BSDFType::Mirror:
    return all_mirror_bsdfs[_handle.index()].sample(wi, sample, uv);
  case BSDFType::Microfacet:
    return all_microface_bsdfs[_handle.index()].sample(wi, sample, uv);
  case BSDFType::End:
    PT_FATAL("called sample on invalid bsdf");
  default:
    PT_FATAL("bsdf has not yet been implemented");
  }
}

inline Color3f BSDF::eval(BSDFParams const &params) const
{
  switch (_handle.type())
  {
  case BSDFType::Diffuse:
    return all_diffuse_bsdfs[_handle.index()].eval(params);
  case BSDFType::Dielectric:
    return all_dielectric_bsdfs[_handle.index()].eval(params);
  case BSDFType::Mirror:
    return all_mirror_bsdfs[_handle.index()].eval(params);
  case BSDFType::Microfacet:
    return all_microface_bsdfs[_handle.index()].eval(params);
  case BSDFType::End:
    PT_FATAL("called eval on invalid bsdf");
  default:
    PT_FATAL("bsdf has not yet been implemented");
  }
}

inline Real BSDF::pdf(BSDFParams const &params) const
{
  switch (_handle.type())
  {
  case BSDFType::Diffuse:
    return all_diffuse_bsdfs[_handle.index()].pdf(params);
  case BSDFType::Dielectric:
    return all_dielectric_bsdfs[_handle.index()].pdf(params);
  case BSDFType::Mirror:
    return all_mirror_bsdfs[_handle.index()].pdf(params);
  case BSDFType::Microfacet:
    return all_microface_bsdfs[_handle.index()].pdf(params);
  case BSDFType::End:
    PT_FATAL("called pdf on invalid bsdf");
  default:
    PT_FATAL("bsdf has not yet been implemented");
  }
}

inline bool BSDF::is_diffuse() const
{
  switch (_handle.type())
  {
  case BSDFType::Diffuse:
  case BSDFType::Microfacet:
    return true;
  case BSDFType::Dielectric:
  case BSDFType::Mirror:
    return false;
  case BSDFType::End:
    PT_FATAL("called 'is_diffuse' on invalid bsdf");
  default:
    PT_FATAL("bsdf has not yet been implemented");
  }
}