#pragma once

#include "cedar/math/Types.h"

#include <cstdint>

namespace cedar::Primitives { // NOLINT(readability-identifier-naming)

	// The view a world draw is projected with (instanced, baked, and a mask's meshes):
	// world units to screen pixels, centred on the viewport (docs/world-camera.md).
	// With the point's offset from `position` and `bend` read as complex numbers,
	// x + iy, and e^(i turn) the turn as one:
	//
	//   screen = viewport / 2 + zoom * pixelsPerMeter * e^(i turn) * (offset + bend * offset^2)
	//
	// Every field is finite, and `turn` within plus or minus pi: a float holds a larger
	// angle more coarsely.
	struct WorldCamera {
		cedar::Vec2 position{0.0F, 0.0F};
		float		zoom = 1.0F;
		float		pixelsPerMeter = 1.0F;
		float		turn = 0.0F;	  // radians about `position`, from +x toward +y: clockwise on the screen
		cedar::Vec2 bend{0.0F, 0.0F}; // the second-order term, per world unit, along the world's own axes

		bool operator==(const WorldCamera&) const = default;
	};

	// How a baked pass takes the vertices of the caller's arrays (docs/world-camera.md, "A mesh
	// of many things"). Position is attribute 0 and colour attribute 2 in both.
	enum class BakedVertices : uint8_t {
		Flat,	 // each is a world point, and turns and bends with the world
		Upright, // attribute 14, a vec2, is its offset from a base point: the base is the world point, and the
				 // offset is only scaled. Every array drawn in the pass has it enabled; a vertex that should
				 // turn with the world has a zero offset.
	};

} // namespace cedar::Primitives
