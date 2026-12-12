# Edge coverage for instanced meshes

A mesh drawn with `Primitives::drawInstanced` is triangles, and nothing is
multisampled, so a triangle's edge is hard: a pixel is the mesh's or it isn't,
by its centre, and a slanted edge steps. Fading the edge over a ring of
triangles with the vertices' alpha softens it by a width fixed in mesh units,
which is a pixel at one zoom and a blur closer in.

An edge strip tells the renderer where the edge is instead, and the fragment
stage works out how much of each pixel it covers. The edge is one device pixel
soft at any camera zoom, instance scale, pixel ratio and render target, from
one upload.

## Edge sides

`cedar::TessellatedMesh::edgeSides` (`cedar/vector/Types.h`) holds a float per
vertex, parallel to `vertices`: which side of the shape's edge the vertex is
on.

| value | where the vertex is |
|---|---|
| 0 | in the shape, or on the inner side of an edge strip |
| 1 | on the outer side of an edge strip |

The edge is where the value, interpolated across a triangle, passes one half.
A vertex past the end of `edgeSides` is 0, so a mesh with none has no edge
anywhere and draws exactly as its triangles fall: every pixel's coverage is 1
exactly, so the mesh's colours reach the target unchanged to the bit.

## Building a strip

A strip is a band of triangles laid along the outline, straddling it: its inner
side half its width inside the outline, its outer side half its width outside,
the outline down its middle.

- The solid part of the shape stops at the strip's inner side. A solid that
  ran on to the outline would draw under the strip's inner half twice, which a
  translucent mesh shows as a denser band.
- The strip's vertices carry the shape's own colour and alpha on both sides.
  Coverage does the fading; an outer side at alpha 0 fades twice.
- The strip's inner vertices can be the solid's own. 0 means the same thing in
  both, so nothing is duplicated.
- At a corner both sides stand on the corner's bisector, a mitre, so the lines
  of 0 and 1 stay parallel along each run and the edge meets itself at the
  corner. A sharp corner's outer side is cut short as a stroke's join is, with
  one more vertex at 1.
- The width is at least one device pixel at the farthest zoom the mesh is drawn
  at. Wider costs only the strip's area in fill: the edge stays one pixel on
  screen. It must stay under the shape's narrowest part, or the inner side
  crosses itself.
- Strips go on the outline of the whole shape. Where two pieces abut, a strip
  on each would leave both half covering the pixels along the join, and what
  is under them shows through.

One straight edge from `from` to `to`, the shape on its left, a strip `width`
wide, `inward` the unit normal into the shape:

```cpp
const cedar::Vec2 half = inward * (width * 0.5F);
mesh.vertices.insert(mesh.vertices.end(), {from + half, to + half, to - half, from - half});
mesh.colors.insert(mesh.colors.end(), 4, shapeColour);
mesh.edgeSides.resize(mesh.vertices.size() - 4, 0.0F); // the vertices before these have none
mesh.edgeSides.insert(mesh.edgeSides.end(), {0.0F, 0.0F, 1.0F, 1.0F});
// two triangles over the four, as any quad's
```

