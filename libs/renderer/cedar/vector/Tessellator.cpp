#include "cedar/vector/Tessellator.h"

#include "cedar/primitives/BoundaryLoops.h"
#include "cedar/utils/Log.h"
#include "cedar/vector/tess/Mesh.h"
#include "cedar/vector/tess/Sweep.h"
#include "cedar/vector/tess/Triangulate.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace cedar {

	namespace {

		constexpr size_t kMaxOutputVertices = 65535; // index type is uint16_t

		bool isFinite(const VectorPath& path) {
			return std::ranges::all_of(path.vertices, [](const cedar::Vec2& point) {
				return std::isfinite(point.x) && std::isfinite(point.y);
			});
		}

		struct Offset {
			double x;
			double y;
		};

		// Exact for floats within 2^29 of each other in size. The sign of a cross product of two such offsets is
		// then never wrong, but a product too close to zero for a double can come out as zero.
		Offset offsetBetween(cedar::Vec2 from, cedar::Vec2 to) {
			return {static_cast<double>(to.x) - from.x, static_cast<double>(to.y) - from.y};
		}

		double crossProduct(Offset a, Offset b) {
			return (a.x * b.y) - (a.y * b.x);
		}

		double dotProduct(Offset a, Offset b) {
			return (a.x * b.x) + (a.y * b.y);
		}

		// Whether a fan can fill the outline. True when some of its points, in order, are the corners of a
		// convex polygon turning once round, and the rest run along its sides: within `slack` of the side, and
		// never more than that back towards its start.
		//
		// The outline then stays within sqrt(2) slacks of the convex polygon's sides, and goes round everything
		// further in. A fan keeps to the polygon and that margin, so what it paints outside the outline is
		// within sqrt(2) slacks of a side, and a side is within one slack of the outline: less than three
		// slacks in all, however many points there are and whichever comes first. What it paints twice is in
		// triangles turned backwards, which are thinner than that.
		//
		// The slack is three steps of a float the size of the largest coordinate. Rounding the points of a
		// convex outline dents it by up to sqrt(2) steps, points computed in float along a side are up to 2.7
		// off it, and a circle closed by computing its last point at 2 pi misses its first by just under 3.
		bool isConvexPolygon(const std::vector<cedar::Vec2>& vertices) {
			const size_t n = vertices.size();
			if (n < 3) {
				return false;
			}
			size_t start = 0; // furthest left, so a corner of the hull
			float  largestCoordinate = 0.0F;
			double doubleArea = 0.0;
			for (size_t i = 0; i < n; ++i) {
				const cedar::Vec2 vertex = vertices[i];
				if (vertex.x < vertices[start].x || (vertex.x == vertices[start].x && vertex.y < vertices[start].y)) {
					start = i;
				}
				largestCoordinate = std::max({largestCoordinate, std::abs(vertex.x), std::abs(vertex.y)});
				if (i > 0) {
					doubleArea += crossProduct(offsetBetween(vertices[0], vertices[i - 1]), offsetBetween(vertices[0], vertex));
				}
			}
			if (!(std::abs(doubleArea) > 0.0)) {
				return false;
			}
			const double orientation = doubleArea > 0.0 ? 1.0 : -1.0;

			// Graham's scan over points already in order: drop each corner that is straight or turns back.
			// Positions count from `start`, and the last one is `start` again.
			const auto at = [&](size_t position) {
				return vertices[(start + position) % n];
			};
			std::vector<size_t> corners;
			corners.reserve(n + 1);
			for (size_t position = 0; position <= n; ++position) {
				while (corners.size() >= 2) {
					const cedar::Vec2 corner = at(corners.back());
					const Offset	  before = offsetBetween(at(corners[corners.size() - 2]), corner);
					if (orientation * crossProduct(before, offsetBetween(corner, at(position))) > 0.0) {
						break;
					}
					corners.pop_back();
				}
				corners.push_back(position);
			}

			// Not from the next float up, which for the largest float is infinity.
			using FloatLimits = std::numeric_limits<float>;
			const int	 exponent = std::max(std::ilogb(largestCoordinate), FloatLimits::min_exponent - 1);
			const double slack = 3.0 * std::ldexp(1.0, exponent - (FloatLimits::digits - 1));
			// Every corner left turns the same way, so once round is one run of sides going right and one going left.
			int	 turnarounds = 0;
			bool wasGoingRight = false;
			for (size_t side = 0; side + 1 < corners.size(); ++side) {
				const cedar::Vec2 from = at(corners[side]);
				const cedar::Vec2 to = at(corners[side + 1]);
				const bool		  goingRight = to.x > from.x || (to.x == from.x && to.y > from.y);
				turnarounds += static_cast<int>(goingRight != wasGoingRight);
				wasGoingRight = goingRight;
				const Offset along = offsetBetween(from, to);
				const double sideSlack = slack * std::sqrt(dotProduct(along, along));
				double		 furthest = 0.0;
				for (size_t position = corners[side] + 1; position <= corners[side + 1]; ++position) {
					const Offset offset = offsetBetween(from, at(position));
					const double progress = dotProduct(along, offset);
					if (!(std::abs(crossProduct(along, offset)) <= sideSlack && progress >= furthest - sideSlack)) {
						return false;
					}
					furthest = std::max(furthest, progress);
				}
			}
			return turnarounds == 2;
		}

		// Whether no two triangles of the fan from vertex 0 wind opposite ways. findBoundaryLoops can't chain a
		// fan where some do, as they can over points a rounding step off a slanted side. A sliver counts for
		// neither way, since findBoundaryLoops turns it to match its neighbours.
		bool fanWindsOneWay(const std::vector<cedar::Vec2>& vertices) {
			bool anyPositive = false;
			bool anyNegative = false;
			for (size_t i = 1; i + 1 < vertices.size(); ++i) {
				const float winding = triangleWinding(vertices[0], vertices[i], vertices[i + 1]);
				anyPositive = anyPositive || winding > 0.0F;
				anyNegative = anyNegative || winding < 0.0F;
			}
			return !(anyPositive && anyNegative);
		}

		// Fan from an inserted centroid: one interior sample point so per-vertex gradient fills
		// can render a center. Convex (or star-convex) only.
		void tessellateCentroidFan(const std::vector<cedar::Vec2>& vertices, TessellatedMesh& outMesh) {
			const size_t n = vertices.size();
			// Polygon centroid: an approximation of a radial gradient's center (exact only when
			// the gradient origin sits at the centroid). Good enough for the symmetric fills this
			// path serves; off-center radials get an interpolated, not placed, bright spot.
			// Summed in double: in float, the sum for a small shape far from the origin lands outside it.
			double sumX = 0.0;
			double sumY = 0.0;
			for (const auto& v : vertices) {
				sumX += v.x;
				sumY += v.y;
			}
			const cedar::Vec2 centroid{
				static_cast<float>(sumX / static_cast<double>(n)), static_cast<float>(sumY / static_cast<double>(n))
			};

			outMesh.vertices.reserve(n + 1);
			outMesh.vertices.push_back(centroid);
			for (const auto& v : vertices) {
				outMesh.vertices.push_back(v);
			}
			outMesh.indices.reserve(n * 3);
			for (size_t i = 0; i < n; ++i) {
				outMesh.indices.push_back(0);
				outMesh.indices.push_back(static_cast<uint16_t>(1 + i));
				outMesh.indices.push_back(static_cast<uint16_t>(1 + ((i + 1) % n)));
			}
		}

		// Fan from vertex 0. O(n), convex only.
		void tessellateConvexFan(const std::vector<cedar::Vec2>& vertices, TessellatedMesh& outMesh) {
			outMesh.vertices = vertices;
			outMesh.indices.reserve((vertices.size() - 2) * 3);
			for (size_t i = 1; i + 1 < vertices.size(); ++i) {
				outMesh.indices.push_back(0);
				outMesh.indices.push_back(static_cast<uint16_t>(i));
				outMesh.indices.push_back(static_cast<uint16_t>(i + 1));
			}
		}

		// Net signed area (shoelace) over all contours. Sign tells overall orientation.
		double netSignedArea(std::span<const VectorPath> contours) {
			double area = 0.0;
			for (const auto& c : contours) {
				const auto&	 vs = c.vertices;
				const size_t n = vs.size();
				if (n < 3) {
					continue;
				}
				for (size_t i = 0; i < n; ++i) {
					const auto& a = vs[i];
					const auto& b = vs[(i + 1) % n];
					area += (static_cast<double>(a.x) * b.y) - (static_cast<double>(b.x) * a.y);
				}
			}
			return area;
		}

		// Sweep-line tessellation of one or more contours. Handles concavity, holes, and
		// self-intersection; resolves the interior by winding rule and triangulates it.
		bool sweepTessellate(std::span<const VectorPath> contours, TessellatedMesh& outMesh, const TessellatorOptions& options) {
			using namespace cedar::tess;

			// libtess assumes inside faces wind CCW in sweep space; flip t when the input's net
			// orientation is clockwise, then un-flip y on output.
			const bool flipT = netSignedArea(contours) < 0.0;

			Mesh mesh;
			bool built = false;
			for (const auto& c : contours) {
				const auto& vs = c.vertices;
				if (vs.size() < 3) {
					continue;
				}
				HalfEdge* e = nullptr;
				for (const auto& p : vs) {
					if (e == nullptr) {
						e = mesh.makeEdge();
						mesh.splice(e, e->sym);
					} else {
						mesh.splitEdge(e);
						e = e->lnext;
					}
					e->org->s = p.x;
					e->org->t = flipT ? -p.y : p.y;
					e->winding = 1;
					e->sym->winding = -1;
				}
				built = true;
			}
			if (!built) {
				LOG_ERROR(Renderer, "Tessellator: no contour with >= 3 vertices");
				return false;
			}

			// Bounds in sweep space, for the sentinel edges.
			double bmin[2] = {0.0, 0.0};
			double bmax[2] = {0.0, 0.0};
			bool   first = true;
			for (Vertex* v = mesh.vHead.next; v != &mesh.vHead; v = v->next) {
				if (first) {
					bmin[0] = bmax[0] = v->s;
					bmin[1] = bmax[1] = v->t;
					first = false;
				} else {
					bmin[0] = std::min(bmin[0], v->s);
					bmax[0] = std::max(bmax[0], v->s);
					bmin[1] = std::min(bmin[1], v->t);
					bmax[1] = std::max(bmax[1], v->t);
				}
			}

			const WindingRule rule = options.useNonZeroFillRule ? WindingRule::NonZero : WindingRule::Odd;
			Sweep			  sweep(mesh, rule, bmin, bmax);
			sweep.computeInterior();
			tessellateInterior(mesh);

			// Emit unique vertices used by interior faces, then triangle indices.
			outMesh.clear();
			for (Vertex* v = mesh.vHead.next; v != &mesh.vHead; v = v->next) {
				v->idx = -1;
			}
			for (Face* f = mesh.fHead.next; f != &mesh.fHead; f = f->next) {
				if (!f->inside) {
					continue;
				}
				HalfEdge* e = f->anEdge;
				do {
					Vertex* v = e->org;
					if (v->idx < 0) {
						v->idx = static_cast<int>(outMesh.vertices.size());
						outMesh.vertices.push_back(cedar::Vec2{static_cast<float>(v->s), static_cast<float>(flipT ? -v->t : v->t)});
					}
					e = e->lnext;
				} while (e != f->anEdge);
			}

			if (outMesh.vertices.size() > kMaxOutputVertices) {
				LOG_ERROR(Renderer, "Tessellator: output exceeds %zu vertices (%zu)", kMaxOutputVertices, outMesh.vertices.size());
				outMesh.clear();
				return false;
			}

			for (Face* f = mesh.fHead.next; f != &mesh.fHead; f = f->next) {
				if (!f->inside) {
					continue;
				}
				HalfEdge*	   e = f->anEdge;
				const uint16_t i0 = static_cast<uint16_t>(e->org->idx);
				HalfEdge*	   e1 = e->lnext;
				HalfEdge*	   e2 = e1->lnext;
				for (; e2 != f->anEdge; e1 = e2, e2 = e2->lnext) {
					outMesh.indices.push_back(i0);
					outMesh.indices.push_back(static_cast<uint16_t>(e1->org->idx));
					outMesh.indices.push_back(static_cast<uint16_t>(e2->org->idx));
				}
			}
			return true;
		}

	} // namespace

	bool Tessellator::Tessellate(const VectorPath& path, TessellatedMesh& outMesh, const TessellatorOptions& options) {
		outMesh.clear();

		if (path.vertices.size() < 3) {
			LOG_ERROR(Renderer, "Tessellator: Path must have at least 3 vertices");
			return false;
		}
		// Output indices are 16-bit; cap the input here so all three paths (both fans and the
		// sweep) are covered. The sweep can still add intersection vertices, so it keeps its own
		// post-tessellation backstop.
		if (path.vertices.size() > kMaxOutputVertices) {
			LOG_ERROR(Renderer, "Tessellator: input exceeds %zu vertices (%zu)", kMaxOutputVertices, path.vertices.size());
			return false;
		}
		if (!isFinite(path)) {
			LOG_ERROR(Renderer, "Tessellator: Path has a point that is not finite");
			return false;
		}
		if (!path.isClosed) {
			LOG_WARNING(Renderer, "Tessellator: Path is not closed, closing it automatically");
		}

		// Convex fast path (circles, ellipses, simple shapes): O(n) fan.
		if (isConvexPolygon(path.vertices)) {
			if (options.fanFromCentroid) {
				// Gradient fills want an interior sample point.
				tessellateCentroidFan(path.vertices, outMesh);
				return true;
			}
			if (fanWindsOneWay(path.vertices)) {
				tessellateConvexFan(path.vertices, outMesh);
				return true;
			}
		}
		// Concave / self-intersecting: sweep-line over a single contour.
		return sweepTessellate(std::span<const VectorPath>(&path, 1), outMesh, options);
	}

	bool Tessellator::Tessellate(std::span<const VectorPath> contours, TessellatedMesh& outMesh, const TessellatorOptions& options) {
		outMesh.clear();
		if (contours.size() == 1) {
			// Single contour can use the convex fast path.
			return Tessellate(contours[0], outMesh, options);
		}
		if (contours.empty()) {
			LOG_ERROR(Renderer, "Tessellator: no contours");
			return false;
		}
		if (!std::ranges::all_of(contours, isFinite)) {
			LOG_ERROR(Renderer, "Tessellator: a contour has a point that is not finite");
			return false;
		}
		return sweepTessellate(contours, outMesh, options);
	}

} // namespace cedar
