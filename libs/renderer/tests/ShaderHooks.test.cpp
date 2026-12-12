// The hook mechanism end to end: cedar_base_shader() assembled tests/hooks/offset.vert.glsl into the
// base shader (offset_hook_shader), tests/stretch_hooks/stretch.vert.glsl into another
// (stretch_hook_shader) and tests/fill_hooks/stripes.frag.glsl into a third (stripes_shader), and an
// instanced mesh or a rect is drawn through each into a RenderTarget on a hidden GL 3.3 core
// context and read back; skipped where none can be made (headless CI). The camera puts world
// (x, y) at pixel (x, y).

#include "cedar/backend/gl/GLBackend.h"
#include "cedar/primitives/Primitives.h"
#include "cedar/resources/RenderTarget.h"
#include "cedar/vector/Types.h"
#include "generated/OffsetHookShader.h"
#include "generated/StretchHookShader.h"
#include "generated/StripesShader.h"

#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <glm/geometric.hpp>
#include <glm/gtc/packing.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <span>
#include <vector>

namespace cedar {

	// The block offset.vert.glsl declares, member for member, checked against what the build
	// reflected from the shader.
	struct OffsetUniforms {
		cedar::Vec2 local{0.0F, 0.0F};
		cedar::Vec2 world{0.0F, 0.0F};
	};
	static_assert(sizeof(OffsetUniforms) == offset_hook_shader::kOffset.size);
	static_assert(std::size(offset_hook_shader::kOffsetMembers) == 2);
	static_assert(offsetof(OffsetUniforms, local) == offset_hook_shader::kOffsetLocal.offset);
	static_assert(sizeof(OffsetUniforms::local) == offset_hook_shader::kOffsetLocal.size);
	static_assert(offsetof(OffsetUniforms, world) == offset_hook_shader::kOffsetWorld.offset);
	static_assert(sizeof(OffsetUniforms::world) == offset_hook_shader::kOffsetWorld.size);
	static_assert(offset_hook_shader::kOffset.binding == 1);

	// The block stretch.vert.glsl declares.
	struct StretchUniforms {
		cedar::Vec2 across{0.0F, 0.0F};
		cedar::Vec2 down{0.0F, 0.0F};
	};
	static_assert(sizeof(StretchUniforms) == stretch_hook_shader::kStretch.size);
	static_assert(offsetof(StretchUniforms, across) == stretch_hook_shader::kStretchAcross.offset);
	static_assert(offsetof(StretchUniforms, down) == stretch_hook_shader::kStretchDown.offset);

	// stripes.frag.glsl's block, padded to its std140 size.
	struct StripesUniforms {
		float shift = 0.0F;
		float padding[3] = {}; // NOLINT(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays)
	};
	static_assert(sizeof(StripesUniforms) == stripes_shader::kStripes.size);
	static_assert(offsetof(StripesUniforms, shift) == stripes_shader::kStripesShift.offset);
	static_assert(stripes_shader::kStripesFill.index == 1);

	// The renderer started on `shader` on a hidden GL 3.3 core context, drawing into a kSize square target.
	class HookShaderTest : public ::testing::Test {
	  protected:
		static constexpr int kSize = 32;

		explicit HookShaderTest(const backend::ShaderSource& (*source)())
			: shader(source) {}

		void SetUp() override {
			if (glfwInit() != GLFW_TRUE) {
				GTEST_SKIP() << "GLFW initialization failed (no display available in CI)";
			}
			glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
			glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
			glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
			window = glfwCreateWindow(kSize, kSize, "shader-hooks", nullptr, nullptr);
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
			Primitives::init(std::move(gl), shader());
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

		// Run `draw` into the target over transparent, then read it back.
		template <typename Draw>
		void render(Draw draw) {
			target.begin();
			Primitives::clear(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F));
			Primitives::beginFrame();
			draw();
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

		// Whether the pixel at (x, y) is covered.
		bool lit(int x, int y) const { return pixel(x, y)[3] == 255; }

		int litCount() const {
			int count = 0;
			for (size_t i = 3; i < pixels.size(); i += 4) {
				count += pixels[i] == 255 ? 1 : 0;
			}
			return count;
		}

		GLFWwindow*			 window = nullptr;
		RenderTarget		 target;
		std::vector<uint8_t> pixels;

	  private:
		const backend::ShaderSource& (*shader)();
	};

