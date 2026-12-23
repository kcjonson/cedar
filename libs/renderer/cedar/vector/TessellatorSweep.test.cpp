#include "cedar/vector/SVGLoader.h"
#include "cedar/vector/Tessellator.h"
#include "cedar/vector/Types.h"
#include "tests/TestRandom.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace cedar;

namespace {

	// Sum of unsigned triangle areas. For a valid (non-overlapping) tessellation this equals
	// the filled region's area, which is the strongest simple correctness check.
	double meshArea(const TessellatedMesh& m) {
		double total = 0.0;
		for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
			const auto&	 a = m.vertices[m.indices[t]];
			const auto&	 b = m.vertices[m.indices[t + 1]];
			const auto&	 c = m.vertices[m.indices[t + 2]];
			const double cross = (static_cast<double>(b.x - a.x) * (c.y - a.y)) - (static_cast<double>(c.x - a.x) * (b.y - a.y));
			total += std::abs(cross) * 0.5;
		}
		return total;
	}

	VectorPath makePath(std::vector<cedar::Vec2> verts) {
		VectorPath p;
		p.isClosed = true;
		p.vertices = std::move(verts);
		return p;
	}

	// Three lobes, `width` across and centred at `center`.
	std::vector<Vec2> lobedOutline(float width, Vec2 center) {
		std::vector<Vec2> points;
		for (int i = 0; i < 120; ++i) {
			const float angle = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i) / 120.0F;
			const float radius = 0.5F * width * (1.0F + (0.35F * std::sin(3.0F * angle)));
			points.push_back(center + (Vec2{std::cos(angle), std::sin(angle)} * radius));
		}
		return points;
	}

	// Each side of `corners` cut into `pieces` equal parts, in float.
	std::vector<Vec2> withSidesCut(const std::vector<Vec2>& corners, int pieces) {
		std::vector<Vec2> points;
		for (size_t i = 0; i < corners.size(); ++i) {
			const Vec2 along = corners[(i + 1) % corners.size()] - corners[i];
			for (int piece = 0; piece < pieces; ++piece) {
				points.push_back(corners[i] + (along * (static_cast<float>(piece) / static_cast<float>(pieces))));
			}
		}
		return points;
	}

	double outlineArea(const std::vector<Vec2>& points) {
		double doubled = 0.0;
		for (size_t i = 0; i < points.size(); ++i) {
			const Vec2 from = points[i] - points[0];
			const Vec2 to = points[(i + 1) % points.size()] - points[0];
			doubled += (static_cast<double>(from.x) * to.y) - (static_cast<double>(to.x) * from.y);
		}
		return std::abs(doubled) * 0.5;
	}

} // namespace

// Concave L-shape: the case the old ear-clipper could do, now via the sweep. Area must be exact.
TEST(TessellatorSweep, ConcaveLShape) {
	Tessellator		t;
	VectorPath		path = makePath({{0, 0}, {100, 0}, {100, 40}, {40, 40}, {40, 100}, {0, 100}});
	TessellatedMesh mesh;
	ASSERT_TRUE(t.Tessellate(path, mesh));
	EXPECT_GT(mesh.getTriangleCount(), 0U);
	EXPECT_NEAR(meshArea(mesh), 6400.0, 1.0); // 100*40 + 40*60
}

// A merged foundation outline in world meters: a 6x6 square with a 3x4 tab added
// on one side (foundation Add). A vertex-0 fan paints outside it; the tessellation
// must cover exactly its 48 m^2.
TEST(TessellatorSweep, FoundationTabInWorldMeters) {
	Tessellator		t;
	VectorPath		path = makePath({{12, 0}, {18, 0}, {18, 1}, {21, 1}, {21, 5}, {18, 5}, {18, 6}, {12, 6}});
	TessellatedMesh mesh;
	ASSERT_TRUE(t.Tessellate(path, mesh));
	EXPECT_NEAR(meshArea(mesh), 48.0, 1e-3);
}

