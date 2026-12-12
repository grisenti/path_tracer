#include <thread>
#include <utility>
#include <vector>
#include <algorithm>
#include <mutex>
#include <queue>
#include <filesystem>

#include <stb_image_write.h>
#include <ImfRgba.h>
#include <ImfRgbaFile.h>

#include "cameras.hpp"
#include "cli.hpp"
#include "scene.hpp"
#include "core/color.hpp"
#include "integrators.hpp"
#include "core/utils.hpp"
#include "concurrency.hpp"
#include "interactive_viewer.hpp"

std::vector<Bbox2u> divide_image(uint32_t width, uint32_t height)
{
  uint32_t constexpr CHUNK_SIZE = 32;
  auto const n_chunks_x = width / CHUNK_SIZE + (width % CHUNK_SIZE != 0);
  auto const n_chunks_y = height / CHUNK_SIZE + (height % CHUNK_SIZE != 0);
  std::vector<Bbox2u> result;
  result.reserve(n_chunks_x * n_chunks_y);
  for (uint32_t i = 0; i < n_chunks_y; ++i)
  {
    for (uint32_t j = 0; j < n_chunks_x; ++j)
    {
      auto const x_min = j * CHUNK_SIZE;
      auto const y_min = i * CHUNK_SIZE;
      auto const x_max = std::min(j * CHUNK_SIZE + CHUNK_SIZE, width);
      auto const y_max = std::min(i * CHUNK_SIZE + CHUNK_SIZE, height);
      result.push_back(Bbox2u({ x_min, y_min }, { x_max, y_max }));
    }
  }
  return result;
}

class RenderTimer
{
public:
  RenderTimer(uint64_t total_samples) : total_samples(total_samples)
  {
  }

  void add_completed_samples(uint64_t completed_samples)
  {
    using namespace std::chrono_literals;
    std::unique_lock lock(mutex);
    traced_samples += completed_samples;
    auto const t = last_checked_timer.check();
    auto const percentage_done
        = as<double>(traced_samples) / as<double>(total_samples) * 100.0;
    if (t > report_threshold && percentage_done > 1)
    {
      report_threshold = 5s;
      last_checked_timer.reset();
      auto const total_time_tracing = timer.check();
      auto const est = (total_time_tracing / as<double>(traced_samples))
                       * as<double>(total_samples - traced_samples);
      lock.unlock();
      std::println("rendering {:.2f}% done, estimated time remaining: {}",
          percentage_done, duration_string(est));
    }
  }

private:
  uint64_t total_samples;
  uint64_t traced_samples = 0;
  std::chrono::duration<double> report_threshold{ 0 };
  Timer timer;
  Timer last_checked_timer;
  std::mutex mutex;
};

struct App
{
  App(ProgramOptions opts) : options(std::move(opts))
  {
  }

  void init_scene(std::string_view filename, SceneOverrides const &overrides)
  {
    try
    {
      scene = Scene::read_from_file(filename, overrides);
    }
    catch (SceneParseException const &e)
    {
      std::println("Parsing error: {}", e.what());
      std::exit(EXIT_FAILURE);
    }
  }

  void render_sample(uint64_t sample_index)
  {
    auto const image_size
        = as<uint64_t>(scene.image_height) * as<uint64_t>(scene.image_width);
    auto const pixel_index = sample_index % image_size;
    auto const x = pixel_index % scene.image_width;
    auto const y = pixel_index / scene.image_width;
    auto sampler = scene.sampler->clone();
    sampler->start_pixel_samples(sample_index);
    auto const sample_offset = as_vec2(sampler->next_2D());
    auto const pixel_center = Point2f(as<float>(x), as<float>(y));
    auto const ray = scene.camera->camera_ray(pixel_center + sample_offset);
    auto const c = scene.integrator->Li(scene, *sampler, ray);
    std::println("rendered color {}", c);
  }

  void output_png(std::filesystem::path const &output_path) const
  {
    std::vector<uint32_t> buffer(image.size());
    for (size_t i = 0; i < image.size(); ++i)
    {
      auto const c = image[i];
      auto const c32 = as_32bit_value(to_srgb(c / as<Real>(scene.spp)));
      buffer[i] = c32;
    }
    auto const path_str = output_path.string();
    stbi_write_png(path_str.c_str(), as<int>(scene.image_width),
        as<int>(scene.image_height), 4, buffer.data(),
        as<int>(scene.image_width * sizeof(uint32_t)));
  }

  void output_exr(std::filesystem::path const &output_path) const
  {
    try
    {
      using namespace IMATH_NAMESPACE;
      using namespace OPENEXR_IMF_NAMESPACE;
      auto const out_file_string = output_path.string();
      RgbaOutputFile file(out_file_string.c_str(), as<int>(scene.image_width),
          as<int>(scene.image_height), WRITE_RGBA);
      std::vector<Rgba> image_data(image.size());
      for (size_t i = 0; i < image.size(); ++i)
      {
        auto const c = image[i] / as<Real>(scene.spp);
        Rgba const rgba(c.r, c.g, c.b, 1.0);
        image_data[i] = rgba;
      }
      file.setFrameBuffer(image_data.data(), 1, scene.image_width);
      file.writePixels(as<int>(scene.image_height));
    }
    catch (std::exception const &e)
    {
      std::println(
          "failed to generate an exr picture, details:\n{}", e.what());
    }
  }