	class ShaderHooksTest : public HookShaderTest {
	  protected:
		ShaderHooksTest()
			: HookShaderTest(offset_hook_shader::source) {}

		void SetUp() override {
			HookShaderTest::SetUp();
			if (IsSkipped() || HasFatalFailure()) {
				return;
			}
			cedar::TessellatedMesh unit;
			unit.vertices = {{0.0F, 0.0F}, {1.0F, 0.0F}, {1.0F, 1.0F}, {0.0F, 1.0F}};
			unit.indices = {0, 1, 2, 0, 2, 3};
			mesh = Primitives::uploadInstancedMesh(unit, 1);
			ASSERT_TRUE(mesh.isValid());
		}

		void TearDown() override {
			mesh = InstancedMeshHandle();
			HookShaderTest::TearDown();
		}

		// The unit square at world `position`, `scale` times its size.
		void square(cedar::Vec2 position, float scale = 1.0F) const {
			const InstanceData instance(position, 0.0F, scale, cedar::Vec4(1.0F));
			const float		   half = static_cast<float>(kSize) * 0.5F;
			Primitives::drawInstanced(mesh, &instance, 1, {.position = {half, half}});
		}

		static void offsets(const OffsetUniforms& values) {
			Primitives::setHookUniforms(offset_hook_shader::kOffset, std::as_bytes(std::span(&values, 1)));
		}

		InstancedMeshHandle mesh;
	};

	TEST_F(ShaderHooksTest, AZeroedBlockLeavesEveryVertexWhereItWas) {
		render([&] { square({4.0F, 4.0F}); });
		EXPECT_TRUE(lit(4, 4));
		EXPECT_EQ(litCount(), 1);
	}

	TEST_F(ShaderHooksTest, TheWorldPointMovesTheInstanceAfterItsTransform) {
		render([&] {
			offsets({.world = {5.0F, 3.0F}});
			square({4.0F, 4.0F}, 2.0F);
		});
		EXPECT_FALSE(lit(4, 4));
		EXPECT_TRUE(lit(9, 7));
		EXPECT_TRUE(lit(10, 8));
		EXPECT_EQ(litCount(), 4);
	}

	TEST_F(ShaderHooksTest, TheLocalPointMovesItInMeshSpaceSoTheScaleApplies) {
		render([&] {
			offsets({.local = {2.0F, 1.0F}});
			square({4.0F, 4.0F}, 3.0F);
		});
		// A 3 x 3 square, moved by (2, 1) * 3.
		EXPECT_FALSE(lit(4, 4));
		EXPECT_TRUE(lit(10, 7));
		EXPECT_TRUE(lit(12, 9));
		EXPECT_FALSE(lit(13, 10));
		EXPECT_EQ(litCount(), 9);
	}

	TEST_F(ShaderHooksTest, ADrawKeepsTheValuesItWasIssuedWith) {
		render([&] {
			square({4.0F, 4.0F});
			offsets({.world = {10.0F, 0.0F}});
			square({4.0F, 20.0F});
			const OffsetUniforms back{.world = {0.0F, 2.0F}};
			Primitives::setHookUniforms("offset", std::as_bytes(std::span(&back, 1)));
			square({20.0F, 4.0F});
		});
		EXPECT_TRUE(lit(4, 4));	  // before any offset
		EXPECT_TRUE(lit(14, 20)); // the second set
		EXPECT_TRUE(lit(20, 6));  // the third, by name
		EXPECT_EQ(litCount(), 3);
	}

	TEST_F(ShaderHooksTest, ValuesOfTheWrongSizeAreIgnored) {
		render([&] {
			const cedar::Vec2 half{5.0F, 5.0F};
			Primitives::setHookUniforms(offset_hook_shader::kOffset, std::as_bytes(std::span(&half, 1)));
			Primitives::setHookUniforms("no_such_hook", std::as_bytes(std::span(&half, 1)));
			square({4.0F, 4.0F});
		});
		EXPECT_TRUE(lit(4, 4));
		EXPECT_EQ(litCount(), 1);
	}