// Concave 5-point star (non-self-intersecting). Area equals the polygon's shoelace area.
TEST(TessellatorSweep, ConcaveStar) {
	Tessellator				 t;
	std::vector<cedar::Vec2> verts;
	const float				 pi = 3.14159265358979F;
	for (int i = 0; i < 10; ++i) {
		const float a = ((static_cast<float>(i) / 10.0F) * 2.0F * pi) - (pi / 2.0F);
		const float r = (i % 2 == 0) ? 100.0F : 40.0F;
		verts.push_back({100.0F + (r * std::cos(a)), 100.0F + (r * std::sin(a))});
	}
	// Shoelace area of the star outline.
	double shoelace = 0.0;
	for (size_t i = 0; i < verts.size(); ++i) {
		const auto& p0 = verts[i];
		const auto& p1 = verts[(i + 1) % verts.size()];
		shoelace += (static_cast<double>(p0.x) * p1.y) - (static_cast<double>(p1.x) * p0.y);
	}
	shoelace = std::abs(shoelace) * 0.5;

	TessellatedMesh mesh;
	ASSERT_TRUE(t.Tessellate(makePath(verts), mesh));
	EXPECT_NEAR(meshArea(mesh), shoelace, 1.0);
}

// Square with a square hole (opposite winding), nonzero rule. Area = outer - hole.
TEST(TessellatorSweep, SquareWithHoleNonZero) {
	Tessellator				t;
	VectorPath				outer = makePath({{0, 0}, {100, 0}, {100, 100}, {0, 100}}); // CCW
	VectorPath				hole = makePath({{25, 25}, {25, 75}, {75, 75}, {75, 25}});	// CW
	std::vector<VectorPath> contours = {outer, hole};

	TessellatedMesh mesh;
	ASSERT_TRUE(t.Tessellate(contours, mesh));
	EXPECT_NEAR(meshArea(mesh), 7500.0, 1.0); // 10000 - 2500
}

// Self-intersecting bowtie: the old ear-clipper failed outright here. The sweep must insert
// an intersection vertex and still produce a valid triangulation.
TEST(TessellatorSweep, SelfIntersectingBowtie) {
	Tessellator		t;
	VectorPath		path = makePath({{0, 0}, {100, 100}, {100, 0}, {0, 100}});
	TessellatedMesh mesh;
	ASSERT_TRUE(t.Tessellate(path, mesh));
	EXPECT_GT(mesh.getTriangleCount(), 0U);
	EXPECT_GE(mesh.vertices.size(), 5U);	  // 4 input + the intersection (Steiner) point
	EXPECT_NEAR(meshArea(mesh), 5000.0, 2.0); // two 2500-area lobes
}

// A pentagram turns the same way at every point, so it passes a sign-only convexity test,
// but it winds twice round and must go through the sweep: nonzero fills the whole star,
// even-odd leaves the centre pentagon empty. A fan from one point covers neither.
TEST(TessellatorSweep, SelfIntersectingPentagram) {
	const double			 kPi = 3.14159265358979323846;
	const double			 outer = 100.0;
	const double			 inner = outer * std::cos(0.4 * kPi) / std::cos(0.2 * kPi);
	std::vector<cedar::Vec2> points;
	for (int i = 0; i < 5; ++i) {
		const double angle = (2.0 * kPi * ((i * 2) % 5) / 5.0) - (kPi * 0.5);
		points.emplace_back(static_cast<float>(outer * std::cos(angle)), static_cast<float>(outer * std::sin(angle)));
	}
	const double starArea = 5.0 * outer * inner * std::sin(0.2 * kPi);
	const double centreArea = 2.5 * inner * inner * std::sin(0.4 * kPi);

	Tessellator		   t;
	TessellatedMesh	   nonzero;
	TessellatorOptions nz;
	nz.useNonZeroFillRule = true;
	ASSERT_TRUE(t.Tessellate(makePath(points), nonzero, nz));
	EXPECT_NEAR(meshArea(nonzero), starArea, 2.0);

	TessellatedMesh	   odd;
	TessellatorOptions eo;
	eo.useNonZeroFillRule = false;
	ASSERT_TRUE(t.Tessellate(makePath(points), odd, eo));
	EXPECT_NEAR(meshArea(odd), starArea - centreArea, 2.0);
}

