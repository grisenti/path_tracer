#include "textures.hpp"

std::vector<SingleColorTexture> Texture::all_single_color_textures;
std::vector<ImageTexture> Texture::all_image_textures;

SingleColorTexture::SingleColorTexture(Color3f const &color) : _color(color)
{
}

Texture Texture::new_single_color_texture(SingleColorTexture tex)
{
  auto const index = all_single_color_textures.size();
  all_single_color_textures.push_back(tex);
  return Texture(index, TextureType::SingleColorTexture);
}

Texture Texture::new_image_texture(ImageTexture tex)
{
  auto const index = all_image_textures.size();
  all_image_textures.push_back(std::move(tex));
  return Texture(index, TextureType::ImageTexture);
}

ImageTexture::ImageTexture(
    uint32_t width, uint32_t height, std::vector<Color3f> image_data)
    : _image_width(width), _image_height(height),
      _image_data(std::move(image_data))
{
}

Color3f ImageTexture::eval(Point2f const &uv) const
{
  auto const u = std::abs(std::fmod(uv.x, 1._r));
  auto const v = 1._r - std::abs(std::fmod(uv.y, 1._r));

  auto x = as<size_t>(u * as<Real>(_image_width));
  x = std::max(x, as<size_t>(_image_width - 1));
  auto y = as<size_t>(v * as<Real>(_image_height));
  y = std::max(y, as<size_t>(_image_height - 1));
  return _image_data[y * _image_width + x];
}