`edgeSides` counts from the mesh's first vertex, and what appends to a mesh
(`appendShapeMesh`, a caller's own inserts) grows `vertices` and leaves it
alone. Sides for vertices added after an append go at those vertices' own
indices: resize `edgeSides` to the vertex count first, as above, or set every
side once the mesh is whole. Pushed onto a shorter `edgeSides` they land on
earlier vertices. `Tessellator::Tessellate` clears the mesh it fills, sides
included.

`Primitives::uploadInstancedMesh` and `drawInstanced` take the mesh as they
take any other, and an `IndexRange` draws part of it as it does any mesh's.

## What a pixel gets

With `side` the interpolated edge side at the pixel and `slope` the length of
its screen-space gradient, how far it moves in one device pixel, which is one
over the strip's width on screen:

```glsl
coverage = clamp(0.5 - (side - 0.5) / clamp(slope, 1e-6, 1.0), 0.0, 1.0);
```

- **A strip a pixel wide or more.** `(side - 0.5) / slope` is the pixel
  centre's distance from the edge in pixels, so coverage runs from 1 half a
  pixel inside the edge to 0 half a pixel outside it, whatever the strip's
  width. That linear ramp is the area of the pixel a straight edge leaves
  covered, for an edge along the pixel grid, and within a few percent of it at
  any angle. The gradient's length is used, not the sum of its parts, so a
  diagonal edge is as sharp as an upright one.
- **A strip under a pixel wide.** The slope is capped at 1, and coverage is
  then `1 - side`: the strip's own ramp, 1 on its inner side to 0 on its outer.
  A pixel whose centre lands in the strip is partly covered, its neighbours take
  the solid or nothing, and the edge reads as hard as a mesh's without edge
  sides. No pixel inside the solid is thinned and none past the strip's outer
  side is touched.
- **A side that stands still.** Where every corner of a triangle holds the same
  value the slope is 0, and the floor keeps the division defined: the triangle
  is covered below one half and empty above. A mesh with no edge sides holds 0
  everywhere, which is coverage 1 exactly.
- **A corner.** A fragment in a strip knows its own edge alone, so at a mitred
  corner a pixel takes the share the nearer edge's half plane would leave it,
  which the other edge then cuts. A convex corner draws fuller than it is over
  the pixels that hold its tip, never thinner. At 90 degrees one pixel is off
  by up to a quarter of its coverage, and a pixel out from the tip the edge is
  as true as a straight one. At 30 degrees the tip's pixel is off by up to
  0.43, at most two pixels by more than a quarter and three by more than a
  tenth, and the edge is true from two pixels out. The strip's width on screen
  changes none of it; `EdgeCoverage.test.cpp` holds the bounds. They are for a
  convex corner with both sides mitred, which is what the test draws: it
  measures no reflex corner, and none whose outer side is cut short.

The coverage multiplies the fragment's alpha, after the vertex colour, the
instance's tint and `setBakedAlpha`, and the colour is premultiplied by the
result, so a translucent mesh keeps its alpha under the edge and no pixel on
the ramp is darker or brighter than its share of the one colour. A pixel the
edge leaves empty is dropped.

## Where it applies

- **Instanced draws only.** The baked pass (`beginBakedPass`, the caller's own
  vertex arrays) reads no edge side and draws hard edges. Batched shapes have
  their own edge: `drawPolygon`, and `drawTriangles` with `antiAlias`, lay a
  ring one device pixel wide round the fill each time they are drawn.
- **Hooks.** The vertex hooks move positions and nothing else. A vertex keeps
  its edge side wherever a hook puts it, and the slope is measured on screen,
  after the hooks, so a strip a hook slides, stretches or shears still draws
  its edge one pixel soft down its middle ([shader-hooks.md](shader-hooks.md),
  "Hook points").
- **Masks.** A mesh layer covers the pixels its mesh's edge covers at all, so
  it ends within a pixel of the edge, not at the strip's outer side. A mesh
  element's value is scaled by the coverage ([masks.md](masks.md)).

## The vertex

`cedar::InstancedMeshVertex` (`cedar/backend/Backend.h`), 28 bytes, built at
upload from the mesh and written nowhere else:

| field | type | bytes | attribute |
|---|---|---|---|
| position, in mesh space | f32 x2 | 8 | 0, `a_position` |
| colour, straight alpha | f32 x4 | 16 | 2, `a_color` |
| edge side | f32 | 4 | 13, `a_edgeSide` |

The vertex stage hands the edge side to the fragment stage in `v_local.x`,
which nothing else on the instanced path reads, so the edge side takes no
varying of its own. `v_local`'s derivatives are taken for the other modes
already, before any branch, and the coverage reuses them. On the baked path
`v_local` is 0, no edge, and the shared fragment branch gives coverage 1.

Salal's sandbox has a `mesh_edge` scene: one bar from half its size to 16 times
it with edge sides, with none, and with its strip faded by vertex alpha.