	TEST_F(ShaderHooksTest, AnEdgeStripAHookMovesStillRampsOverThePixelRoundItsEdge) {
		// Columns 0 to 8 solid, then a strip four wide whose edge is at x = 10 (docs/edge-coverage.md).
		cedar::TessellatedMesh bar;
		const float			   height = static_cast<float>(kSize);
		bar.vertices = {{0.0F, 0.0F}, {8.0F, 0.0F}, {8.0F, height}, {0.0F, height}, {12.0F, 0.0F}, {12.0F, height}};
		bar.indices = {0, 1, 2, 0, 2, 3, 1, 4, 5, 1, 5, 2};
		bar.edgeSides = {0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 1.0F};
		InstancedMeshHandle edged = Primitives::uploadInstancedMesh(bar, 1);
		ASSERT_TRUE(edged.isValid());
		const InstanceData instance;
		const float		   half = static_cast<float>(kSize) * 0.5F;
		render([&] {
			// The hooks move the edge to x = 15.5, the centre of column 15.
			offsets({.local = {2.0F, 0.0F}, .world = {3.5F, 0.0F}});
			Primitives::drawInstanced(edged, &instance, 1, {.position = {half, half}});
		});
		EXPECT_EQ(pixel(13, 16)[3], 255);
		EXPECT_EQ(pixel(14, 16)[3], 255);
		EXPECT_NEAR(pixel(15, 16)[3], 128, 3);
		EXPECT_EQ(pixel(16, 16)[3], 0);
		EXPECT_EQ(pixel(17, 16)[3], 0); // inside the strip still, and past the edge
	}

	class StretchHookTest : public HookShaderTest {
	  protected:
		StretchHookTest()
			: HookShaderTest(stretch_hook_shader::source) {}
	};

	TEST_F(StretchHookTest, AnEdgeStripAHookStretchesUnequallyAndShearsStillRampsOverOnePixel) {
		// Columns 0 to 8 solid, then a strip four wide whose edge is at x = 10 (docs/edge-coverage.md).
		cedar::TessellatedMesh bar;
		const float			   height = static_cast<float>(kSize);
		bar.vertices = {{0.0F, 0.0F}, {8.0F, 0.0F}, {8.0F, height}, {0.0F, height}, {12.0F, 0.0F}, {12.0F, height}};
		bar.indices = {0, 1, 2, 0, 2, 3, 1, 4, 5, 1, 5, 2};
		bar.edgeSides = {0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 1.0F};
		InstancedMeshHandle edged = Primitives::uploadInstancedMesh(bar, 1);
		ASSERT_TRUE(edged.isValid());
		const InstanceData instance;
		const float		   half = static_cast<float>(kSize) * 0.5F;
		// The hook sends (x, y) to (1.5x + 0.25y, 2y): half as wide again, twice as tall, and leaning.
		// The edge lands on x = 15 + y / 8 and the strip is six pixels wide across it.
		const StretchUniforms stretch{.across = {0.5F, 0.25F}, .down = {0.0F, 1.0F}};
		render([&] {
			Primitives::setHookUniforms(stretch_hook_shader::kStretch, std::as_bytes(std::span(&stretch, 1)));
			Primitives::drawInstanced(edged, &instance, 1, {.position = {half, half}});
		});
		const cedar::Vec2 outward = glm::normalize(cedar::Vec2(1.0F, -0.125F));
		int				  partial = 0;
		for (int y = 0; y < kSize; ++y) {
			// From column 8 on: the bar's own left side, which has no strip, leans in as far as column 4.
			for (int x = 8; x < kSize; ++x) {
				const float distance = glm::dot(cedar::Vec2(static_cast<float>(x) + 0.5F - 15.0F, static_cast<float>(y) + 0.5F), outward);
				const int	alpha = pixel(x, y)[3];
				EXPECT_NEAR(alpha, 255.0F * std::clamp(0.5F - distance, 0.0F, 1.0F), 3.0F) << x << ", " << y;
				if (distance <= -0.52F) {
					EXPECT_EQ(alpha, 255) << x << ", " << y;
				}
				if (distance >= 0.52F) {
					EXPECT_EQ(alpha, 0) << x << ", " << y;
				}
				partial += alpha > 0 && alpha < 255 ? 1 : 0;
			}
		}
		EXPECT_GT(partial, kSize / 2); // the edge crosses the whole target
	}

	// stripes.frag.glsl over opaque red and blue, four units a stripe. Its pixels a stripe's edge
	// doesn't cross are exactly one colour; the rects' own edges ramp over a pixel, so the checks
	// keep off them.
	class FillHooksTest : public HookShaderTest {
	  protected:
		static constexpr std::array<int, 4> kRed = {255, 0, 0, 255};
		static constexpr std::array<int, 4> kBlue = {0, 0, 255, 255};
		static constexpr std::array<int, 4> kWhite = {255, 255, 255, 255};
		static constexpr std::array<int, 4> kClear = {0, 0, 0, 0};

