// An instanced mesh's edge strips (docs/edge-coverage.md): a half plane with a strip along its
// edge, and a corner with a mitred strip along its two, drawn through Primitives into a
// RenderTarget on a hidden GL 3.3 core context and read back; skipped where none can be made
// (headless CI). The camera sits on the world origin, which the half plane's edge passes through,
// so the edge crosses the target's centre at every zoom and a pixel's distance from it is the
// same sum in every test.

#include "cedar/primitives/Primitives.h"

#include "BaseShader.h"
#include "cedar/backend/gl/GLBackend.h"
#include "cedar/resources/RenderTarget.h"
#include "cedar/vector/Types.h"

#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <glm/geometric.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

namespace cedar {

	class EdgeCoverageTest : public ::testing::Test {
	  protected:
		static constexpr int				kSize = 64;
		static constexpr float				kStripWidth = 1.0F; // world units: a pixel at zoom 1
		static constexpr float				kReach = 256.0F;	// the half plane's extent: past the view at a quarter zoom, the least drawn
		static constexpr std::array<int, 4> kInk = {51, 153, 255, 255};
		static constexpr std::array<int, 4> kPaper = {230, 77, 26, 255};

		void SetUp() override {
			if (glfwInit() != GLFW_TRUE) {
				GTEST_SKIP() << "GLFW initialization failed (no display available in CI)";
			}
			glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
			glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
			glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
			window = glfwCreateWindow(kSize, kSize, "offscreen", nullptr, nullptr);
			if (window == nullptr) {
				glfwTerminate();
				GTEST_SKIP() << "Could not create GLFW window (no OpenGL context available)";
			}
			glfwMakeContextCurrent(window);
			std::unique_ptr<backend::gl::GLBackend> gl = backend::gl::GLBackend::create();
			if (gl == nullptr) {
				glfwDestroyWindow(window);
				window = nullptr;
				glfwTerminate();
				GTEST_SKIP() << "GLEW initialization failed";
			}
			Primitives::init(std::move(gl), base_shader::source());
			Primitives::setCoordinateSystem(nullptr);
			Primitives::setViewport(kSize, kSize);
			target = RenderTarget::create(kSize, kSize);
			ASSERT_TRUE(target.isValid());
		}

		void TearDown() override {
			if (window != nullptr) {
				target = RenderTarget();
				Primitives::shutdown();
				glfwDestroyWindow(window);
				glfwTerminate();
			}
		}

		static cedar::Color color(const std::array<int, 4>& bytes) {
			return {
				static_cast<float>(bytes[0]) / 255.0F,
				static_cast<float>(bytes[1]) / 255.0F,
				static_cast<float>(bytes[2]) / 255.0F,
				static_cast<float>(bytes[3]) / 255.0F
			};
		}

		// The unit vector at `degrees`, y down.
		static cedar::Vec2 direction(float degrees) {
			const float radians = degrees * std::numbers::pi_v<float> / 180.0F;
			return {std::cos(radians), std::sin(radians)};
		}

		// The half plane behind the line through the origin whose outward normal is `outward`, in
		// `fill`: a solid quad up to half a strip short of the line, then the strip across it,
		// sharing the solid's two corners there. Without `edged` the same triangles carry no sides.
		static cedar::TessellatedMesh halfPlane(cedar::Vec2 outward, const cedar::Color& fill, bool edged = true) {
			const cedar::Vec2 along{-outward.y, outward.x};
			const float		  half = kStripWidth * 0.5F;
			const auto		  at = [&](float distanceAlong, float distanceOut) {
				   return (along * distanceAlong) + (outward * distanceOut);
			};
			cedar::TessellatedMesh mesh;
			mesh.vertices = {
				at(-kReach, -kReach), at(kReach, -kReach), at(kReach, -half), at(-kReach, -half), at(kReach, half), at(-kReach, half)
			};
			mesh.colors.assign(mesh.vertices.size(), fill);
			mesh.indices = {0, 1, 2, 0, 2, 3, 3, 2, 4, 3, 4, 5};
			if (edged) {
				mesh.edgeSides = {0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 1.0F};
			}
			return mesh;
		}