// Two nested same-winding squares differentiate the winding rules:
//  - nonzero: inner region winds twice -> still inside -> whole outer fills (10000)
//  - even-odd: inner region is even -> a ring (10000 - 2500 = 7500)
TEST(TessellatorSweep, WindingRuleDifferentiation) {
	Tessellator				t;
	VectorPath				outer = makePath({{0, 0}, {100, 0}, {100, 100}, {0, 100}}); // CCW
	VectorPath				inner = makePath({{25, 25}, {75, 25}, {75, 75}, {25, 75}}); // CCW (same)
	std::vector<VectorPath> contours = {outer, inner};

	TessellatedMesh	   nonzero;
	TessellatorOptions nz;
	nz.useNonZeroFillRule = true;
	ASSERT_TRUE(t.Tessellate(contours, nonzero, nz));
	EXPECT_NEAR(meshArea(nonzero), 10000.0, 1.0);

	TessellatedMesh	   odd;
	TessellatorOptions eo;
	eo.useNonZeroFillRule = false;
	ASSERT_TRUE(t.Tessellate(contours, odd, eo));
	EXPECT_NEAR(meshArea(odd), 7500.0, 1.0);
}

// Degenerate zero-area input must not crash or produce overlapping geometry.
TEST(TessellatorSweep, DegenerateCollinearDoesNotCrash) {
	Tessellator		t;
	TessellatedMesh mesh;
	// Collinear points: no interior. Must return without crashing; essentially no area.
	t.Tessellate(makePath({{0, 0}, {50, 0}, {100, 0}, {150, 0}}), mesh);
	EXPECT_LT(meshArea(mesh), 1.0);
}

// A duplicated vertex inside a concave contour (a zero-length edge) must be handled cleanly.
TEST(TessellatorSweep, DuplicateVertexInConcave) {
	Tessellator		t;
	VectorPath		path = makePath({{0, 0}, {100, 0}, {100, 0}, {100, 40}, {40, 40}, {40, 100}, {0, 100}});
	TessellatedMesh mesh;
	ASSERT_TRUE(t.Tessellate(path, mesh));
	EXPECT_NEAR(meshArea(mesh), 6400.0, 1.0);
}

// High-detail stress: a 1000-vertex concave organic outline (the flora target). Area must
// match the polygon's shoelace area, confirming a valid, gap-free triangulation at scale.
TEST(TessellatorSweep, LargeConcaveStress) {
	Tessellator				 t;
	std::vector<cedar::Vec2> verts;
	const int				 n = 1000;
	const float				 pi = 3.14159265358979F;
	for (int i = 0; i < n; ++i) {
		const float a = (static_cast<float>(i) / static_cast<float>(n)) * 2.0F * pi;
		const float r = 200.0F * (1.0F + (0.35F * std::sin(11.0F * a)));
		verts.push_back({300.0F + (r * std::cos(a)), 300.0F + (r * std::sin(a))});
	}
	double shoelace = 0.0;
	for (size_t i = 0; i < verts.size(); ++i) {
		const auto& p0 = verts[i];
		const auto& p1 = verts[(i + 1) % verts.size()];
		shoelace += (static_cast<double>(p0.x) * p1.y) - (static_cast<double>(p1.x) * p0.y);
	}
	shoelace = std::abs(shoelace) * 0.5;

	TessellatedMesh mesh;
	ASSERT_TRUE(t.Tessellate(makePath(verts), mesh));
	EXPECT_GT(mesh.getTriangleCount(), 900U);
	EXPECT_NEAR(meshArea(mesh), shoelace, shoelace * 0.001); // within 0.1%
}