		FillHooksTest()
			: HookShaderTest(stripes_shader::source) {}

		static Primitives::Fill stripes(float width) {
			return {
				.hook = &stripes_shader::kStripesFill,
				.params = {
					glm::packUnorm4x8(glm::vec4(1.0F, 0.0F, 0.0F, 1.0F)),
					glm::packUnorm4x8(glm::vec4(0.0F, 0.0F, 1.0F, 1.0F)),
					std::bit_cast<uint32_t>(width)
				},
			};
		}

		static void shift(float by) {
			const StripesUniforms values{.shift = by};
			Primitives::setHookUniforms(stripes_shader::kStripes, std::as_bytes(std::span(&values, 1)));
		}

		// Each channel within one of `expected`'s.
		void expectPixel(int x, int y, const std::array<int, 4>& expected) const {
			const std::array<int, 4> actual = pixel(x, y);
			for (size_t c = 0; c < 4; ++c) {
				EXPECT_LE(std::abs(actual[c] - expected[c]), 1) << "pixel (" << x << ", " << y << ") channel " << c;
			}
		}
	};

	TEST_F(FillHooksTest, TheStripesAreTheColoursItsParamsGiveAndAPlainRectKeepsItsFill) {
		render([&] {
			Primitives::drawRect({.bounds = {0.0F, 0.0F, 32.0F, 16.0F}, .style = {.fill = cedar::Color::white()}, .fill = stripes(4.0F)});
			Primitives::drawRect({.bounds = {0.0F, 16.0F, 32.0F, 16.0F}, .style = {.fill = cedar::Color::white()}});
		});
		// Centres at x + 0.5: stripe 0 is [0, 4), red, stripe 1 [4, 8), blue, and so on.
		expectPixel(1, 8, kRed);
		expectPixel(3, 8, kRed);
		expectPixel(4, 8, kBlue);
		expectPixel(7, 8, kBlue);
		expectPixel(9, 8, kRed);
		expectPixel(29, 8, kBlue);
		expectPixel(9, 24, kWhite);
	}

	TEST_F(FillHooksTest, ItsBlockShiftsItAndAPixelOnAnEdgeIsHalfEachColour) {
		render([&] {
			shift(0.5F);
			Primitives::drawRect({.bounds = {0.0F, 0.0F, 32.0F, 32.0F}, .style = {.fill = cedar::Color::white()}, .fill = stripes(4.0F)});
		});
		// Edges at 0.5, 4.5, 8.5: the centre 4.5 is on one, so pixelSize is one pixel there.
		expectPixel(2, 16, kRed);
		expectPixel(4, 16, {128, 0, 128, 255});
		expectPixel(6, 16, kBlue);
	}

	TEST_F(FillHooksTest, ARectDrawnBeforeItsBlockChangesKeepsTheValuesItWasDrawnUnder) {
		render([&] {
			Primitives::drawRect({.bounds = {0.0F, 0.0F, 32.0F, 16.0F}, .style = {.fill = cedar::Color::white()}, .fill = stripes(4.0F)});
			shift(4.0F);
			Primitives::drawRect({.bounds = {0.0F, 16.0F, 32.0F, 16.0F}, .style = {.fill = cedar::Color::white()}, .fill = stripes(4.0F)});
		});
		expectPixel(1, 8, kRed);
		expectPixel(1, 24, kBlue); // shifted a stripe
	}

	TEST_F(FillHooksTest, TheBorderCornersAndClipLieOverTheHookAsOverAFlatFill) {
		render([&] {
			Primitives::pushClip({0.0F, 0.0F, 16.0F, 32.0F});
			Primitives::drawRect(
				{.bounds = {0.0F, 0.0F, 32.0F, 32.0F},
				 .style =
					 {.fill = cedar::Color::white(),
					  .border =
						  cedar::BorderStyle{
							  .color = cedar::Color::white(), .width = 4.0F, .cornerRadius = 8.0F, .position = cedar::BorderPosition::Inside
						  }},
				 .fill = stripes(4.0F)}
			);
			Primitives::popClip();
		});
		expectPixel(2, 16, kWhite); // the border's band, inside the edge
		expectPixel(5, 16, kBlue);	// past it, the hook
		expectPixel(13, 16, kBlue);
		expectPixel(0, 0, kClear);	 // the rounded corner
		expectPixel(20, 16, kClear); // the clip
	}

} // namespace cedar