		// One copy of `mesh` at the world origin under a camera there at `zoom`, over `background`,
		// then read back.
		void render(const cedar::TessellatedMesh& mesh, float zoom, const cedar::Color& background) {
			InstancedMeshHandle handle = Primitives::uploadInstancedMesh(mesh, 1);
			ASSERT_TRUE(handle.isValid());
			const InstanceData instance;
			target.begin();
			Primitives::clear(background);
			Primitives::beginFrame();
			Primitives::drawInstanced(handle, &instance, 1, {.zoom = zoom});
			Primitives::endFrame();
			target.end();
			pixels.assign(static_cast<size_t>(kSize) * kSize * 4, 0);
			target.readPixels(pixels);
		}

		// The pixel at (x, y), y down, as RGBA8; readPixels rows run bottom up.
		std::array<int, 4> pixel(int x, int y) const {
			const size_t at = ((static_cast<size_t>(kSize - 1 - y) * kSize) + static_cast<size_t>(x)) * 4;
			return {pixels[at], pixels[at + 1], pixels[at + 2], pixels[at + 3]};
		}

		// How far the centre of pixel (x, y) lies outside the edge, in pixels.
		static float outside(int x, int y, cedar::Vec2 outward) {
			const float half = static_cast<float>(kSize) * 0.5F;
			return ((static_cast<float>(x) + 0.5F - half) * outward.x) + ((static_cast<float>(y) + 0.5F - half) * outward.y);
		}

		// What the edge leaves of a pixel `distance` outside it, under a strip `stripPixels` wide on
		// screen: a ramp one pixel wide round the edge, or the strip's own width where that is less.
		static float coverage(float distance, float stripPixels) {
			return std::clamp(0.5F - (distance / std::min(stripPixels, 1.0F)), 0.0F, 1.0F);
		}

		// A corner of a shape: the wedge between two edges that leave `tip` half of `degrees` either
		// side of `inward`, the unit vector from the tip into the shape.
		struct Corner {
			cedar::Vec2 tip;
			cedar::Vec2 inward;
			float		degrees;

			cedar::Vec2 along(float sign) const {
				const float half = sign * degrees * 0.5F * std::numbers::pi_v<float> / 180.0F;
				return {
					(inward.x * std::cos(half)) - (inward.y * std::sin(half)), (inward.x * std::sin(half)) + (inward.y * std::cos(half))
				};
			}
			// The unit normal out of the shape across the edge that leaves the tip along `edge`.
			cedar::Vec2 outward(cedar::Vec2 edge) const {
				const cedar::Vec2 normal{-edge.y, edge.x};
				return glm::dot(normal, inward) > 0.0F ? -normal : normal;
			}
		};

		// The corner as a mesh: a solid wedge half a strip inside the outline and a strip along each
		// edge, both strips' inner and outer sides meeting on the corner's bisector, a mitre.
		static cedar::TessellatedMesh mitredCorner(const Corner& corner, const cedar::Color& fill) {
			const float			   half = kStripWidth * 0.5F;
			const float			   mitre = half / std::sin(corner.degrees * 0.5F * std::numbers::pi_v<float> / 180.0F);
			const cedar::Vec2	   first = corner.along(1.0F);
			const cedar::Vec2	   second = corner.along(-1.0F);
			cedar::TessellatedMesh mesh;
			mesh.vertices = {
				corner.tip + (corner.inward * mitre),
				corner.tip + (first * kReach) - (corner.outward(first) * half),
				corner.tip + (second * kReach) - (corner.outward(second) * half),
				corner.tip - (corner.inward * mitre),
				corner.tip + (first * kReach) + (corner.outward(first) * half),
				corner.tip + (second * kReach) + (corner.outward(second) * half),
			};
			mesh.colors.assign(mesh.vertices.size(), fill);
			mesh.indices = {0, 1, 2, 0, 3, 4, 0, 4, 1, 0, 3, 5, 0, 5, 2};
			mesh.edgeSides = {0.0F, 0.0F, 0.0F, 1.0F, 1.0F, 1.0F};
			return mesh;
		}

