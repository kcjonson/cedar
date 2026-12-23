#include "cedar/vector/tess/Predicates.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace cedar::tess {

	namespace {
		// A value and the rounding error of the operation that made it: value + error is exact.
		struct Rounded {
			double value;
			double error;
		};

		// Knuth's two-sum.
		Rounded addExactly(double a, double b) {
			const double value = a + b;
			const double bPart = value - a;
			const double aPart = value - bPart;
			return {value, (a - aPart) + (b - bPart)};
		}

		Rounded multiplyExactly(double a, double b) {
			const double value = a * b;
			return {value, std::fma(a, b, -value)};
		}

		// The determinant edgeSign wants, with no rounding: its six products multiplied out and summed as a
		// Shewchuk expansion (terms that don't overlap, smallest first), whose last nonzero term has its sign.
		double edgeSignExactly(const Vertex& u, const Vertex& v, const Vertex& w) {
			const std::array<Rounded, 6> products{
				multiplyExactly(v.t, w.s),
				multiplyExactly(-v.t, u.s),
				multiplyExactly(-w.t, v.s),
				multiplyExactly(w.t, u.s),
				multiplyExactly(-u.t, w.s),
				multiplyExactly(u.t, v.s),
			};
			std::array<double, 12> terms{};
			size_t				   termCount = 0;
			const auto			   addTerm = [&](double addend) {
				for (size_t i = 0; i < termCount; ++i) {
					const Rounded sum = addExactly(addend, terms[i]);
					terms[i] = sum.error;
					addend = sum.value;
				}
				terms[termCount++] = addend;
			};
			for (const Rounded& product : products) {
				addTerm(product.error);
				addTerm(product.value);
			}
			for (size_t i = termCount; i-- > 0;) {
				if (terms[i] != 0.0) {
					return terms[i];
				}
			}
			return 0.0;
		}

		// Returns (b*x + a*y)/(a+b), or (x+y)/2 when a==b==0. Requires a,b >= 0 (negative
		// inputs are clamped). Numerically stable: the result r satisfies min(x,y) <= r <= max(x,y).
		double interpolate(double a, double x, double b, double y) {
			a = (a < 0.0) ? 0.0 : a;
			b = (b < 0.0) ? 0.0 : b;
			if (a <= b) {
				return (b == 0.0) ? ((x / 2.0) + (y / 2.0)) : (x + ((y - x) * (a / (a + b))));
			}
			return y + ((x - y) * (b / (a + b)));
		}

		// The s at which two edges cross: the two middle vertices in s order, interpolated by their
		// distances from the other edge.
		double intersectionS(const Vertex* o1, const Vertex* d1, const Vertex* o2, const Vertex* d2) {
			if (!vertLeq(*o1, *d1)) {
				std::swap(o1, d1);
			}
			if (!vertLeq(*o2, *d2)) {
				std::swap(o2, d2);
			}
			if (!vertLeq(*o1, *o2)) {
				std::swap(o1, o2);
				std::swap(d1, d2);
			}

			if (!vertLeq(*o2, *d1)) {
				return (o2->s / 2.0) + (d1->s / 2.0); // no real intersection; best effort
			}
			const bool	  overlap = vertLeq(*d1, *d2); // else edge 2 lies within edge 1's span
			const Vertex* right = overlap ? d1 : d2;
			double		  z1 = edgeEval(*o1, *o2, *d1);
			double		  z2 = overlap ? edgeEval(*o2, *d1, *d2) : -edgeEval(*o1, *d2, *d1);
			if (z1 + z2 < 0.0) {
				z1 = -z1;
				z2 = -z2;
			}
			return interpolate(z1, o2->s, z2, right->s);
		}

		// The crossing of two edges, the first of which runs further in s than in t.
		Vertex intersectAlongS(const Vertex& o1, const Vertex& d1, const Vertex& o2, const Vertex& d2) {
			const double s = intersectionS(&o1, &d1, &o2, &d2);
			const double t = interpolate(std::abs(s - o1.s), o1.t, std::abs(d1.s - s), d1.t);
			return {.s = s, .t = std::clamp(t, std::min(o2.t, d2.t), std::max(o2.t, d2.t))};
		}

		Vertex transposed(const Vertex& vertex) {
			return {.s = vertex.t, .t = vertex.s};
		}
	} // namespace

	double edgeEval(const Vertex& u, const Vertex& v, const Vertex& w) {
		// Evaluate the t of edge uw at v.s, returning v.t minus that (signed distance).
		const double gapL = v.s - u.s;
		const double gapR = w.s - v.s;
		if (gapL + gapR > 0.0) {
			if (gapL < gapR) {
				return (v.t - u.t) + ((u.t - w.t) * (gapL / (gapL + gapR)));
			}
			return (v.t - w.t) + ((w.t - u.t) * (gapR / (gapL + gapR)));
		}
		return 0.0; // vertical line
	}

	double edgeSign(const Vertex& u, const Vertex& v, const Vertex& w) {
		const double left = (v.t - w.t) * (v.s - u.s);
		const double right = (v.t - u.t) * (w.s - v.s);
		const double sum = left + right;
		// Shewchuk's bound on the rounding error of the three lines above, (3 + 16e)e for e = 2^-53.
		constexpr double kErrorBound = (3.0 + (16.0 * 0x1p-53)) * 0x1p-53;
		if (std::abs(sum) >= kErrorBound * (std::abs(left) + std::abs(right))) {
			return sum;
		}
		return edgeSignExactly(u, v, w);
	}

	bool edgeTouches(const Vertex& u, const Vertex& v, const Vertex& w) {
		// edgeIntersect rounds about eight times, each by at most 2^-53 of the largest coordinate.
		constexpr double kIntersectionError = 8.0 * 0x1p-53;
		const double	 reach = std::max({std::abs(u.s), std::abs(u.t), std::abs(w.s), std::abs(w.t)});
		const double	 length = std::max(std::abs(w.s - u.s), std::abs(w.t - u.t));
		const double	 area = ((v.t - w.t) * (v.s - u.s)) + ((v.t - u.t) * (w.s - v.s));
		return std::abs(area) <= kIntersectionError * reach * length;
	}

	bool vertCcw(const Vertex& u, const Vertex& v, const Vertex& w) {
		return ((u.s * (v.t - w.t)) + (v.s * (w.t - u.t)) + (w.s * (u.t - v.t))) >= 0.0;
	}

	void edgeIntersect(const Vertex& o1, const Vertex& d1, const Vertex& o2, const Vertex& d2, Vertex& out) {
		// GLU interpolates s and t apart from each other. Where the edges nearly coincide both ratios are
		// rounding noise, and two unrelated ratios give a point far off both edges. Here only the
		// coordinate edge 1 runs along is interpolated and the other is read off edge 1.
		if (std::abs(d1.s - o1.s) >= std::abs(d1.t - o1.t)) {
			const Vertex crossing = intersectAlongS(o1, d1, o2, d2);
			out.s = crossing.s;
			out.t = crossing.t;
		} else {
			const Vertex crossing = intersectAlongS(transposed(o1), transposed(d1), transposed(o2), transposed(d2));
			out.s = crossing.t;
			out.t = crossing.s;
		}
	}

} // namespace cedar::tess
