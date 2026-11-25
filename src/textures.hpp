#pragma once

#include "common.hpp"

#include "core/handle.hpp"
#include "core/color.hpp"

class Properties;

class SingleColorTexture;
class ImageTexture;

class Texture
{
public:
  static Texture new_single_color_texture(SingleColorTexture tex);
  static Texture new_image_texture(ImageTexture);

  Color3f eval(Point2f const &uv) const;

private:
  static std::vector<SingleColorTexture> all_single_color_textures;
  static std::vector<ImageTexture> all_image_textures;

  enum class TextureType
  {
    SingleColorTexture,
    ImageTexture,
    End,
  };

  Texture(uint64_t index, TextureType type) : _handle(index, type)
  {
  }

  Handle<TextureType> _handle;
};

class SingleColorTexture
{
public:
  SingleColorTexture(Color3f const &color);

  Color3f eval(Point2f const &) const
  {
    return _color;
  }

private:
  Color3f _color;
};

class ImageTexture
{
public:
  ImageTexture(
      uint32_t width, uint32_t height, std::vector<Color3f> image_data);

  Color3f eval(Point2f const &uv) const;

private:
  uint32_t _image_width;
  uint32_t _image_height;
  // stored by row starting with the one at the top of the image
  // TODO: maybe we should consider starting from the bottom of the image
  std::vector<Color3f> _image_data;
};

inline Color3f Texture::eval(Point2f const &uv) const
{
  switch (_handle.type())
  {
  case TextureType::SingleColorTexture:
    return all_single_color_textures[_handle.index()].eval(uv);
  case TextureType::ImageTexture:
    return all_image_textures[_handle.index()].eval(uv);
  case TextureType::End:
    PT_FATAL("called eval for invalid texture type");
  default:
    PT_FATAL("texture has not yet been implemented");
  }
}