		// The share of pixel (x, y) inside the corner drawn at `zoom`: the pixel's square cut by each
		// edge's half plane in turn, and what is left measured.
		static float cornerCoverage(int x, int y, const Corner& corner, float zoom) {
			const float				 centre = static_cast<float>(kSize) * 0.5F;
			const cedar::Vec2		 tip = cedar::Vec2(centre, centre) + (corner.tip * zoom);
			const float				 left = static_cast<float>(x);
			const float				 top = static_cast<float>(y);
			std::vector<cedar::Vec2> kept = {{left, top}, {left + 1.0F, top}, {left + 1.0F, top + 1.0F}, {left, top + 1.0F}};
			for (const float sign : {1.0F, -1.0F}) {
				const cedar::Vec2		 normal = corner.outward(corner.along(sign));
				std::vector<cedar::Vec2> cut;
				for (size_t index = 0; index < kept.size(); ++index) {
					const cedar::Vec2 from = kept[index];
					const cedar::Vec2 to = kept[(index + 1) % kept.size()];
					const float		  fromOut = glm::dot(from - tip, normal);
					const float		  toOut = glm::dot(to - tip, normal);
					if (fromOut <= 0.0F) {
						cut.push_back(from);
					}
					if ((fromOut < 0.0F && toOut > 0.0F) || (fromOut > 0.0F && toOut < 0.0F)) {
						cut.push_back(from + ((to - from) * (fromOut / (fromOut - toOut))));
					}
				}
				kept = std::move(cut);
			}
			float doubled = 0.0F;
			for (size_t index = 0; index < kept.size(); ++index) {
				const cedar::Vec2 from = kept[index];
				const cedar::Vec2 to = kept[(index + 1) % kept.size()];
				doubled += (from.x * to.y) - (to.x * from.y);
			}
			return std::abs(doubled) * 0.5F;
		}

		GLFWwindow*			 window = nullptr;
		RenderTarget		 target;
		std::vector<uint8_t> pixels;
	};

	TEST_F(EdgeCoverageTest, AnEdgeRampsOverOnePixelWhetherItsStripIsOnePixelWideOrEight) {
		for (const float degrees : {30.0F, 45.0F, 117.0F}) {
			const cedar::Vec2 outward = direction(degrees);
			const bool		  acrossColumns = std::abs(outward.x) >= std::abs(outward.y);
			const int		  step = (acrossColumns ? outward.x : outward.y) > 0.0F ? 1 : -1;
			for (const float zoom : {1.0F, 8.0F}) {
				SCOPED_TRACE(testing::Message() << degrees << " degrees, a strip " << zoom * kStripWidth << " px wide");
				render(halfPlane(outward, color(kInk)), zoom, cedar::Color(0.0F, 0.0F, 0.0F, 0.0F));
				if (HasFatalFailure()) {
					return;
				}
				int partial = 0;
				for (int y = 0; y < kSize; ++y) {
					for (int x = 0; x < kSize; ++x) {
						const float distance = outside(x, y, outward);
						const int	alpha = pixel(x, y)[3];
						// The ramp is the pixel round the edge and no wider, at either width.
						EXPECT_NEAR(alpha, 255.0F * coverage(distance, zoom * kStripWidth), 3.0F) << x << ", " << y;
						if (distance <= -0.52F) {
							EXPECT_EQ(alpha, 255) << x << ", " << y;
						}
						if (distance >= 0.52F) {
							EXPECT_EQ(alpha, 0) << x << ", " << y;
						}
						if (std::abs(distance) < 0.4F) {
							EXPECT_GT(alpha, 0) << x << ", " << y;
							EXPECT_LT(alpha, 255) << x << ", " << y;
							++partial;
						}
						// Stepping outward, it never rises.
						const int nextX = acrossColumns ? x + step : x;
						const int nextY = acrossColumns ? y : y + step;
						if (nextX >= 0 && nextX < kSize && nextY >= 0 && nextY < kSize) {
							EXPECT_LE(pixel(nextX, nextY)[3], alpha) << x << ", " << y;
						}
					}
				}
				EXPECT_GT(partial, kSize / 2); // the edge crosses the whole target
			}
		}
	}