// The outlines below lie almost on one line, or have many edges through one point. There the sweep's
// tests are decided by the last bits of the coordinates, and it has to stay consistent all the same.

// 42 points, all but on y = x. Kept as SVG text because the parser's rounding is part of the case.
TEST(TessellatorSweep, NearlyCollinearSvgOutline) {
	const std::string			svg = "<svg viewBox=\"0 0 100 100\"><path fill=\"#000\" d=\""
									  "M56.9268721 56.9268827L2.16508887 2.16509732L89.6952316 89.6952318L0.601744403 0.601741962"
									  "L64.1455471 64.1455537L4.92507092 4.92507346L45.7527461 45.7527589L64.490937 64.4909369"
									  "L1.97559982 1.97560232L9.24788033 9.24788624L70.0599865 70.0599978L78.0772682 78.0772682"
									  "L2.91975348 2.91974927L66.359728 66.3597413L4.22066549 4.22067468L16.1370135 16.1370165"
									  "L98.202995 98.2030079L13.6894074 13.6894063L24.7302709 24.7302705L1.28689733 1.28690622"
									  "L11.6818041 11.6817969L76.9046385 76.9046551L17.0888743 17.0888826L6.98921743 6.98920955"
									  "L15.6961696 15.6961626L2.92909318 2.92908673L54.0646446 54.0646554L39.5591231 39.5591356"
									  "L0.885859863 0.885851364L57.7859855 57.7859875L33.94572 33.9457166L8.21229682 8.21229982"
									  "L25.3803711 25.3803689L13.5835617 13.5835681L39.1591588 39.1591652L82.9756655 82.9756702"
									  "L2.10392605 2.103918L27.2196284 27.2196265L51.2512833 51.251284L1.00694803 1.00695532"
									  "L14.0877087 14.0877143L95.8976163 95.897631Z"
									  "\"/></svg>";
	std::vector<LoadedSVGShape> shapes;
	ASSERT_TRUE(loadSVG(std::as_bytes(std::span(svg)), 0.5F, shapes));
	ASSERT_EQ(shapes.size(), 1U);

	TessellatedMesh mesh;
	appendShapeMesh(shapes[0], mesh);
	EXPECT_GT(mesh.getTriangleCount(), 0U);
	for (const Vec2& vertex : mesh.vertices) {
		EXPECT_NEAR(vertex.x, vertex.y, 3e-5F);
	}
	EXPECT_NEAR(meshArea(mesh), 0.0009, 0.001);
}

// Read through freed regions.
TEST(TessellatorSweep, NearlyCollinearEvenOdd) {
	const std::vector<VectorPath> contours = {
		makePath(
			{{-86.8145142F, 18.3012276F},
			 {-47.6753502F, 57.4141617F},
			 {-55.8307686F, 49.2587395F},
			 {-73.1582184F, 31.9312897F},
			 {-37.9488029F, 67.1407089F},
			 {-59.5525513F, 45.5701752F},
			 {-73.309082F, 31.780426F},
			 {-19.0764198F, 86.0897141F},
			 {-44.7842941F, 60.3052177F},
			 {-51.1652031F, 53.9243088F},
			 {-75.2284012F, 29.7796402F},
			 {-29.1305695F, 75.9589386F},
			 {-79.314537F, 25.7749729F},
			 {-47.2241135F, 57.8653984F},
			 {-87.1990509F, 17.9066219F}}
		),
	};
	TessellatedMesh mesh;
	ASSERT_TRUE(Tessellator().Tessellate(contours, mesh, {.useNonZeroFillRule = false}));
	EXPECT_NEAR(meshArea(mesh), 1.8789, 0.001);
}

