#include "cedar/primitives/BoundaryLoops.h"
#include "cedar/vector/Tessellator.h"
#include "cedar/vector/Types.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <glm/geometric.hpp>
#include <gtest/gtest.h>
#include <numbers>
#include <vector>

using namespace cedar;

namespace {

	constexpr float kPi = std::numbers::pi_v<float>;

	const std::array<cedar::Vec2, 4> kSquare = {{{0.0F, 0.0F}, {10.0F, 0.0F}, {10.0F, 10.0F}, {0.0F, 10.0F}}};

	std::vector<uint16_t> loop(const BoundaryLoops& loops, size_t k) {
		return {loops.vertices.begin() + loops.starts[k], loops.vertices.begin() + loops.starts[k + 1]};
	}

	cedar::TessellatedMesh tessellate(const std::vector<cedar::Vec2>& outline) {
		cedar::TessellatedMesh mesh;
		cedar::Tessellator	   tessellator;
		EXPECT_TRUE(tessellator.Tessellate(cedar::VectorPath(outline), mesh));
		return mesh;
	}

	// Twice the loop's signed area: positive keeps the mesh on its left.
	float twiceArea(const BoundaryLoops& loops, size_t k, const std::vector<cedar::Vec2>& vertices) {
		const std::vector<uint16_t> indices = loop(loops, k);
		float						area = 0.0F;
		for (size_t i = 0; i < indices.size(); ++i) {
			const cedar::Vec2 a = vertices[indices[i]];
			const cedar::Vec2 b = vertices[indices[(i + 1) % indices.size()]];
			area += (a.x * b.y) - (a.y * b.x);
		}
		return area;
	}

} // namespace

TEST(BoundaryLoopsTest, ASquaresTwoTrianglesHaveOneLoopRoundItsCorners) {
	BoundaryLoops				  loops;
	const std::array<uint16_t, 6> indices = {0, 1, 2, 0, 2, 3};
	ASSERT_TRUE(findBoundaryLoops(kSquare, indices, loops));
	ASSERT_EQ(loops.count(), 1U);
	EXPECT_EQ(loops.starts, (std::vector<uint32_t>{0, 4}));
	EXPECT_EQ(loop(loops, 0), (std::vector<uint16_t>{0, 1, 2, 3}));
}

TEST(BoundaryLoopsTest, ALoopKeepsTheMeshOnItsLeftWhateverWindingItsTrianglesHave) {
	BoundaryLoops				  loops;
	const std::array<uint16_t, 6> reversed = {0, 2, 1, 0, 3, 2};
	ASSERT_TRUE(findBoundaryLoops(kSquare, reversed, loops));
	EXPECT_EQ(loop(loops, 0), (std::vector<uint16_t>{0, 1, 2, 3}));

	const std::array<uint16_t, 6> mixed = {0, 1, 2, 0, 3, 2};
	ASSERT_TRUE(findBoundaryLoops(kSquare, mixed, loops));
	EXPECT_EQ(loop(loops, 0), (std::vector<uint16_t>{0, 1, 2, 3}));
}

TEST(BoundaryLoopsTest, AConcaveStarHasOneLoopThroughItsTenCorners) {
	std::vector<cedar::Vec2> star;
	for (int i = 0; i < 10; ++i) {
		const float radius = (i % 2 == 0) ? 140.0F : 60.0F;
		const float angle = (-kPi * 0.5F) + (2.0F * kPi * static_cast<float>(i) / 10.0F);
		star.emplace_back(radius * std::cos(angle), radius * std::sin(angle));
	}
	const cedar::TessellatedMesh mesh = tessellate(star);
	BoundaryLoops				 loops;
	ASSERT_TRUE(findBoundaryLoops(mesh.vertices, mesh.indices, loops));
	ASSERT_EQ(loops.count(), 1U);
	const std::vector<uint16_t> corners = loop(loops, 0);
	ASSERT_EQ(corners.size(), 10U);
	// Round the star in order, alternating tips and notches.
	for (size_t i = 0; i < corners.size(); ++i) {
		const float radius = glm::length(mesh.vertices[corners[i]]);
		const float next = glm::length(mesh.vertices[corners[(i + 1) % corners.size()]]);
		EXPECT_NEAR(radius + next, 200.0F, 1e-3F) << "corner " << i;
	}
	EXPECT_GT(twiceArea(loops, 0, mesh.vertices), 0.0F);
}