	TEST_F(EdgeCoverageTest, EveryChannelStaysBetweenTheMeshsColourAndWhatIsUnderIt) {
		const cedar::Vec2 outward = direction(30.0F);
		for (const float zoom : {0.25F, 1.0F, 8.0F}) {
			SCOPED_TRACE(testing::Message() << "a strip " << zoom * kStripWidth << " px wide");
			render(halfPlane(outward, color(kInk)), zoom, color(kPaper));
			if (HasFatalFailure()) {
				return;
			}
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					const std::array<int, 4> drawn = pixel(x, y);
					const float				 cover = coverage(outside(x, y, outward), zoom * kStripWidth);
					for (size_t channel = 0; channel < 4; ++channel) {
						EXPECT_GE(drawn[channel], std::min(kInk[channel], kPaper[channel])) << x << ", " << y << " channel " << channel;
						EXPECT_LE(drawn[channel], std::max(kInk[channel], kPaper[channel])) << x << ", " << y << " channel " << channel;
						const float mixed =
							(static_cast<float>(kInk[channel]) * cover) + (static_cast<float>(kPaper[channel]) * (1.0F - cover));
						// A strip under a pixel wide ramps four times as steeply here, so where the
						// rasteriser snaps a vertex shows more.
						EXPECT_NEAR(drawn[channel], mixed, zoom < 1.0F ? 8.0F : 3.0F) << x << ", " << y << " channel " << channel;
					}
				}
			}
		}
	}

	TEST_F(EdgeCoverageTest, AStripUnderAPixelWideLeavesNoHoleAndNothingPastIt) {
		const cedar::Vec2 outward = direction(45.0F);
		render(halfPlane(outward, color(kInk)), 0.25F, cedar::Color(0.0F, 0.0F, 0.0F, 0.0F));
		ASSERT_FALSE(HasFatalFailure());
		for (int y = 0; y < kSize; ++y) {
			for (int x = 0; x < kSize; ++x) {
				const float				 distance = outside(x, y, outward);
				const std::array<int, 4> drawn = pixel(x, y);
				if (distance <= -0.15F) {
					EXPECT_EQ(drawn, kInk) << x << ", " << y;
				}
				if (distance >= 0.15F) {
					EXPECT_EQ(drawn[3], 0) << x << ", " << y;
				}
			}
		}
	}

	TEST_F(EdgeCoverageTest, ATranslucentMeshKeepsItsAlphaUnderTheEdgeAndStaysPremultiplied) {
		const cedar::Vec2		 outward = direction(30.0F);
		const std::array<int, 4> glass = {kInk[0], kInk[1], kInk[2], 102}; // 0.4
		for (const float zoom : {1.0F, 8.0F}) {
			SCOPED_TRACE(testing::Message() << "a strip " << zoom * kStripWidth << " px wide");
			render(halfPlane(outward, color(glass)), zoom, cedar::Color(0.0F, 0.0F, 0.0F, 0.0F));
			if (HasFatalFailure()) {
				return;
			}
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					const std::array<int, 4> drawn = pixel(x, y);
					const float				 alpha = 102.0F * coverage(outside(x, y, outward), zoom * kStripWidth);
					EXPECT_NEAR(drawn[3], alpha, 2.0F) << x << ", " << y;
					// Each colour channel is the mesh's times the alpha that came out: no pixel
					// darker or brighter than its coverage of the one colour.
					for (size_t channel = 0; channel < 3; ++channel) {
						EXPECT_NEAR(drawn[channel], static_cast<float>(kInk[channel] * drawn[3]) / 255.0F, 1.01F)
							<< x << ", " << y << " channel " << channel;
					}
				}
			}
		}
	}

	TEST_F(EdgeCoverageTest, AMeshWithNoEdgeSidesDrawsAsOneWhoseSidesAreAllZero) {
		// Translucent, each corner its own colour, the edge at an angle: the hard-edged draw every
		// mesh without sides gets.
		const cedar::Vec2	   outward = direction(30.0F);
		cedar::TessellatedMesh plain = halfPlane(outward, color(kInk), false);
		plain.colors = {
			{1.0F, 0.2F, 0.1F, 0.9F},
			{0.1F, 0.8F, 0.3F, 0.35F},
			{0.2F, 0.3F, 1.0F, 0.6F},
			{0.9F, 0.9F, 0.2F, 1.0F},
			{0.5F, 0.1F, 0.7F, 0.75F},
			{0.3F, 0.6F, 0.6F, 0.15F},
		};
		const cedar::Color clear(0.0F, 0.0F, 0.0F, 0.0F);
		render(plain, 3.0F, clear);
		ASSERT_FALSE(HasFatalFailure());
		const std::vector<uint8_t> unused = pixels;

		// Its edge is the triangles' own, the strip's outer side: a pixel is the mesh's or it
		// isn't, by its centre.
		const float half = kStripWidth * 0.5F * 3.0F;
		for (int y = 0; y < kSize; ++y) {
			for (int x = 0; x < kSize; ++x) {
				const float distance = outside(x, y, outward) - half;
				if (distance > 0.01F) {
					EXPECT_EQ(pixel(x, y)[3], 0) << x << ", " << y;
				}
				if (distance < -0.01F) {
					EXPECT_GT(pixel(x, y)[3], 30) << x << ", " << y;
				}
			}
		}

		cedar::TessellatedMesh zeroed = plain;
		zeroed.edgeSides.assign(zeroed.vertices.size(), 0.0F);
		render(zeroed, 3.0F, clear);
		ASSERT_FALSE(HasFatalFailure());
		EXPECT_EQ(pixels, unused);

		// Sides that stop short of the vertices leave the rest at 0.
		zeroed.edgeSides.resize(2);
		render(zeroed, 3.0F, clear);
		ASSERT_FALSE(HasFatalFailure());
		EXPECT_EQ(pixels, unused);
	}

	TEST_F(EdgeCoverageTest, ATriangleWhoseSideStandsStillIsCoveredBelowAHalfAndEmptyAbove) {
		// One side at all three corners: it changes nowhere, so there is no slope to divide by.
		const auto draw = [&](float side) {
			cedar::TessellatedMesh mesh;
			mesh.vertices = {{-kReach, -kReach}, {kReach, -kReach}, {0.0F, kReach}};
			mesh.colors.assign(3, color(kInk));
			mesh.indices = {0, 1, 2};
			mesh.edgeSides.assign(3, side);
			render(mesh, 1.0F, cedar::Color(0.0F, 0.0F, 0.0F, 0.0F));
			return pixel(kSize / 2, kSize / 4);
		};
		EXPECT_EQ(draw(0.0F), kInk);
		EXPECT_EQ(draw(0.25F), kInk);
		EXPECT_EQ(draw(0.75F)[3], 0);
		EXPECT_EQ(draw(1.0F)[3], 0);
		// On the edge itself the pixel is half covered, give or take what interpolating three equal
		// values leaves; a division by zero would have made it empty or full.
		const int onTheEdge = draw(0.5F)[3];
		EXPECT_GT(onTheEdge, 96);
		EXPECT_LT(onTheEdge, 160);
	}

	// A fragment in a strip knows its own edge alone, so at a corner a pixel takes the share the
	// nearer edge's half plane would leave it, which the other edge then cuts: the corner draws
	// fuller than it is, by more the sharper it is, over the pixels that hold its tip. The bounds
	// are what these placements measure (0.25 and 1 pixel over a tenth at 90 degrees, 0.43, 2 over a
	// quarter and 3 over a tenth at 30) and a margin, the same at either strip width.
	TEST_F(EdgeCoverageTest, AMitredCornerIsWithinItsBoundOfItsTrueCoverageAndOnlyRoundItsTip) {
		struct Bound {
			float degrees;
			float worst;	   // the most any pixel's coverage is off its true share
			int	  overQuarter; // how many pixels may be off by more than a quarter
			int	  overTenth;   // and by more than a tenth
			float reach;	   // past this many pixels from the tip a pixel is as true as on a straight edge
		};
		constexpr float kStraight = 0.06F; // a slanted straight edge's ramp against its area
		const float		centre = static_cast<float>(kSize) * 0.5F;
		for (const Bound& bound : {Bound{90.0F, 0.3F, 1, 2, 1.5F}, Bound{30.0F, 0.5F, 3, 4, 2.5F}}) {
			for (const float zoom : {1.0F, 8.0F}) {
				for (const float inwardDegrees : {0.0F, 45.0F, 73.0F, 311.0F}) {
					// The tip on a pixel's corner, on its centre, and off both.
					for (const cedar::Vec2 offset : {cedar::Vec2(0.0F, 0.0F), cedar::Vec2(0.5F, 0.5F), cedar::Vec2(0.25F, 0.75F)}) {
						SCOPED_TRACE(
							testing::Message() << "a " << bound.degrees << " degree corner, a strip " << zoom * kStripWidth
											   << " px wide, opening towards " << inwardDegrees << " degrees, its tip (" << offset.x << ", "
											   << offset.y << ") off the centre"
						);
						const Corner corner{.tip = offset / zoom, .inward = direction(inwardDegrees), .degrees = bound.degrees};
						render(mitredCorner(corner, color(kInk)), zoom, color(kPaper));
						if (HasFatalFailure()) {
							return;
						}
						int overQuarter = 0;
						int overTenth = 0;
						for (int y = 0; y < kSize; ++y) {
							for (int x = 0; x < kSize; ++x) {
								const std::array<int, 4> drawn = pixel(x, y);
								for (size_t channel = 0; channel < 4; ++channel) {
									EXPECT_GE(drawn[channel], std::min(kInk[channel], kPaper[channel]))
										<< x << ", " << y << " channel " << channel;
									EXPECT_LE(drawn[channel], std::max(kInk[channel], kPaper[channel]))
										<< x << ", " << y << " channel " << channel;
								}
								// Blue runs from the paper's 26 to the ink's 255: the widest of the three.
								const float cover = static_cast<float>(drawn[2] - kPaper[2]) / static_cast<float>(kInk[2] - kPaper[2]);
								const float over = cover - cornerCoverage(x, y, corner, zoom);
								const float fromTip = glm::length(
									cedar::Vec2(static_cast<float>(x) + 0.5F - centre, static_cast<float>(y) + 0.5F - centre) - offset
								);
								EXPECT_LE(over, fromTip > bound.reach ? kStraight : bound.worst) << x << ", " << y;
								EXPECT_GE(over, -kStraight) << x << ", " << y; // never thinner than the corner
								overQuarter += over > 0.25F ? 1 : 0;
								overTenth += over > 0.1F ? 1 : 0;
							}
						}
						EXPECT_LE(overQuarter, bound.overQuarter);
						EXPECT_LE(overTenth, bound.overTenth);
					}
				}
			}
		}
	}

} // namespace cedar
