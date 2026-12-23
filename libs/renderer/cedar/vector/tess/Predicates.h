#pragma once

// 2D geometry predicates for the sweep-line tessellator.
//
// Ported to modern C++ from libtess2 (geom.c) -- the SGI GLU tessellator by
// Eric Veach, SGI Free Software License B 2.0 (http://oss.sgi.com/projects/FreeB/).
// Vertices are compared/evaluated in sweep space (s == x, t == y). Coordinates are
// doubles, as in GLU (libtess2 narrowed them to float), and edgeSign is exact.

#include "cedar/vector/tess/Mesh.h"

namespace cedar::tess {

	// Lexicographic vertex order: by s, then t.
	inline bool vertEq(const Vertex& u, const Vertex& v) {
		return u.s == v.s && u.t == v.t;
	}
	inline bool vertLeq(const Vertex& u, const Vertex& v) {
		return (u.s < v.s) || (u.s == v.s && u.t <= v.t);
	}

	inline bool edgeGoesLeft(const HalfEdge& e) {
		return vertLeq(*e.dst(), *e.org);
	}
	inline bool edgeGoesRight(const HalfEdge& e) {
		return vertLeq(*e.org, *e.dst());
	}

	// Signed distance from edge uw to v at v's s-coordinate (> 0 above, < 0 below).
	// Requires vertLeq(u,v) && vertLeq(v,w). Accurate and stable near u or w.
	double edgeEval(const Vertex& u, const Vertex& v, const Vertex& w);

	// The side of edge uw that v is on, with edgeEval's sign and preconditions. The sign is exact, so
	// the answers about any set of vertices and edges agree with each other; the magnitude means nothing.
	double edgeSign(const Vertex& u, const Vertex& v, const Vertex& w);

	// Whether v is as close to edge uw as the point edgeIntersect would put on it.
	bool edgeTouches(const Vertex& u, const Vertex& v, const Vertex& w);

	// True if u, v, w wind counter-clockwise (>= 0). Unreliable for near-degenerate input.
	bool vertCcw(const Vertex& u, const Vertex& v, const Vertex& w);

	// Intersection of edges (o1,d1) and (o2,d2), written to out.s/out.t: on edge 1 to within rounding,
	// and within the intersection of the two edges' bounding boxes.
	void edgeIntersect(const Vertex& o1, const Vertex& d1, const Vertex& o2, const Vertex& d2, Vertex& out);

} // namespace cedar::tess