TEST(BoundaryLoopsTest, APentagramsLoopRunsThroughItsCrossings) {
	// Five points joined every second one, filled nonzero: the middle is filled, and the
	// boundary is the star's outline, through the five points where its edges cross.
	std::vector<cedar::Vec2> pentagram;
	for (int i = 0; i < 5; ++i) {
		const float angle = (-kPi * 0.5F) + (2.0F * kPi * static_cast<float>((i * 2) % 5) / 5.0F);
		pentagram.emplace_back(140.0F * std::cos(angle), 140.0F * std::sin(angle));
	}
	const cedar::TessellatedMesh mesh = tessellate(pentagram);
	BoundaryLoops				 loops;
	ASSERT_TRUE(findBoundaryLoops(mesh.vertices, mesh.indices, loops));
	ASSERT_EQ(loops.count(), 1U);
	const std::vector<uint16_t> corners = loop(loops, 0);
	ASSERT_EQ(corners.size(), 10U);
	const float crossing = 140.0F * std::cos(2.0F * kPi / 5.0F) / std::cos(kPi / 5.0F);
	for (size_t i = 0; i < corners.size(); ++i) {
		const float radius = glm::length(mesh.vertices[corners[i]]);
		const float next = glm::length(mesh.vertices[corners[(i + 1) % corners.size()]]);
		EXPECT_NEAR(radius + next, 140.0F + crossing, 1e-2F) << "corner " << i;
	}
}

