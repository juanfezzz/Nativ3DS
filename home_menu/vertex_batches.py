"""Vertex shading eight vertices at a time (runtime_files/shader_batch.h): one by one, a 3D scene took 12-15 ms a
picture, and a game that draws at 30 (Majora's Mask 3D) missed a screen refresh in many. HOME_VERTEX_CHECK=1 does each
both ways and says whether any bit differs; HOME_ONE_VERTEX=1 goes one by one. Small draws too (from 4 vertices): on a
phone the HOME Menu, all small pictures and letters, spent more on those one by one than on the big ones."""
from pathlib import Path


def vertex_batches(edit):
    (edit.src / "video" / "shader_batch.h").write_text(
        (Path(__file__).parent / "runtime_files" / "shader_batch.h").read_text(encoding="utf-8"), encoding="utf-8")
    edit("video/internal.h",
         ("// Vertex shader program and uniforms\nstruct ShaderSetup {",
          """// a register of eight vertices
struct Lanes {
    typedef float V __attribute__((vector_size(32)));
    V v[4];
};

// Vertex shader program and uniforms
struct ShaderSetup {"""),
         ("void run_shader(const ShaderSetup &s, uint32_t entry,",
          """// the same for eight vertices; false: they branch differently (or this PC can't), so they go one by one
bool run_shader_batch(const ShaderSetup &s, uint32_t entry, const Lanes in[16], Lanes out[16]);
void run_shader(const ShaderSetup &s, uint32_t entry,"""))
    edit("video/shader.cpp",
         ("} // namespace\n\nuint32_t shader_version = 1;",
          """#if defined(__x86_64__)
#pragma clang attribute push(__attribute__((target("avx2"))), apply_to = function)
#include "shader_batch.h"
#pragma clang attribute pop
#elif defined(__aarch64__)
#include "shader_batch.h"
#endif
} // namespace

bool run_shader_batch(const ShaderSetup &s, uint32_t entry, const Lanes in[16], Lanes out[16]) {
#if defined(__x86_64__)
    static const bool can = __builtin_cpu_supports("avx2");
    return can && batch_program(s, entry, in, out);
#elif defined(__aarch64__)
    return batch_program(s, entry, in, out);
#else
    return false;
#endif
}

uint32_t shader_version = 1;"""))
    edit("video/pica.cpp",
         ("// Widescreen: whether a draw fills the screen can only be told",
          """// `count` (up to 8) vertices at once; false: not possible
bool shade_batch(const VertexLoader &loader, const uint32_t *indices, size_t count, const OutputMap &map, Vertex *to) {
    static const bool one_by_one = std::getenv("HOME_ONE_VERTEX") != nullptr;
    if (one_by_one || count < 3) return false;
    alignas(32) Lanes in[16] = {}, out[16] = {};
    const uint32_t inputs = (regs[VS_INPUT_CONFIG] & 0xF) + 1;
    const uint64_t input_map = regs[VS_INPUT_MAP_LO] | (uint64_t(regs[VS_INPUT_MAP_HI]) << 32);
    Vec4 attrs[16] = {};
    for (size_t k = 0; k < 8; k++) {
        if (k < count) loader.read(indices[k], attrs); // the rest repeat the last one
        for (uint32_t i = 0; i < inputs; i++) {
            float(*lanes)[8] = reinterpret_cast<float(*)[8]>(in[(input_map >> (4 * i)) & 0xF].v);
            for (int c = 0; c < 4; c++) lanes[c][k] = attrs[i][c];
        }
    }
    if (!run_shader_batch(vs, regs[VS_ENTRY] & 0xFFFF, in, out)) return false;
    for (size_t k = 0; k < count; k++) to[k] = Vertex{};
    for (int r = 0; r < 16; r++) {
        const float(*lanes)[8] = reinterpret_cast<const float(*)[8]>(out[r].v);
        for (int c = 0; c < 4; c++)
            if (const int to_c = map.semantic[r][c]; to_c >= 0)
                for (size_t k = 0; k < count; k++) to[k].a[to_c] = lanes[c][k];
    }
    for (size_t k = 0; k < count; k++)
        for (int c = 0; c < 4; c++) to[k].a[COLOR + c] = std::fmin(std::fabs(to[k].a[COLOR + c]), 1.0f);
    static const bool check = std::getenv("HOME_VERTEX_CHECK") != nullptr;
    if (check) {
        static std::atomic<uint64_t> done{0}, wrong{0};
        for (size_t k = 0; k < count; k++) {
            loader.read(indices[k], attrs);
            const Vertex v = shade(attrs, map);
            for (int c = 0; c < int(SEMANTIC_COUNT); c++) {
                const float x = v.a[c], y = to[k].a[c];
                if (!std::memcmp(&x, &y, 4) || (std::isnan(x) && std::isnan(y))) continue;
                if (wrong++ < 20) LOG("vertex check: shader %#x, output %d: %.9g, eight at a time %.9g", regs[VS_ENTRY] & 0xFFFF, c, x, y);
                break;
            }
            if (++done % 2000000 == 0) LOG("vertex check: %llu vertices, %llu wrong", (unsigned long long)done, (unsigned long long)wrong);
        }
    }
    return true;
}

// Widescreen: whether a draw fills the screen can only be told"""),
         ("            for (size_t k = begin; k < end; k++) {\n                loader.read(unique[k], attrs);",
          "            for (; begin + 8 <= end || end == unique.size(); begin += 8) // (a slice is 8 vertices)\n"
          "                if (begin >= end || !shade_batch(loader, &unique[begin], std::min<size_t>(8, end - begin), map, &shaded[begin])) break;\n"
          "            for (size_t k = begin; k < end; k++) {\n                loader.read(unique[k], attrs);"),
         ("    } else if (n >= 32) {\n", "    } else if (n >= 4) {\n"),
         ("        if (!shaded.empty()) w = shaded.back().a[POS + 3];\n",
          "        if (!shaded.empty()) w = (n >= 32 ? shaded.back() : shaded[size_t(slot[index_at(n - 1)])]).a[POS + 3];\n"))