  void render()
  {
    auto const chunks = divide_image(scene.image_width, scene.image_height);
    Timer total_render_timer;
    auto const image_size
        = as<uint64_t>(scene.image_height) * as<uint64_t>(scene.image_width);
    auto const total_samples = image_size * as<uint64_t>(scene.spp);
    RenderTimer render_timer(total_samples);

    size_t iter_spp = 1;
    size_t total_spp = 0;
    size_t accumulated_spp = 0;
    auto const render_chunk = [&](size_t i)
    {
      thread_local auto thread_sampler = scene.sampler->clone();
      auto const &chunk = chunks[i];
      for (uint32_t y = chunk.min.y; y < chunk.max.y; ++y)
      {
        for (uint32_t x = chunk.min.x; x < chunk.max.x; ++x)
        {
          for (size_t s = 0; s < iter_spp; ++s)
          {
            auto const sample_index
                = as<uint64_t>(accumulated_spp + s) * image_size
                  + as<uint64_t>(y) * as<uint64_t>(scene.image_width)
                  + as<uint64_t>(x);
            global_current_sample_index = sample_index;
            thread_sampler->start_pixel_samples(sample_index);
            auto const sample_offset = as_vec2(thread_sampler->next_2D());
            auto const pixel_center = Point2f(as<float>(x), as<float>(y));
            auto const ray
                = scene.camera->camera_ray(pixel_center + sample_offset);
            auto const c = scene.integrator->Li(scene, *thread_sampler, ray);
            PT_ASSERT(is_valid_color(c));
            // TODO: if the number of samples is large, it might be worth
            // looking into using doubles or Kahan accumulation
            image[y * scene.image_width + x] += c;
          }
        }
        auto const sample_count = (chunk.max.x - chunk.min.x) * iter_spp;
        render_timer.add_completed_samples(sample_count);
      }
      if (interactive_viewer)
        interactive_viewer->update_chunk(chunk, as<uint32_t>(total_spp));
    };
    if (interactive_viewer)
    {
      auto const log_spp = std::log2(scene.spp);
      for (size_t i = 0; i <= as<size_t>(std::ceil(log_spp)); ++i)
      {
        if (i == 0)
          iter_spp = 1;
        else
          iter_spp = std::min<uint32_t>(1 << (i - 1), scene.spp);
        total_spp += iter_spp;
        interactive_viewer->wait_for_pending_updates();
        auto task = RepeatedJob::task(chunks.size(), render_chunk);
        ThreadPool::get_global_thread_pool()->add(task);
        task->execute_remaining_and_wait();
        accumulated_spp += iter_spp;
      }
    }
    else
    {
      total_spp = iter_spp = scene.spp;
      auto task = RepeatedJob::task(chunks.size(), render_chunk);
      ThreadPool::get_global_thread_pool()->add(task);
      task->execute_remaining_and_wait();
    }

    auto const render_time = total_render_timer.check();
    std::println(
        "rendering took {} at {}spp", duration_string(render_time), total_spp);
    if (options.image_output)
    {
      std::filesystem::path image_path(options.image_output.value());
      auto const extension = image_path.extension();
      if (extension == ".png")
        output_png(image_path);
      else if (extension == ".exr")
        output_exr(image_path);
      else
      {
        std::println(
            "image type '{}' is not supported, generating exr instead",
            image_path.string());
        image_path.replace_extension(".exr");
        output_exr(image_path);
      }
    }
  }

  void run()
  {
    init_scene(options.scene_file, options.scene_overrides);
    if (options.load_scene_only)
      std::exit(EXIT_SUCCESS);

    if (options.debug_start)
    {
      render_sample(options.debug_start.value());
      return;
    }

    image = std::vector<Color3f>(scene.image_width * scene.image_height);
    if (options.interactive)
    {
      interactive_viewer.emplace(image, scene.image_width, scene.image_height);
      render_task = SingleJob::task([&] { render(); });
      ThreadPool::get_global_thread_pool()->add(render_task);
      while (interactive_viewer->render_frame())
      {
      }
    }
    else
    {
      render();
    }
  }

  ProgramOptions options;
  std::vector<Color3f> image;
  std::shared_ptr<Task> render_task;
  std::optional<InteractiveViewer> interactive_viewer;

  Scene scene;
};

int main(int argc, char **argv)
{
  auto program_opts = parse_options(argc, argv);
  ThreadPool::init_global_thread_pool(program_opts.max_threads - 1);
  auto app = App(program_opts);
  app.run();
  // we don't care if all threads terminate
  std::quick_exit(EXIT_SUCCESS);
}