TEST(BoundaryLoopsTest, ARingHasALoopOutsideAndOneRoundItsHole) {
	// A 30 x 30 square with a 10 x 10 hole, as eight triangles.
	const std::array<cedar::Vec2, 8> ring = {
		{{0.0F, 0.0F}, {30.0F, 0.0F}, {30.0F, 30.0F}, {0.0F, 30.0F}, {10.0F, 10.0F}, {20.0F, 10.0F}, {20.0F, 20.0F}, {10.0F, 20.0F}}
	};
	const std::array<uint16_t, 24> indices = {0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
	BoundaryLoops				   loops;
	ASSERT_TRUE(findBoundaryLoops(ring, indices, loops));
	ASSERT_EQ(loops.count(), 2U);
	EXPECT_EQ(loop(loops, 0), (std::vector<uint16_t>{0, 1, 2, 3}));
	// The hole runs the other way round, the mesh still on its left.
	EXPECT_EQ(loop(loops, 1), (std::vector<uint16_t>{4, 7, 6, 5}));
}

TEST(BoundaryLoopsTest, APinchWhereTwoPartsMeetAtAPointDoesNotChain) {
	// Two triangles that share only the vertex (5, 5), which starts two boundary edges.
	const std::array<cedar::Vec2, 5> bowtie = {{{0.0F, 0.0F}, {10.0F, 0.0F}, {5.0F, 5.0F}, {0.0F, 10.0F}, {10.0F, 10.0F}}};
	const std::array<uint16_t, 6>	 indices = {0, 1, 2, 2, 4, 3};
	BoundaryLoops					 loops;
	loops.starts = {0, 1};
	loops.vertices = {0};
	EXPECT_FALSE(findBoundaryLoops(bowtie, indices, loops));
	EXPECT_TRUE(loops.empty());
	EXPECT_TRUE(loops.vertices.empty());

	// A polygon whose outline touches itself at (10, 10) tessellates to the same pinch.
	const cedar::TessellatedMesh mesh = tessellate(
		{{0.0F, 0.0F}, {10.0F, 0.0F}, {10.0F, 10.0F}, {20.0F, 10.0F}, {20.0F, 20.0F}, {10.0F, 20.0F}, {10.0F, 10.0F}, {0.0F, 10.0F}}
	);
	EXPECT_FALSE(findBoundaryLoops(mesh.vertices, mesh.indices, loops));
	EXPECT_TRUE(loops.empty());
}

TEST(BoundaryLoopsTest, OverlapsBadIndicesAndNothingDoNotChain) {
	BoundaryLoops loops;
	// Two triangles running the edge 0 to 1 the same way: one lies over the other.
	const std::array<cedar::Vec2, 4> fold = {{{0.0F, 0.0F}, {10.0F, 0.0F}, {5.0F, 5.0F}, {5.0F, 8.0F}}};
	const std::array<uint16_t, 6>	 overlapping = {0, 1, 2, 0, 1, 3};
	EXPECT_FALSE(findBoundaryLoops(fold, overlapping, loops));

	const std::array<uint16_t, 3> pastTheEnd = {0, 1, 4};
	EXPECT_FALSE(findBoundaryLoops(kSquare, pastTheEnd, loops));

	EXPECT_FALSE(findBoundaryLoops(kSquare, {}, loops));
	EXPECT_TRUE(loops.empty());
}

TEST(BoundaryLoopsTest, AZeroAreaTriangleTakesTheWindingThatCancelsItsNeighbours) {
	// A square with a point halfway along its bottom edge, the sliver (0, 1, 2) along that
	// edge given either way round: its edge back from 2 to 0 cancels its neighbour's.
	const std::array<cedar::Vec2, 5> square = {{{0.0F, 0.0F}, {5.0F, 0.0F}, {10.0F, 0.0F}, {10.0F, 10.0F}, {0.0F, 10.0F}}};
	BoundaryLoops					 loops;
	for (const std::array<uint16_t, 9>& indices :
		 {std::array<uint16_t, 9>{0, 1, 2, 0, 2, 3, 0, 3, 4}, std::array<uint16_t, 9>{0, 2, 1, 0, 2, 3, 0, 3, 4}}) {
		ASSERT_TRUE(findBoundaryLoops(square, indices, loops));
		EXPECT_EQ(loop(loops, 0), (std::vector<uint16_t>{0, 1, 2, 3, 4}));
	}
}

TEST(BoundaryLoopsTest, OutlinesWithCollinearPointsChainInEitherWinding) {
	const std::vector<cedar::Vec2> outline = {{0.0F, 0.0F}, {5.0F, 0.0F}, {10.0F, 0.0F}, {10.0F, 10.0F}, {5.0F, 10.0F}, {0.0F, 10.0F}};
	const std::vector<cedar::Vec2> reversed(outline.rbegin(), outline.rend());
	for (const std::vector<cedar::Vec2>* each : {&outline, &reversed}) {
		const cedar::TessellatedMesh mesh = tessellate(*each);
		BoundaryLoops				 loops;
		ASSERT_TRUE(findBoundaryLoops(mesh.vertices, mesh.indices, loops));
		EXPECT_EQ(loops.count(), 1U);
		EXPECT_GT(twiceArea(loops, 0, mesh.vertices), 0.0F);
	}
}

TEST(BoundaryLoopsTest, ZeroAreaTrianglesWithOnlyEachOtherForNeighboursTurnWithTheRest) {
	// A fan from the corner of a square whose first side is cut in four: three slivers, of which
	// only the last has a neighbour with an area.
	const std::vector<cedar::Vec2> vertices = {
		{0.0F, 0.0F}, {1.0F, 0.0F}, {2.0F, 0.0F}, {3.0F, 0.0F}, {4.0F, 0.0F}, {4.0F, 4.0F}, {0.0F, 4.0F}
	};
	const std::vector<uint16_t> indices = {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5, 0, 5, 6};
	const std::vector<uint16_t> reversed(indices.rbegin(), indices.rend());
	for (const std::vector<uint16_t>* each : {&indices, &reversed}) {
		BoundaryLoops loops;
		ASSERT_TRUE(findBoundaryLoops(vertices, *each, loops));
		EXPECT_EQ(loop(loops, 0), (std::vector<uint16_t>{0, 1, 2, 3, 4, 5, 6}));
	}
}

// Rounding puts points along a slanted side off it to either side, so a fan over them has triangles wound
// backwards. Whichever point comes first and either way round, the fill has to keep its one loop.
TEST(BoundaryLoopsTest, ASlantedBoxWithItsSidesCutKeepsItsLoopFromEveryStart) {
	const std::array<cedar::Vec2, 4> box = {{{300.0F, 200.0F}, {473.2051F, 300.0F}, {423.2051F, 386.6025F}, {250.0F, 286.6025F}}};
	for (const int pieces : {2, 3, 10}) {
		std::vector<cedar::Vec2> outline;
		for (size_t corner = 0; corner < box.size(); ++corner) {
			const cedar::Vec2 along = box[(corner + 1) % box.size()] - box[corner];
			for (int piece = 0; piece < pieces; ++piece) {
				outline.push_back(box[corner] + (along * (static_cast<float>(piece) / static_cast<float>(pieces))));
			}
		}
		for (size_t turn = 0; turn < 2 * outline.size(); ++turn) {
			if (turn == outline.size()) {
				std::ranges::reverse(outline);
			}
			const cedar::TessellatedMesh mesh = tessellate(outline);
			BoundaryLoops				 loops;
			ASSERT_TRUE(findBoundaryLoops(mesh.vertices, mesh.indices, loops)) << pieces << " pieces, turn " << turn;
			EXPECT_EQ(loops.count(), 1U);
			EXPECT_EQ(loops.vertices.size(), outline.size());
			std::ranges::rotate(outline, outline.begin() + 1);
		}
	}
}

// A three-sided circle closed by computing its last point, two float steps past the one before. The sliver
// between them winds backwards, by less than the rounding error of its area.
TEST(BoundaryLoopsTest, ASliverWithAnAreaWithinRoundingErrorHasNoWinding) {
	const cedar::TessellatedMesh mesh =
		tessellate({{-25.2722397F, -43.7728119F}, {-25.2722473F, 43.7728081F}, {50.544487F, 0.0F}, {50.544487F, 8.83747907e-06F}});
	BoundaryLoops loops;
	ASSERT_TRUE(findBoundaryLoops(mesh.vertices, mesh.indices, loops));
	EXPECT_EQ(loops.count(), 1U);
}
