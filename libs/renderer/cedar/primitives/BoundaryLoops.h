#pragma once

// The boundary of an indexed triangle mesh as closed loops of vertex indices: what a
// fill's feather ring runs along (drawPolygon, drawTriangles with antiAlias).

#include "cedar/math/Types.h"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace cedar { // NOLINT(readability-identifier-naming)

	// The way a triangle winds, as findBoundaryLoops takes it: the sign of twice its area, or
	// zero for a sliver whose area is within the rounding error of computing it (Shewchuk's
	// bound), where the sign says nothing.
	inline float triangleWinding(cedar::Vec2 a, cedar::Vec2 b, cedar::Vec2 c) {
		const cedar::Vec2 ab = b - a;
		const cedar::Vec2 ac = c - a;
		const float		  left = ab.x * ac.y;
		const float		  right = ab.y * ac.x;
		const float		  twiceArea = left - right;
		constexpr float	  kRounding = 1.6F * std::numeric_limits<float>::epsilon();
		return std::abs(twiceArea) > kRounding * (std::abs(left) + std::abs(right)) ? twiceArea : 0.0F;
	}

	// Loop k is vertices[starts[k], starts[k + 1]), so `starts` ends with
	// vertices.size(); no loops, no starts. Every loop keeps the mesh on its left,
	// (-d.y, d.x) of each edge's direction d, whatever winding its triangles have.
	struct BoundaryLoops {
		std::vector<uint16_t> vertices;
		std::vector<uint32_t> starts;

		bool   empty() const { return starts.empty(); }
		size_t count() const { return starts.empty() ? 0 : starts.size() - 1; }
	};

	// The edges of the triangles in `indices` (each turned to positive winding over
	// `vertices` first, a sliver to whichever winding runs back along more of its
	// neighbours' edges, and on a tie turned if most of the others were) that no other
	// triangle runs back along, chained into loops. False, with `out` empty, when they
	// don't chain: a vertex that starts two boundary edges (a pinch, where two parts of the
	// mesh meet at a point), a boundary edge two triangles run the same way, an index past
	// `vertices`, or no boundary at all.
	bool findBoundaryLoops(std::span<const cedar::Vec2> vertices, std::span<const uint16_t> indices, BoundaryLoops& out);

} // namespace cedar