// Never returned.
TEST(TessellatorSweep, NearlyCollinearContoursEvenOdd) {
	const std::vector<VectorPath> contours = {
		makePath({{0.053111393F, 0.053111393F}, {1.3616378e-09F, 3.78080145e-08F}, {0.0177037977F, 0.0177037977F}}),
		makePath(
			{{3.26729678e-05F, 3.26729678e-05F},
			 {0.000705421786F, 0.000705417537F},
			 {0.140338063F, 0.140338078F},
			 {0.0299231261F, 0.0299231261F},
			 {0.000556643237F, 0.000556643237F},
			 {0.0117502557F, 0.0117502091F},
			 {0.11905767F, 0.11905767F},
			 {0.0204353388F, 0.0204353388F},
			 {0.000298593804F, 0.000298593804F},
			 {0.0584195554F, 0.0584195554F},
			 {0.120154276F, 0.120154276F},
			 {3.07102273e-05F, 3.07102273e-05F},
			 {0.0196539797F, 0.0196539797F},
			 {0.00609689532F, 0.00609689532F}}
		),
	};
	TessellatedMesh mesh;
	ASSERT_TRUE(Tessellator().Tessellate(contours, mesh, {.useNonZeroFillRule = false}));
	EXPECT_LT(meshArea(mesh), 1e-7);
}

// Exactly on y = -x but for one point: the fill came out as a wide triangle beside the line.
TEST(TessellatorSweep, CollinearOverlappingEdges) {
	TessellatedMesh mesh;
	ASSERT_TRUE(
		Tessellator().Tessellate(
			makePath(
				{{12.5670977F, -12.5670977F},
				 {63.5496292F, -63.5496292F},
				 {0.0451619811F, -0.0451619811F},
				 {0.194021702F, -0.194022298F},
				 {0.0382662639F, -0.0382598117F},
				 {27.8144627F, -27.8144627F}}
			),
			mesh,
			{.useNonZeroFillRule = false}
		)
	);
	EXPECT_LT(meshArea(mesh), 0.01);
}

// Four edges cross at (9/11, 1), which no coordinate can hold. Moving the edges onto one crossing makes
// them cross again a rounding step to the left, and the sweep has to stop following that.
TEST(TessellatorSweep, ConcurrentEdgesFinish) {
	TessellatedMesh mesh;
	ASSERT_TRUE(
		Tessellator().Tessellate(
			makePath({{6, 8}, {-51, -69}, {-8, 5}, {89, -39}, {79, 151}, {-7, -14}, {-5, -9}, {59, 101}}),
			mesh,
			{.useNonZeroFillRule = false}
		)
	);
	EXPECT_NEAR(meshArea(mesh), 8538.6364, 0.01);
}

// Several edges cross at points no coordinate can hold, a rounding step apart. A crossing placed off both of
// its edges there moved the outline.
TEST(TessellatorSweep, CrossingsStayOnTheirEdges) {
	TessellatedMesh mesh;
	ASSERT_TRUE(
		Tessellator().Tessellate(
			makePath({{0, 0}, {4, 6}, {2, -1}, {-12, 14}, {-4, -6}, {36, 54}, {-12, -58}, {2, 8}, {3, -8}, {-20, 70}}),
			mesh,
			{.useNonZeroFillRule = false}
		)
	);
	EXPECT_NEAR(meshArea(mesh), 798.33032, 0.005);
}

