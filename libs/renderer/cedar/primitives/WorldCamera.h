#pragma once

#include "cedar/math/Types.h"

namespace cedar::Primitives { // NOLINT(readability-identifier-naming)

	// The view a world draw is projected with (instanced, baked, and a mask's meshes):
	// world meters to screen pixels, centred on the viewport (docs/world-camera.md).
	// With the point's offset from `position` and `bend` read as complex numbers,
	// x + iy, and e^(i turn) the turn as one:
	//
	//   screen = viewport / 2 + zoom * pixelsPerMeter * e^(i turn) * (offset + bend * offset^2)
	struct WorldCamera {
		cedar::Vec2 position{0.0F, 0.0F};
		float		zoom = 1.0F;
		float		pixelsPerMeter = 1.0F;
		float		turn = 0.0F;	  // radians about `position`, from +x toward +y: clockwise on the screen
		cedar::Vec2 bend{0.0F, 0.0F}; // the second-order term, per meter, along the world's own axes

		bool operator==(const WorldCamera&) const = default;
	};

} // namespace cedar::Primitives
