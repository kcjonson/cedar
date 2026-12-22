# The world camera

`cedar::Primitives::WorldCamera` (`cedar/primitives/WorldCamera.h`) is the view a
world draw is projected with: a mesh in world units goes to the GPU once, and the
vertex stage puts it on the screen under the camera of each draw.

```cpp
struct WorldCamera {
	cedar::Vec2 position{0.0F, 0.0F}; // the world point at the viewport's centre
	float		zoom = 1.0F;
	float		pixelsPerMeter = 1.0F;
	float		turn = 0.0F;		  // radians, from +x toward +y: clockwise on the screen
	cedar::Vec2 bend{0.0F, 0.0F};	  // the second-order term, per world unit
};
```

## The projection

Read a point's offset from `position`, and `bend`, as complex numbers, `x + iy`:

```
offset = point - position
screen = viewport / 2 + zoom * pixelsPerMeter * e^(i turn) * (offset + bend * offset^2)
```

- **The turn** is about `position`, which stays at the viewport's centre. It runs the
  way `InstanceData::rotation` does: at a quarter turn the world's +x points down the
  screen.
- **The bend** goes first, so it is in the world's own axes and doesn't change with the
  turn. It moves a point by its distance from the camera squared, and leaves the
  camera's own point, and the scale and direction right round it, alone.
- **Size is `zoom`'s.** Neither term holds a scale. What is drawn a little larger or
  smaller than its neighbour takes a `zoom` of its own.

Every field is finite, and `turn` within plus or minus pi: a float holds a larger angle
more coarsely, so one that adds up over time is brought back into that range by the caller.

Both terms are zero unless set, and then every step gives back what it was given: a point is
its offset, scaled, to the bit. A draw with neither pays a few vertex instructions, no
branch and nothing a pixel.

## Two sheets in one view

A curved surface drawn flat can need more than one flat sheet, each with axes of its
own, and a view near where two meet shows both. Each sheet's meshes stay in its own
coordinates and are drawn with a camera of its own.

Take the sheet the view is centred on as it is. For the other, let `f` be the map from
it to the first, `z` the camera's point on it, and `f'` and `f''` the map's derivatives
there. When `f` is conformal (it keeps shapes, as a Mercator or a stereographic map
does) and both sheets' axes have the same handedness, a derivative is a complex number, and
the other sheet's camera is:

| field | value |
|---|---|
| `position` | `z` |
| `zoom` | the first camera's, times `abs(f'(z))` |
| `turn` | the first camera's, plus `arg(f'(z))` |
| `bend` | `f''(z) / (2 f'(z))` |

A map between axes of opposite handedness is a mirror image: it has no complex derivative,
and no camera here draws it. Flip one sheet's y first.

`z` is the view's centre on the other sheet even where that sheet has nothing drawn, or
stops short of it.

What is left out is the third order, `abs(f''' / (6 f')) * distance^3`. With `L` the
length over which the map turns by a radian, `bend` is `1 / (2L)` long and that is
`distance^3 / (6 L^2)` for a map that is an exponential and twice it for one that is a
logarithm: 1 mm and 2 mm at 1,100 m where `L` is 459 km. Without the bend it is
`distance^2 / (2L)`, 1.3 m. Floats add a few tenths of a millimetre at that distance,
`turn` itself among them, which holds an angle near pi to about 1e-7.

The form is for `abs(bend) * distance` well under a half, where it is one to one. At a
half it folds over.

**The bend moves vertices, not the edges between them.** An edge `length` long stays
straight where the exact one bows by `abs(bend) * length^2 / 4`, so a mesh of long
triangles is split until that is too small to see. Both sheets' edges where they meet
want it alike, or one sheet laid a little way under the other.

## Where it applies

Every draw through a `WorldCamera`, by one function, `worldToScreen` in
`shaders/includes/instancing.glsl`:

- `Primitives::drawInstanced`, after each instance's own transform and the vertex hooks;
- the caller's vertex arrays between `beginBakedPass` and `endBakedPass`;
- a mask's mesh layers, `MaskImage::mesh`, and mesh elements, `MaskElement::mesh`
  ([masks.md](masks.md)). A mesh and a mask of it under the same camera cover the same
  pixels, so a mask is given the camera of what it masks.

Nothing else reads it. Rects, lines, polygons, text, images and a mask's rect and polygon
layers are placed by the current transform, on the screen, and are drawn as they were.
So are what those have of their own that is measured on the screen, line widths and soft
edges. A width in a mesh is in world units: the turn keeps it, and the bend changes it by
`2 * abs(bend) * distance` of itself at most.

A caller works out for itself what else depends on where a point lands. What is in view
is a turned window, whose corners are the viewport's taken back through the turn, and
the renderer culls nothing.

## What should stay upright

A turn turns everything drawn through the camera, as if the ground were a picture. What
should stand up the screen, or be lit from one side of it, is the caller's to turn back:

- **An instance** whose mesh has its foot at the mesh's origin: subtract `turn` from
  `InstanceData::rotation`. The foot is placed by the camera and the mesh stands
  upright on it. Under a bend the ground at `offset` is also turned by
  `arg(1 + 2 * bend * offset)` and sized by `abs(1 + 2 * bend * offset)`; subtract the
  one and divide by the other to take those out too.
- **A mesh of many things**, each with its own foot, in the caller's own vertex arrays: give
  each vertex its foot, below.
- **Order.** Things sorted by how far down the screen they stand sort by the world's y
  only at no turn.
- **A vertex hook** that moves things up the screen, or along it, works out those
  directions from the turn ([shader-hooks.md](shader-hooks.md), "World positions and the
  camera").

### A mesh of many things

`beginBakedPass(camera, BakedVertices::Upright)` draws vertices that each stand on a base
point. The base goes through the camera as any world point does, and the vertex's offset
from it is only scaled, by `zoom * pixelsPerMeter`: not turned, bent, or sized by the bend.
One mesh is right at every turn.

The array's attribute 0 is still the vertex's position in the world, as if there were no
turn. Attribute 14, a `vec2`, is its offset from the base, `position - base` in world
units, in whatever format the caller stores it. Two halves are 4 bytes:

```cpp
glEnableVertexAttribArray(14);
glVertexAttribPointer(14, 2, GL_HALF_FLOAT, GL_FALSE, stride, offset); // glm::packHalf2x16(position - base)
```

The attribute's rounding shows only as far as the view is turned: an error `e` in it
moves the vertex by `2 * sin(turn / 2) * e`, twice `e` at a half turn and nothing at none.
Halves round a component below 1 unit by up to 0.00024 and one below 4 by up to 0.001, so
a vertex is out by 0.0007 and 0.0028 units at the worst turn.

With no turn and no bend the pixels are those of the same mesh drawn `Flat`, to the bit,
whatever the offsets hold.

Every array drawn in an `Upright` pass has attribute 14 enabled. One without it reads GL's
current value there, which is undefined once an array that had it has been drawn, and
cedar can't check: the draws are the caller's. A vertex that should turn with the ground
carries a zero offset and is placed as `Flat` places it, so one mesh can hold both. Draw an
array that has no offsets in a `Flat` pass, which never reads the attribute; such an
array is as large and runs the same steps as before.

A mask's mesh layers and elements have no base points. They draw uploaded meshes as
instances, one a mesh, and what they mask with is ground; a mask of upright things would
need them.