// Random points a hair's breadth from a line at several slopes. Nothing filled may leave the hair.
TEST(TessellatorSweep, RandomNearlyCollinearOutlines) {
	const std::array<Vec2, 6> directions = {{{1, 0}, {0, 1}, {1, 1}, {1, -1}, {0.8F, 0.6F}, {0.28F, -0.96F}}};
	cedar::testing::Random	  random(188);
	Tessellator				  tessellator;
	for (int outline = 0; outline < 150; ++outline) {
		const Vec2				direction = directions[static_cast<size_t>(outline) % directions.size()];
		const float				jitter = std::pow(10.0F, -5.0F + (3.0F * random.nextFloat()));
		const size_t			contourCount = 1 + (random.nextUInt32() % 3);
		std::vector<VectorPath> contours;
		for (size_t contour = 0; contour < contourCount; ++contour) {
			std::vector<Vec2> points;
			const size_t	  pointCount = 4 + (random.nextUInt32() % 30);
			for (size_t point = 0; point < pointCount; ++point) {
				if (point > 0 && random.nextFloat() < 0.1F) {
					points.push_back(points[random.nextUInt32() % point]);
					continue;
				}
				const Vec2 offset{random.nextFloat() - 0.5F, random.nextFloat() - 0.5F};
				points.push_back((direction * (100.0F * random.nextFloat())) + (offset * jitter));
			}
			contours.push_back(makePath(std::move(points)));
		}

		TessellatedMesh mesh;
		ASSERT_TRUE(tessellator.Tessellate(contours, mesh, {.useNonZeroFillRule = random.nextFloat() < 0.5F})) << outline;
		const float reach = jitter + 1e-4F;
		for (const Vec2& vertex : mesh.vertices) {
			ASSERT_LE(std::abs((vertex.x * direction.y) - (vertex.y * direction.x)), reach) << outline;
		}
		ASSERT_LE(meshArea(mesh), 150.0 * 2.0 * reach) << outline;
		for (const uint16_t index : mesh.indices) {
			ASSERT_LT(index, mesh.vertices.size()) << outline;
		}
	}
}

// Whole-number points on a small grid, so edges overlap and meet at shared points all over. Sample points
// have to be in exactly one triangle where the winding rule fills, and in none elsewhere.
TEST(TessellatorSweep, RandomGridOutlinesFillByWinding) {
	cedar::testing::Random random(188);
	Tessellator			   tessellator;
	const auto			   side = [](Vec2 from, Vec2 to, Vec2 point) {
		return ((static_cast<double>(to.x) - from.x) * (static_cast<double>(point.y) - from.y)) -
			   ((static_cast<double>(to.y) - from.y) * (static_cast<double>(point.x) - from.x));
	};
	for (int outline = 0; outline < 300; ++outline) {
		const uint32_t	  gridSize = 3 + (random.nextUInt32() % 8);
		const size_t	  pointCount = 4 + (random.nextUInt32() % 20);
		const bool		  nonZero = random.nextFloat() < 0.5F;
		std::vector<Vec2> points;
		for (size_t point = 0; point < pointCount; ++point) {
			points.push_back(Vec2{static_cast<float>(random.nextUInt32() % gridSize), static_cast<float>(random.nextUInt32() % gridSize)});
		}
		TessellatedMesh mesh;
		ASSERT_TRUE(tessellator.Tessellate(makePath(points), mesh, {.useNonZeroFillRule = nonZero})) << outline;

		for (int sample = 0; sample < 40; ++sample) {
			const Vec2 point = Vec2{random.nextFloat(), random.nextFloat()} * static_cast<float>(gridSize - 1);
			int		   winding = 0;
			bool	   nearEdge = false;
			for (size_t i = 0; i < points.size(); ++i) {
				const Vec2	 from = points[i];
				const Vec2	 to = points[(i + 1) % points.size()];
				const double pointSide = side(from, to, point);
				nearEdge = nearEdge || std::abs(pointSide) < 1e-3;
				if (from.y <= point.y && to.y > point.y && pointSide > 0.0) {
					++winding;
				} else if (from.y > point.y && to.y <= point.y && pointSide < 0.0) {
					--winding;
				}
			}
			if (nearEdge) {
				continue;
			}
			int covering = 0;
			for (size_t i = 0; i < mesh.indices.size(); i += 3) {
				const Vec2	 a = mesh.vertices[mesh.indices[i]];
				const Vec2	 b = mesh.vertices[mesh.indices[i + 1]];
				const Vec2	 c = mesh.vertices[mesh.indices[i + 2]];
				const double sideA = side(a, b, point);
				const double sideB = side(b, c, point);
				const double sideC = side(c, a, point);
				covering += static_cast<int>((sideA > 0.0 && sideB > 0.0 && sideC > 0.0) || (sideA < 0.0 && sideB < 0.0 && sideC < 0.0));
			}
			const bool filled = nonZero ? winding != 0 : winding % 2 != 0;
			// A sample exactly on a side shared by two triangles is in neither.
			ASSERT_LE(covering, 1) << outline;
			ASSERT_EQ(covering == 1, filled) << outline << " at " << point.x << ", " << point.y;
		}
	}
}