def phone_processor(edit):
    """Android: a phone's cores stay at a third of their speed unless it is told that the work comes late (its
    performance hints, home_menu/android/shaders.cpp), and the vertex threads waited for more work spinning, which cost
    as much as the vertices. HOME_NO_HINTS=1: without the hints."""
    edit("video/pica.cpp",
         ("// A pool of threads for parallel vertex shading:",
          """#ifdef __ANDROID__
} // namespace
} // namespace pica
void home_work_done(int64_t ns, const int *others, int count); // home_menu/android/shaders.cpp
int home_thread_id();
namespace pica {
namespace {
constexpr size_t WORTH_SHARING = 32;
constexpr int SPIN_US = 30;
#else
constexpr size_t WORTH_SHARING = 16;
constexpr int SPIN_US = 150;
#endif

// A pool of threads for parallel vertex shading:"""),
         ("        if (lanes == 1 || count < 16) return fn(0, count);\n", "        if (lanes == 1 || count < WORTH_SHARING) return fn(0, count);\n"),
         (': 150;\n', ': SPIN_US;\n'),
         ("    void loop(int) {\n",
          """public:
    std::atomic<int> ids[4] = {}; // the threads', for Android

private:
    void loop(int lane) {
#ifdef __ANDROID__
        ids[lane] = home_thread_id();
#endif
"""),
         ("    time_raster += raster;\n",
          """    time_raster += raster;
#ifdef __ANDROID__
    int others[3], count = 0;
    for (int i = 1; i < 4; i++)
        if (const int id = workers().ids[i]) others[count++] = id;
    home_work_done(commands + raster, others, count);
#endif
"""))
