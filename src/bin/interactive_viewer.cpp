#include "interactive_viewer.hpp"

#include <SDL3/SDL.h>

namespace
{

template <std::integral T>
SDL_Rect bounds_to_rect(Bbox2<T> const &bounds)
{
  return {
    .x = as<int>(bounds.min.x),
    .y = as<int>(bounds.min.y),
    .w = as<int>(bounds.max.x - bounds.min.x),
    .h = as<int>(bounds.max.y - bounds.min.y),
  };
}

template <Numeric T>
SDL_FRect bounds_to_frect(Bbox2<T> const &bounds)
{
  return {
    .x = as<float>(bounds.min.x),
    .y = as<float>(bounds.min.y),
    .w = as<float>(bounds.max.x - bounds.min.x),
    .h = as<float>(bounds.max.y - bounds.min.y),
  };
}

}

InteractiveViewer::InteractiveViewer(std::span<const Color3f> image,
    uint32_t image_width, uint32_t image_height)
    : _image(image), _image_width(image_width), _image_height(image_height)
{
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
    PT_FATAL("failed to initialize SDL ({})", SDL_GetError());

  if (!SDL_CreateWindowAndRenderer(
          "Path tracer", 1, 1, SDL_WINDOW_RESIZABLE, &_window, &_renderer))
  {
    PT_FATAL("couldn't create window/renderer: {}", SDL_GetError());
  }

  auto const window_display_id = SDL_GetDisplayForWindow(_window);
  auto const display_mode = SDL_GetDesktopDisplayMode(window_display_id);
  if (!display_mode)
    PT_FATAL("failed to get display information ({})", SDL_GetError());

  _image_aspect_ratio = as<Real>(_image_width) / as<Real>(_image_height);
  auto const display_aspect_ratio
      = as<Real>(display_mode->w) / as<Real>(display_mode->h);

  // we don't want the image to fill the whole screen, the code below ensures
  // that the largest window size is at most half the display resolution, while
  // keeping the correct image aspect ratio
  int window_width;
  int window_height;
  if (_image_aspect_ratio <= display_aspect_ratio)
  {
    window_height = std::min(as<int>(image_height), display_mode->h / 2);
    // since image aspect ratio <= display aspect ratio:
    // window_height * image_aspect_ratio <= window_height *
    // display_aspect_ratio <= window_width / 2
    window_width
        = as<int>(std::round(as<Real>(window_height) * _image_aspect_ratio));
  }
  else
  {
    window_width = std::min(as<int>(image_width), display_mode->w / 2);
    // similar to the case above
    window_height
        = as<int>(std::round(as<Real>(window_width) / _image_aspect_ratio));
  }

  SDL_SetWindowSize(_window, window_width, window_height);
  SDL_SetWindowPosition(
      _window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

  _framebuffer_screen_loc = Bbox2u(splat<Point2u>(0),
      Point2u(as<uint32_t>(window_width), as<uint32_t>(window_height)));

  _framebuffer = SDL_CreateTexture(_renderer, SDL_PIXELFORMAT_RGBA32,
      SDL_TEXTUREACCESS_STREAMING, as<int>(image_width),
      as<int>(image_height));
}

void InteractiveViewer::update_chunk(Bbox2u const &bounds, uint32_t spp)
{
  std::lock_guard lock(_finished_chunks_mutex);
  _finished_chunks.push(ImageWriteChunk{ bounds, spp });
  ++_pending_updates_count;
}

void InteractiveViewer::wait_for_pending_updates()
{
  std::unique_lock lock(_finished_chunks_mutex);
  _cv.wait(lock, [this] { return _pending_updates_count == 0; });
}

bool InteractiveViewer::render_frame()
{
  SDL_Event event;
  while (SDL_PollEvent(&event))
  {
    if (event.type == SDL_EVENT_QUIT)
    {
      return false;
    }
    if (event.type == SDL_EVENT_WINDOW_RESIZED)
    {
      update_framebuffer_location_and_size();
    }
    if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED
        && event.window.windowID == SDL_GetWindowID(_window))
    {
      return false;
    }
  }

  update_texture();

  SDL_SetRenderDrawColor(_renderer, 0, 0, 0, 255);
  SDL_RenderClear(_renderer);
  auto const dstrect = bounds_to_frect(_framebuffer_screen_loc);
  SDL_RenderTexture(_renderer, _framebuffer, nullptr, &dstrect);
  SDL_RenderPresent(_renderer);

  return true;
}

InteractiveViewer::~InteractiveViewer()
{
  SDL_DestroyTexture(_framebuffer);
  SDL_DestroyRenderer(_renderer);
  SDL_DestroyWindow(_window);
  SDL_Quit();
}

std::optional<InteractiveViewer::ImageWriteChunk>
InteractiveViewer::next_finished_chunk()
{
  std::lock_guard lock(_finished_chunks_mutex);
  if (!_finished_chunks.empty())
  {
    ImageWriteChunk chunk = _finished_chunks.front();
    _finished_chunks.pop();
    return chunk;
  }
  return {};
}

void InteractiveViewer::update_texture_region(ImageWriteChunk const &chunk)
{
  auto const rect = bounds_to_rect(chunk.bounds);
  void *texture_pixels;
  int pitch;
  SDL_LockTexture(_framebuffer, &rect, &texture_pixels, &pitch);
  for (size_t i = 0; i < as<size_t>(rect.h); ++i)
  {
    for (size_t j = 0; j < as<size_t>(rect.w); ++j)
    {
      auto const tex_idx = i * (as<size_t>(pitch) / sizeof(uint32_t)) + j;
      auto const image_idx
          = (as<size_t>(rect.y) + i) * _image_width + as<size_t>(rect.x) + j;
      auto const &c = _image[image_idx];
      static_cast<uint32_t *>(texture_pixels)[tex_idx]
          = as_32bit_value(to_srgb(c / as<Real>(chunk.spp)));
    }
  }
  SDL_UnlockTexture(_framebuffer);
  {
    std::unique_lock lock(_finished_chunks_mutex);
    --_pending_updates_count;
  }
  _cv.notify_all();
}

void InteractiveViewer::update_texture()
{
  while (auto const chunk = next_finished_chunk())
    update_texture_region(*chunk);
}

void InteractiveViewer::update_framebuffer_location_and_size()
{
  // keep the image centered inside the window and either make it larger or
  // smaller
  int new_width, new_height;
  SDL_GetWindowSize(_window, &new_width, &new_height);
  auto const window_aspect_ratio_new
      = as<Real>(new_width) / as<Real>(new_height);

  // TODO: maybe this should be combined with the code in the constructor
  int image_extent_x;
  int image_extent_y;
  if (_image_aspect_ratio <= window_aspect_ratio_new)
  {
    image_extent_y = std::min(as<int>(_image_height), new_height);
    image_extent_x
        = as<int>(std::round(as<Real>(image_extent_y) * _image_aspect_ratio));
  }
  else
  {
    image_extent_x = std::min(as<int>(_image_width), new_width);
    image_extent_y
        = as<int>(std::round(as<Real>(image_extent_x) / _image_aspect_ratio));
  }

  _framebuffer_screen_loc.min.x = as<uint32_t>(new_width - image_extent_x) / 2;
  _framebuffer_screen_loc.min.y
      = as<uint32_t>(new_height - image_extent_y) / 2;
  _framebuffer_screen_loc.max.x
      = _framebuffer_screen_loc.min.x + as<uint32_t>(image_extent_x);
  _framebuffer_screen_loc.max.y
      = _framebuffer_screen_loc.min.y + as<uint32_t>(image_extent_y);
}