// A convex outline is fanned from its first vertex, which is only right when it really is convex.

// A point repeated at each concave corner hides the corner from a test of consecutive edges.
TEST(TessellatorConvexity, RepeatedPointsDoNotHideConcaveCorners) {
	TessellatedMesh mesh;
	ASSERT_TRUE(Tessellator().Tessellate(makePath({{100, 0}, {100, 40}, {40, 40}, {40, 40}, {40, 100}, {0, 100}, {0, 0}}), mesh));
	EXPECT_NEAR(meshArea(mesh), 6400.0, 1.0);
}

// Back over a spike, and back and forth along a side: every corner is straight or turns the same way.
TEST(TessellatorConvexity, OutlineDoublingBackIsNotConvex) {
	TessellatedMesh mesh;
	ASSERT_TRUE(Tessellator().Tessellate(makePath({{1, 3}, {2, 3}, {2, 2}, {2, 3}, {2, 2}}), mesh));
	EXPECT_NEAR(meshArea(mesh), 0.5, 1e-5);
	ASSERT_TRUE(Tessellator().Tessellate(makePath({{0, 0}, {0, 1}, {3, 1}, {2, 1}, {3, 1}}), mesh));
	EXPECT_NEAR(meshArea(mesh), 1.5, 1e-5);
}

// Each corner is next to straight, by its cross product when small and by float's steps when far from the
// origin, and only together do they make the dents between the lobes. At 1e6 the blob is 16 float steps
// across and its dents are within the slack, so it counts as convex; it is filled right because its fan has
// triangles of both windings and goes to the sweep.
TEST(TessellatorConvexity, SmallDenseConcaveOutline) {
	const std::vector<std::vector<Vec2>> outlines = {
		lobedOutline(0.1F, {0.0F, 0.0F}), lobedOutline(0.1F, {50000.0F, 16667.0F}), lobedOutline(1.0F, {1e6F, 333333.0F})
	};
	for (const std::vector<Vec2>& points : outlines) {
		TessellatedMesh mesh;
		ASSERT_TRUE(Tessellator().Tessellate(makePath(points), mesh));
		EXPECT_NEAR(meshArea(mesh), outlineArea(points), outlineArea(points) * 1e-4) << points[0].x;
	}
}

// A 100 by 50 box with one long side bowed in by 0.1 over 600 points.
TEST(TessellatorConvexity, GentleBowIsNotConvex) {
	std::vector<Vec2> points = {{0, 0}};
	for (int i = 1; i < 600; ++i) {
		const float x = 100.0F * static_cast<float>(i) / 600.0F;
		points.push_back({x, 0.4F * (x / 100.0F) * (1.0F - (x / 100.0F))});
	}
	points.insert(points.end(), {{100, 0}, {100, 50}, {0, 50}});
	TessellatedMesh mesh;
	ASSERT_TRUE(Tessellator().Tessellate(makePath(points), mesh));
	EXPECT_NEAR(meshArea(mesh), 4993.3333, 0.01);
}

