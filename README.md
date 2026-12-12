# Cedar

A 2D renderer in C++20 over OpenGL 3.3 core: rects with borders, gradients,
shadows and CSS masks, lines, polygons, arcs, images, SDF text, tessellated
vector art, clipping and transforms, batched into as few draw calls as the
state allows. It does not own a window or a loop. The host makes a GL context
current, hands cedar a backend, and decides when a frame is drawn.

Named after *Thuja plicata*, western redcedar.

It was split out of [salal](https://github.com/kcjonson/salal), a game engine,
so that projects that aren't games can draw with it. Salal and
[sitka](https://github.com/kcjonson/sitka), the component library built on it,
are its first consumers.

## Shape

```
libs/
  core/       cedar::core       math types, colour, rect, styles, UTF-8, the log, resource paths. No GL
  renderer/   cedar::renderer   Primitives, the batcher, fonts, vector/SVG, render targets, the backend seam
```

Headers are under `cedar/` (`#include <cedar/primitives/Primitives.h>`) and
everything is in namespace `cedar`. GL stays behind `cedar/backend/`: no public
header outside `cedar/backend/gl/` reaches a GL header, which the configure
step checks.

```
Primitives      immediate-mode: drawRect, drawText, drawCircle
BatchRenderer   command buffer: accumulate, sort by state, flush
Backend         OpenGL 3.3 core via GLEW, or the null backend for headless tests
```

## Using it

```cmake
include(FetchContent)
FetchContent_Declare(cedar GIT_REPOSITORY https://github.com/kcjonson/cedar.git GIT_TAG <tag>)
FetchContent_MakeAvailable(cedar)

target_link_libraries(my_tool PRIVATE cedar::renderer)
cedar_base_shader(my_tool)   # assembles the base shader into my_tool, as BaseShader.h
```

```cpp
#include "BaseShader.h"
#include <cedar/CoordinateSystem/CoordinateSystem.h>
#include <cedar/backend/gl/GLBackend.h>
#include <cedar/primitives/Primitives.h>

// with the host's GL 3.3 core context current
cedar::CoordinateSystem coordinates;
coordinates.setViewport({.logicalWidth = 800, .logicalHeight = 600, .framebufferWidth = 1600, .framebufferHeight = 1200});
cedar::Primitives::init(cedar::backend::GLBackend::create(), base_shader::source());
cedar::Primitives::setCoordinateSystem(&coordinates);
cedar::Primitives::setViewport(1600, 1200);

// whenever the host wants a frame
cedar::Primitives::beginFrame();
cedar::Primitives::clear(cedar::Color(0.1F, 0.1F, 0.12F, 1.0F));
cedar::Primitives::drawRect({
    .bounds = {20, 20, 200, 80},
    .style = {.fill = cedar::Color::white(), .border = cedar::BorderStyle{.width = 1, .cornerRadius = 8}},
});
cedar::Primitives::endFrame();
// the host presents
```

Text needs a font: cedar ships none. The host hands `FontRenderer::Initialize`
its atlases, each a PNG and the JSON msdf-atlas-gen wrote with it.

The consumer's vcpkg manifest lists what cedar links: `opengl`, `glew`, `glm`,
`nlohmann-json`, `stb`, `nanosvg`, and `glslang` with its `tools` feature as a
host dependency, whose `glslangValidator` checks the base shader at build time.

## Docs

- [docs/renderer-boundary.md](docs/renderer-boundary.md): the backend
  boundary, the handles, and what a backend implements
- [docs/shader-hooks.md](docs/shader-hooks.md): how a consumer adds vertex code
  and per-pixel fills to the one program at build time
- [docs/masks.md](docs/masks.md): CSS `mask` and `mask-composite` on a rect
- [docs/edge-coverage.md](docs/edge-coverage.md): an instanced mesh's edge
  strips, which draw its edge one device pixel soft at any zoom

These were written in salal and still read from there in places: a "game" is
any consumer, and links into salal's architecture and decision records point at
that repo.

## Build

CMake 3.25+ with vcpkg (`VCPKG_ROOT` set), Ninja, ccache.

```
cmake --preset default -DCMAKE_BUILD_TYPE=Debug     # or: cmake --preset windows
cmake --build --preset default
ctest --test-dir build -C Debug
```

## What's known to be unfinished

- State is process-global: one `Primitives` per process, so one renderer and
  one context. An explicit context object is the intended direction.
- Some game concepts are still in the draw API and the uniform block every
  backend implements: `WorldCamera`, the tile atlas, the baked pass,
  `pixelsPerMeter`.
- The log in `cedar::core` still carries the engine's categories (`Engine`,
  `UI`, `Game`).
- Text draws from prebuilt MSDF atlases. There is no runtime glyph
  rasterisation, font fallback or shaping.

## License

Copyright (c) 2025-2026 Kevin Jonson. All rights reserved.

Licensed under the [PolyForm Noncommercial License 1.0.0](LICENSE). You may use, modify, and distribute this software for non-commercial purposes only. Attribution is required.

For commercial licensing inquiries, please contact the maintainer.
