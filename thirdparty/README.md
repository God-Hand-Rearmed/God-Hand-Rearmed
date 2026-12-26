# thirdparty/

| folder | what | from | license |
|---|---|---|---|
| `bc/` | `TextureDecompress.{h,cpp}`: the BC1 / BC2 / BC3 / BC7 decoders of texture packs' DDS files (`src/kamite/render/textures/replacements.cpp`) | [PCSX2/pcsx2](https://github.com/PCSX2/pcsx2) `common/` at `2954ebe` (2026-10-11), unmodified; Matthäus G. Chajdas and Benjamin Dobell's | MIT (in the file) |
| `khronos/` | the OpenGL ES 3 headers of the renderer's compatibility back end (`src/kamite/render/gpu/gpu_gles.cpp`) | the Khronos registry | MIT / Apache-2.0 (in the files) |
| `minicoro/` | `minicoro.h`, stackful coroutines: the fibers natives that call guest code run on (`src/kamite/game/guest_call.cpp`) | [edubart/minicoro](https://github.com/edubart/minicoro) commit `02dad0f` (2024-12-07), unmodified | Unlicense or MIT-0 (`minicoro/LICENSE`) |
| `sse2neon/` | `sse2neon.h`: the x86 SSE intrinsics as ARM NEON, for the ARM64 (Android) build; `x86/` holds one-line `<immintrin.h>`-style headers that include it, put first on the include path there (top-level `CMakeLists.txt`) | [DLTcollab/sse2neon](https://github.com/DLTcollab/sse2neon) tag `v1.9.1`, unmodified | MIT (`sse2neon/LICENSE`) |
| `xxhash/` | `xxhash.h` 0.8.3: XXH3, the hash in PCSX2-format texture pack names, and our own digests | [Cyan4973/xxHash](https://github.com/Cyan4973/xxHash), unmodified | BSD-2-Clause (in the file) |

Libraries fetched at configure time (raylib, SDL3, Dear ImGui, shaderc, stb_image, libavif...) are named where they are
fetched: `runtime/ps2xRuntime/CMakeLists.txt`, `src/CMakeLists.txt`, `src/kamite/render/gpu/shaderc/`; their licenses are in
`docs/licenses/`.