// Whichever point comes first, and either way round. Only a fan from an inserted centre has a triangle for
// every point.
TEST(TessellatorConvexity, AnswerDoesNotDependOnTheFirstPoint) {
	struct Outline {
		std::vector<Vec2> points;
		bool			  isConvex;
	};
	std::vector<Vec2> circleFarOff;
	for (int i = 0; i <= 64; ++i) {
		const float angle = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i) / 64.0F;
		circleFarOff.push_back(Vec2{70000.0F, -30000.0F} + (Vec2{std::cos(angle), std::sin(angle)} * 3.0F));
	}
	// Closed by computing the last point, which 2 pi in float puts nearly three float steps past the first.
	std::vector<Vec2> circleClosedInexactly;
	for (int i = 0; i <= 1024; ++i) {
		const float angle = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i) / 1024.0F;
		circleClosedInexactly.push_back(Vec2{std::cos(angle), std::sin(angle)} * 1.99F);
	}
	const float				   largest = std::numeric_limits<float>::max();
	const std::vector<Outline> outlines = {
		// Rounding puts the points along these sides a little off them.
		{.points = withSidesCut({{0, 0}, {10, 3}, {1, 9}}, 7), .isConvex = true},
		{.points = circleClosedInexactly, .isConvex = true},
		// Floats this size are 1 apart, so the dent is four float steps deep, one more than is forgiven.
		{.points = {{8388608, 0}, {8388658, 4}, {8388708, 0}, {8388708, 100}, {8388608, 100}}, .isConvex = false},
		// Past a corner and back.
		{.points = {{0, 0}, {2, 0}, {1, 0}, {1, 1}}, .isConvex = false},
		{.points = {{0, 0}, {largest, 0}, {largest, largest}, {largest * 0.5F, largest * 0.1F}, {0, largest}}, .isConvex = false},
		// Points along the sides, a repeated corner, and a closing point.
		{.points = {{0, 0}, {0.1F, 0}, {0.7F, 0}, {1, 0}, {1, 0.3F}, {1, 1}, {1, 1}, {0.4F, 1}, {0, 1}, {0, 0.9F}, {0, 0}},
		 .isConvex = true},
		{.points = circleFarOff, .isConvex = true},
		{.points = {{100, 0}, {100, 40}, {40, 40}, {40, 40}, {40, 100}, {0, 100}, {0, 0}, {100, 0}}, .isConvex = false},
		{.points = lobedOutline(4.0F, {1e6F, 333333.0F}), .isConvex = false},
	};
	for (const Outline& outline : outlines) {
		std::vector<Vec2> points = outline.points;
		for (size_t turn = 0; turn < 2 * points.size(); ++turn) {
			if (turn == points.size()) {
				std::ranges::reverse(points);
			}
			TessellatedMesh mesh;
			ASSERT_TRUE(Tessellator().Tessellate(makePath(points), mesh, {.fanFromCentroid = true}));
			EXPECT_EQ(mesh.getTriangleCount() == points.size(), outline.isConvex) << points[0].x << ", " << points[0].y;
			EXPECT_NEAR(meshArea(mesh), outlineArea(points), outlineArea(points) * 1e-3) << points[0].x << ", " << points[0].y;
			std::ranges::rotate(points, points.begin() + 1);
		}
	}
}

// The inserted centre of a small shape far from the origin: summed in float, it was 1.5 off.
TEST(TessellatorConvexity, CentreOfASmallShapeFarFromTheOrigin) {
	const Vec2		  center{1e6F, 1e6F};
	std::vector<Vec2> points;
	for (int i = 0; i < 1000; ++i) {
		const float angle = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i) / 1000.0F;
		points.push_back(center + (Vec2{std::cos(angle), std::sin(angle)} * 40.0F));
	}
	TessellatedMesh mesh;
	ASSERT_TRUE(Tessellator().Tessellate(makePath(points), mesh, {.fanFromCentroid = true}));
	ASSERT_EQ(mesh.vertices.size(), points.size() + 1);
	EXPECT_NEAR(mesh.vertices[0].x, center.x, 0.1);
	EXPECT_NEAR(mesh.vertices[0].y, center.y, 0.1);
}
