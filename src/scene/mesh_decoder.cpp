#include "mesh_decoder.hpp"

#include <cstring>
#include <fstream>
#include <iterator>
#include <spanstream>
#include <fast_obj.h>
#include <zstd.h>

#include "tinyply.h"

#include "scene.hpp"

namespace
{

template <ModifiableArray A>
A aggregate_from_c_array(ComponentT<A> *c_arr)
{
  A res;
  for (size_t i = 0; i < A::SIZE; ++i)
    res[i] = c_arr[i];
  return res;
}

// from:
// https://stackoverflow.com/questions/35985960/c-why-is-boosthash-combine-the-best-way-to-combine-hash-values
size_t hash_combine(size_t acc, fastObjUInt x)
{
  std::hash<fastObjUInt> hasher;
  acc ^= hasher(x) + 0x9e3779b9 + (acc << 6) + (acc >> 2);
  return acc;
}

std::vector<char> read_bytes(std::filesystem::path const &file_path)
{
  std::ifstream file(file_path, std::ios::binary);
  if (!file.is_open())
    throw SceneParseException("failed to open file {}", file_path.string());
  std::vector<char> result;
  std::ranges::copy(std::istreambuf_iterator{ file },
      std::istreambuf_iterator<char>{}, std::back_inserter(result));
  return result;
}

void decompress_if_necessary(std::vector<char> &bytes, std::string_view path)
{
  auto const decompressed_size
      = ZSTD_getFrameContentSize(bytes.data(), bytes.size());
  if (decompressed_size == ZSTD_CONTENTSIZE_ERROR)
    return;
  // TODO: support this
  if (decompressed_size == ZSTD_CONTENTSIZE_UNKNOWN)
    PT_FATAL("streaming decompression not supported yet");
  std::vector<char> decompressed(decompressed_size);
  auto const result = ZSTD_decompress(
      decompressed.data(), decompressed_size, bytes.data(), bytes.size());
  if (ZSTD_isError(result))
  {
    throw SceneParseException("failed to decompress file '{}' ({})", path,
        ZSTD_getErrorName(result));
  }
  bytes.swap(decompressed);
}

class FastObjFileReader
{
public:
  FastObjFileReader(std::filesystem::path const &file_path)
      : path(file_path.string()), bytes(read_bytes(file_path)), bytes_read(0)
  {
    decompress_if_necessary(bytes, path);
  }

  unsigned long size() const
  {
    return as<unsigned long>(bytes.size());
  }

  size_t read(void *dst, size_t bytes_to_read)
  {
    bytes_to_read = std::min(bytes_to_read, bytes.size() - bytes_read);
    memcpy(dst, bytes.data() + bytes_read, bytes_to_read);
    bytes_read += bytes_to_read;
    return bytes_to_read;
  }

  std::string path;

private:
  std::vector<char> bytes;
  size_t bytes_read;
};

// ensures the requested properties are scalar and float 32
std::shared_ptr<tinyply::PlyData> request_vertex_props(
    tinyply::PlyFile &ply_file,
    std::span<tinyply::PlyProperty const> properties,
    std::vector<std::string> requested)
{
  size_t req_idx = 0;
  for (auto const &prop : properties)
  {
    if (req_idx < requested.size() && requested[req_idx] == prop.name)
    {
      if (prop.isList || prop.propertyType != tinyply::Type::FLOAT32)
      {
        throw SceneParseException(
            "expected scalar 32bit float for property {}", prop.name);
      }
      ++req_idx;
    }
  }
  if (req_idx != requested.size())
    return nullptr;
  return ply_file.request_properties_from_element("vertex", requested);
}

}

template <>
struct std::hash<fastObjIndex>
{
  size_t operator()(fastObjIndex const &idx) const noexcept
  {
    auto const h1 = hash_combine(0, idx.p);
    auto const h2 = hash_combine(h1, idx.t);
    return hash_combine(h2, idx.n);
  }
};

// doesn't compile in anonymous namespace
static bool operator==(fastObjIndex const &a, fastObjIndex const &b)
{
  return a.p == b.p && a.t == b.t && a.n == b.n;
}

TriangleMesh read_obj_mesh(std::filesystem::path const &path,
    std::optional<Transform3D> const &transform)
{
  fastObjCallbacks callbacks;
  FastObjFileReader file_reader(path);
  callbacks.file_open = [](char const *path, void *reader) -> void *
  {
    if (static_cast<FastObjFileReader const *>(reader)->path != path)
      throw SceneParseException("mtl files are not supported");
    // just a placeholder non-null pointer, its never going to be used
    return reader;
  };
  callbacks.file_close = [](void *, void *) {};
  callbacks.file_read = [](void *, void *dst, size_t bytes, void *reader)
  { return static_cast<FastObjFileReader *>(reader)->read(dst, bytes); };
  callbacks.file_size = [](void *, void *reader)
  { return static_cast<FastObjFileReader const *>(reader)->size(); };

  auto const mesh = fast_obj_read_with_callbacks(
      file_reader.path.c_str(), &callbacks, &file_reader);
  if (!mesh)
    throw SceneParseException("failed to parse obj file '{}'", path.string());

  auto const normal_transform = transform.transform(
      [](Transform3D const &t) { return t.normal_transform(); });

  std::unordered_map<fastObjIndex, uint32_t> index_map;
  index_map.reserve(mesh->index_count);
  uint32_t last_index = 0;
  std::vector<Point3f> positions;
  positions.reserve(mesh->position_count);
  std::vector<Normal3f> normals;
  normals.reserve(mesh->normal_count);
  std::vector<Point2f> uvs;
  normals.reserve(mesh->texcoord_count);
  std::vector<uint32_t> indices;
  indices.reserve(mesh->index_count);

  for (size_t i = 0; i < mesh->index_count; ++i)
  {
    auto const idx = mesh->indices[i];
    auto const it = index_map.find(idx);
    if (it == index_map.end())
    {
      PT_ASSERT(idx.p < mesh->position_count);
      auto pos = aggregate_from_c_array<Point3f>(mesh->positions + idx.p * 3);
      if (transform)
        pos = transform.value() * pos;
      positions.push_back(pos);
      if (idx.n != 0)
      {
        PT_ASSERT(idx.n < mesh->normal_count);
        auto normal
            = aggregate_from_c_array<Normal3f>(mesh->normals + idx.n * 3);
        if (normal_transform)
          normal = normal * normal_transform.value();
        normals.push_back(normal);
      }
      if (idx.t != 0)
      {
        PT_ASSERT(idx.t < mesh->texcoord_count);
        auto const uv
            = aggregate_from_c_array<Point2f>(mesh->texcoords + idx.t * 2);
        uvs.push_back(uv);
      }
      indices.push_back(last_index);
      index_map.insert({ idx, last_index });
      ++last_index;
    }
    else
    {
      indices.push_back(it->second);
    }
  }

  fast_obj_destroy(mesh);

  return TriangleMesh(std::move(indices), std::move(positions),
      std::move(normals), std::move(uvs));
}

TriangleMesh read_ply_mesh(std::filesystem::path const &path,
    std::optional<Transform3D> const &transform)
{
  auto bytes = read_bytes(path);
  auto const path_str = path.string();
  decompress_if_necessary(bytes, path_str);
  try
  {
    std::ispanstream byte_stream(bytes);
    tinyply::PlyFile ply_file;
    ply_file.parse_header(byte_stream);
    auto const elements = ply_file.get_elements();

    auto const vertex_element = std::ranges::find_if(elements,
        [](tinyply::PlyElement const &e) { return e.name == "vertex"; });
    if (vertex_element == elements.end())
      throw SceneParseException("missing vertex element");

    auto const positions_data = request_vertex_props(
        ply_file, vertex_element->properties, { "x", "y", "z" });
    if (!positions_data)
      throw SceneParseException("invalid vertex positions");

    auto const normals_data = request_vertex_props(
        ply_file, vertex_element->properties, { "nx", "ny", "nz" });

    auto const uv_data = request_vertex_props(
        ply_file, vertex_element->properties, { "s", "t" });

    auto constexpr INDICES_PER_FACE = 3;
    auto const face_element = std::ranges::find_if(elements,
        [](tinyply::PlyElement const &e) { return e.name == "face"; });
    if (face_element == elements.end())
      throw SceneParseException("missing face element");
    auto const faces_data = ply_file.request_properties_from_element(
        "face", { "vertex_indices" }, INDICES_PER_FACE);

    ply_file.read(byte_stream);

    std::vector<Point3f> positions(positions_data->count);
    memcpy(positions.data(), positions_data->buffer.get_const(),
        positions_data->buffer.size_bytes());
    if (transform)
    {
      for (auto &p : positions)
        p = transform.value() * p;
    }

    std::vector<Normal3f> normals;
    if (normals_data)
    {
      normals = std::vector<Normal3f>(normals_data->count);
      memcpy(normals.data(), normals_data->buffer.get_const(),
          normals_data->buffer.size_bytes());
      if (transform)
      {
        auto const normal_transform = transform->normal_transform();
        for (auto &n : normals)
          n = n * normal_transform;
      }
    }

    std::vector<Point2f> uvs;
    if (uv_data)
    {
      uvs = std::vector<Point2f>(uv_data->count);
      memcpy(uvs.data(), uv_data->buffer.get_const(),
          uv_data->buffer.size_bytes());
    }

    // TODO: support indices which are not u32
    auto constexpr BYTES_PER_FACE = INDICES_PER_FACE * sizeof(uint32_t);
    auto const index_bytes = faces_data->count * BYTES_PER_FACE;
    if (faces_data->buffer.size_bytes() != index_bytes)
      throw SceneParseException("unexpected vertex_indices buffer size");
    if (faces_data->count == 0)
      throw SceneParseException("mesh contains 0 triangles");

    std::vector<uint32_t> indices(faces_data->count * INDICES_PER_FACE);
    std::memcpy(indices.data(), faces_data->buffer.get_const(), index_bytes);

    // TODO: read uvs
    return TriangleMesh(
        std::move(indices), std::move(positions), std::move(normals), {});
  }
  catch (std::exception const &e)
  {
    throw SceneParseException(
        "failed to parse ply file at '{}' ({})", path_str, e.what());
  }
}
