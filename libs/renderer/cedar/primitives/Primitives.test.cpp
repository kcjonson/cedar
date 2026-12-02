// What the base shader writes, drawn through Primitives into a RenderTarget
// against a hidden GL 3.3 core context and read back; skipped where no context
// can be made (headless CI). Output is premultiplied: a colour c at coverage a
// over transparent stores (c * a, a), and an additive draw adds c * a and leaves
// the destination's alpha alone.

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
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <optional>
#include <vector>

namespace cedar {

	class PrimitivesDrawTest : public ::testing::Test {
	  protected:
		static constexpr int kSize = 32;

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
			// The GL backend initialises GLEW on this context
			std::unique_ptr<backend::gl::GLBackend> gl = backend::gl::GLBackend::create();
			if (gl == nullptr) {
				glfwDestroyWindow(window);
				window = nullptr;
				glfwTerminate();
				GTEST_SKIP() << "GLEW initialization failed";
			}
			Primitives::init(std::move(gl), base_shader::source());
			glViewport(0, 0, kSize, kSize);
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

		// Clear `into` to `background` and run `draw` into it as one frame.
		template <typename Draw>
		static void drawInto(RenderTarget& into, const cedar::Color& background, Draw draw) {
			into.begin();
			Primitives::setViewport(into.width(), into.height());
			Primitives::clear(background);
			Primitives::beginFrame();
			draw();
			Primitives::endFrame();
			into.end();
		}

		// The same into the fixture's target, then read it back.
		template <typename Draw>
		void render(const cedar::Color& background, Draw draw) {
			drawInto(target, background, draw);
			pixels.assign(static_cast<size_t>(kSize) * kSize * 4, 0);
			target.readPixels(pixels);
		}

		// The pixel at screen position (x, y), y down; readPixels rows run bottom up.
		std::array<int, 4> pixel(int x, int y) const {
			const size_t i = ((static_cast<size_t>(kSize - 1 - y) * kSize) + static_cast<size_t>(x)) * 4;
			return {pixels[i], pixels[i + 1], pixels[i + 2], pixels[i + 3]};
		}

		// Within `tolerance` per channel: the GPU may round 127.5 either way.
		static void expectNear(const std::array<int, 4>& actual, const std::array<int, 4>& expected, int tolerance = 1) {
			for (size_t c = 0; c < 4; ++c) {
				EXPECT_LE(std::abs(actual[c] - expected[c]), tolerance)
					<< "channel " << c << ": " << actual[0] << "," << actual[1] << "," << actual[2] << "," << actual[3];
			}
		}

		static void fill(const cedar::Color& color, Primitives::BlendMode blend) {
			Primitives::drawRect(
				{.bounds = {0.0F, 0.0F, static_cast<float>(kSize), static_cast<float>(kSize)}, .style = {.fill = color}, .blend = blend}
			);
		}

		GLFWwindow*			 window = nullptr;
		RenderTarget		 target;
		std::vector<uint8_t> pixels;
	};

	TEST_F(PrimitivesDrawTest, AlphaOverTransparentStoresPremultipliedColourAndPlainAlpha) {
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [] { fill({1.0F, 0.5F, 0.0F, 0.5F}, Primitives::BlendMode::Alpha); });
		// Straight blending (SRC_ALPHA, ONE_MINUS_SRC_ALPHA) stored alpha 0.5 * 0.5 here.
		expectNear(pixel(16, 16), {128, 64, 0, 128});
	}

	TEST_F(PrimitivesDrawTest, AlphaOverOpaqueIsOver) {
		render(cedar::Color(0.0F, 0.0F, 1.0F, 1.0F), [] { fill({1.0F, 0.0F, 0.0F, 0.5F}, Primitives::BlendMode::Alpha); });
		expectNear(pixel(16, 16), {128, 0, 128, 255});
	}

	TEST_F(PrimitivesDrawTest, AdditiveAddsColourAndKeepsTheDestinationAlpha) {
		render(cedar::Color(0.2F, 0.2F, 0.2F, 1.0F), [] { fill({0.0F, 1.0F, 0.0F, 0.5F}, Primitives::BlendMode::Additive); });
		expectNear(pixel(16, 16), {51, 179, 51, 255});

		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [] { fill({0.0F, 1.0F, 0.0F, 0.5F}, Primitives::BlendMode::Additive); });
		expectNear(pixel(16, 16), {0, 128, 0, 0});
	}

	TEST_F(PrimitivesDrawTest, AlphaAndAdditiveInterleavedDrawInOrder) {
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [] {
			fill({1.0F, 0.0F, 0.0F, 1.0F}, Primitives::BlendMode::Alpha);
			fill({0.0F, 0.0F, 1.0F, 0.5F}, Primitives::BlendMode::Additive);
			fill({0.0F, 1.0F, 0.0F, 0.5F}, Primitives::BlendMode::Alpha);
		});
		// Red, plus half blue, then half green over that.
		expectNear(pixel(16, 16), {128, 128, 64, 255});
	}

	TEST_F(PrimitivesDrawTest, ImageSamplesPremultipliedTexelsUnderItsTint) {
		const std::array<uint8_t, 16> texels = {100, 50, 0, 200, 100, 50, 0, 200, 100, 50, 0, 200, 100, 50, 0, 200};
		const Texture				  owner = Primitives::createTexture({.width = 2, .height = 2, .pixels = texels.data()});
		const TextureHandle			  texture = owner.handle();
		ASSERT_TRUE(texture.isValid());
		const cedar::Rect bounds{0.0F, 0.0F, static_cast<float>(kSize), static_cast<float>(kSize)};

		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] { Primitives::drawImage({.texture = texture, .bounds = bounds}); });
		expectNear(pixel(16, 16), {100, 50, 0, 200});

		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			Primitives::drawImage({.texture = texture, .bounds = bounds, .tint = {1.0F, 1.0F, 1.0F, 0.5F}});
		});
		expectNear(pixel(16, 16), {50, 25, 0, 100});
	}

	TEST_F(PrimitivesDrawTest, AGradientInterpolatesItsCornersPremultiplied) {
		// Red to transparent blue, left to right: midway it is half red, not half purple.
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [] {
			Primitives::drawRect(
				{.bounds = {0.0F, 0.0F, static_cast<float>(kSize), static_cast<float>(kSize)},
				 .style = {
					 .gradient = cedar::LinearGradient{.from = {1.0F, 0.0F, 0.0F, 1.0F}, .to = {0.0F, 0.0F, 1.0F, 0.0F}, .horizontal = true}
				 }}
			);
		});
		const std::array<int, 4> middle = pixel(16, 16);
		EXPECT_NEAR(middle[0], 123, 3);
		EXPECT_LE(middle[2], 1);
		EXPECT_NEAR(middle[3], 123, 3);
	}

	TEST_F(PrimitivesDrawTest, ACornerRadiusCutsItsCorner) {
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [] {
			Primitives::drawRect(
				{.bounds = {0.0F, 0.0F, static_cast<float>(kSize), static_cast<float>(kSize)},
				 .style = {.fill = cedar::Color::white(), .border = cedar::BorderStyle{.width = 0.0F, .cornerRadius = 10.0F}}}
			);
		});
		expectNear(pixel(0, 0), {0, 0, 0, 0});
		expectNear(pixel(31, 31), {0, 0, 0, 0});
		expectNear(pixel(16, 16), {255, 255, 255, 255});
		expectNear(pixel(16, 1), {255, 255, 255, 255});
	}

	TEST_F(PrimitivesDrawTest, AShadowFadesAcrossItsBlurCentredOnTheEdge) {
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [] {
			Primitives::drawRect(
				{.bounds = {8.0F, 8.0F, 16.0F, 16.0F},
				 .style = {.fill = {1.0F, 1.0F, 1.0F, 0.0F}, .boxShadow = cedar::BoxShadow{.color = cedar::Color::white(), .blur = 4.0F}}}
			);
		});
		expectNear(pixel(16, 16), {255, 255, 255, 255});
		expectNear(pixel(1, 1), {0, 0, 0, 0});
		const int edge = pixel(8, 16)[3];
		EXPECT_GT(edge, 100);
		EXPECT_LT(edge, 200);
		EXPECT_LT(pixel(5, 16)[3], edge);
	}

	TEST_F(PrimitivesDrawTest, ACirclesShadowFadesAsARectsAndAPolygonsFadesOutsideItsOutline) {
		const cedar::Color	   clear(0.0F, 0.0F, 0.0F, 0.0F);
		const cedar::BoxShadow shadow{.color = cedar::Color::white(), .blur = 4.0F};
		render(clear, [&] {
			Primitives::drawCircle({.center = {16.0F, 16.0F}, .radius = 6.0F, .style = {.fill = clear, .shadow = shadow}});
		});
		// Half way at the edge, over the blur either side: 0.52 px out is smoothstep at 0.565.
		expectNear(pixel(16, 16), {255, 255, 255, 255});
		EXPECT_NEAR(pixel(22, 16)[3], 103, 3);
		EXPECT_EQ(pixel(26, 16)[3], 0);

		// A polygon's is solid to its outline, x = 24, and linear to nothing 4 px past it.
		const std::array<cedar::Vec2, 4> square = {{{8.0F, 8.0F}, {24.0F, 8.0F}, {24.0F, 24.0F}, {8.0F, 24.0F}}};
		render(clear, [&] { Primitives::drawPolygon({.vertices = square, .style = {.fill = clear, .shadow = shadow}}); });
		expectNear(pixel(16, 16), {255, 255, 255, 255});
		EXPECT_NEAR(pixel(25, 16)[3], 159, 2);
		EXPECT_NEAR(pixel(27, 16)[3], 32, 2);
		EXPECT_EQ(pixel(29, 16)[3], 0);
	}

	TEST_F(PrimitivesDrawTest, TextCoversWhereItsAtlasIsInside) {
		// A one-texel atlas, every channel at 1 (inside) or 0 (outside), stretched over a glyph's quad.
		const std::array<uint8_t, 3> inside = {255, 255, 255};
		const std::array<uint8_t, 3> outside = {0, 0, 0};
		const Texture				 insideAtlas =
			Primitives::createTexture({.width = 1, .height = 1, .format = TextureFormat::Rgb8, .pixels = inside.data()});
		const Texture outsideAtlas =
			Primitives::createTexture({.width = 1, .height = 1, .format = TextureFormat::Rgb8, .pixels = outside.data()});
		const auto glyph = [](TextureHandle atlas, float x) {
			const FontRenderer::GlyphQuad quad{
				.position = {x, 0.0F},
				.size = {16.0F, 32.0F},
				.uvMin = {0.0F, 0.0F},
				.uvMax = {1.0F, 1.0F},
				.color = {0.0F, 1.0F, 0.0F, 0.5F},
				.runOrigin = {x, 32.0F},
				.atlas = atlas,
				.pixelRange = 4.0F
			};
			Primitives::drawGlyphs(&quad, 1);
		};
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			glyph(insideAtlas.handle(), 0.0F);
			glyph(outsideAtlas.handle(), 16.0F);
		});
		expectNear(pixel(8, 16), {0, 128, 0, 128});
		expectNear(pixel(24, 16), {0, 0, 0, 0});
	}

	TEST_F(PrimitivesDrawTest, AGlyphsShadowGrowsByItsSpreadAndSoftensOverItsBlurInsideTheField) {
		// An atlas whose distance runs across x, a texel a pixel at a range of 8: 16 - x px from the
		// edge at x = 16, inside to the left, the field ending 4 px either side of it.
		std::vector<uint8_t> ramp(static_cast<size_t>(kSize) * kSize * 3);
		for (int y = 0; y < kSize; ++y) {
			for (int x = 0; x < kSize; ++x) {
				const float distance = 16.0F - (static_cast<float>(x) + 0.5F);
				const auto	value = static_cast<uint8_t>(std::lround(std::clamp(0.5F + (distance / 8.0F), 0.0F, 1.0F) * 255.0F));
				std::fill_n(ramp.begin() + ((static_cast<ptrdiff_t>(y) * kSize + x) * 3), 3, value);
			}
		}
		const Texture atlas =
			Primitives::createTexture({.width = kSize, .height = kSize, .format = TextureFormat::Rgb8, .pixels = ramp.data()});
		const FontRenderer::GlyphQuad glyph{
			.position = {0.0F, 0.0F},
			.size = {static_cast<float>(kSize), static_cast<float>(kSize)},
			.uvMin = {0.0F, 0.0F},
			.uvMax = {1.0F, 1.0F},
			.color = {1.0F, 1.0F, 1.0F, 1.0F},
			.runOrigin = {0.0F, static_cast<float>(kSize)},
			.atlas = atlas.handle(),
			.pixelRange = 8.0F
		};
		const auto alphaAt = [&](int x, const std::optional<cedar::BoxShadow>& shadow) {
			render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
				if (shadow) {
					Primitives::drawGlyphShadow(&glyph, 1, *shadow);
				} else {
					Primitives::drawGlyphs(&glyph, 1);
				}
			});
			return pixel(x, 16)[3];
		};

		// The glyph's own edge ramps over a pixel; the spread moves it out 2 px.
		EXPECT_EQ(alphaAt(15, std::nullopt), 255);
		EXPECT_EQ(alphaAt(16, std::nullopt), 0);
		const cedar::BoxShadow spread{.color = cedar::Color::white(), .blur = 0.0F, .spread = 2.0F};
		EXPECT_EQ(alphaAt(17, spread), 255);
		EXPECT_EQ(alphaAt(18, spread), 0);
		// A blur of 2 ramps from 2 px inside to 2 px outside: smoothstep at 3/8 and 1/8 of the way.
		const cedar::BoxShadow blur{.color = cedar::Color::white(), .blur = 2.0F};
		EXPECT_NEAR(alphaAt(16, blur), 81, 2);
		EXPECT_NEAR(alphaAt(17, blur), 11, 2);
		EXPECT_EQ(alphaAt(18, blur), 0);
		// A blur of 8 would run past the field's end, 4 px out, and stop hard there; it is fitted
		// to end with the field instead.
		const cedar::BoxShadow wide{.color = cedar::Color::white(), .blur = 8.0F};
		EXPECT_LE(alphaAt(19, wide), 4);
		EXPECT_EQ(alphaAt(24, wide), 0);
	}

	TEST_F(PrimitivesDrawTest, NineTexturesDrawInTwoCallsEachQuadSamplingItsOwn) {
		// Nine one-texel images, each its own grey, in columns three pixels wide: the first
		// eight share a draw, the ninth starts another, and each column shows its own texel.
		std::vector<Texture> images;
		for (int i = 0; i < 9; ++i) {
			const uint8_t				 level = static_cast<uint8_t>(20 * (i + 1));
			const std::array<uint8_t, 4> texel = {level, level, level, 255};
			images.push_back(Primitives::createTexture({.width = 1, .height = 1, .pixels = texel.data()}));
		}
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			for (int i = 0; i < 9; ++i) {
				Primitives::drawImage({.texture = images[i].handle(), .bounds = {static_cast<float>(3 * i), 0.0F, 3.0F, 32.0F}});
			}
		});
		EXPECT_EQ(Primitives::getStats().drawCalls, 2U);
		for (int i = 0; i < 9; ++i) {
			const int level = 20 * (i + 1);
			expectNear(pixel((3 * i) + 1, 16), {level, level, level, 255});
		}
	}

	TEST_F(PrimitivesDrawTest, AFreedTextureDrawsNothingAfterTheDrawsBeforeItsFree) {
		const std::array<uint8_t, 4> white = {255, 255, 255, 255};
		Texture						 texture = Primitives::createTexture({.width = 1, .height = 1, .pixels = white.data()});
		const TextureHandle			 handle = texture.handle();
		const cedar::Color			 transparent(0.0F, 0.0F, 0.0F, 0.0F);
		const cedar::Rect			 left{0.0F, 0.0F, 16.0F, 32.0F};
		const cedar::Rect			 right{16.0F, 0.0F, 16.0F, 32.0F};

		// Freed mid-frame: the draw before the free still samples it, the one after draws nothing.
		render(transparent, [&] {
			Primitives::drawImage({.texture = handle, .bounds = left});
			texture = {};
			Primitives::drawImage({.texture = handle, .bounds = right});
		});
		expectNear(pixel(8, 16), {255, 255, 255, 255});
		expectNear(pixel(24, 16), {0, 0, 0, 0});

		// Gone: an image and glyphs with it as their atlas draw nothing, where unbound it sampled black.
		render(transparent, [&] {
			Primitives::drawImage({.texture = handle, .bounds = left});
			const FontRenderer::GlyphQuad quad{
				.position = {16.0F, 0.0F},
				.size = {16.0F, 32.0F},
				.uvMin = {0.0F, 0.0F},
				.uvMax = {1.0F, 1.0F},
				.color = {1.0F, 1.0F, 1.0F, 1.0F},
				.runOrigin = {16.0F, 32.0F},
				.atlas = handle,
				.pixelRange = 4.0F
			};
			Primitives::drawGlyphs(&quad, 1);
		});
		expectNear(pixel(8, 16), {0, 0, 0, 0});
		expectNear(pixel(24, 16), {0, 0, 0, 0});
	}

	TEST_F(PrimitivesDrawTest, ArcCoversItsBandAndSweepOnly) {
		// A quarter from +x round to +y, which is down the screen.
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [] {
			Primitives::drawArc(
				{.center = {16.0F, 16.0F},
				 .innerRadius = 6.0F,
				 .outerRadius = 14.0F,
				 .startAngle = 0.0F,
				 .sweep = std::numbers::pi_v<float> * 0.5F,
				 .color = cedar::Color::white()}
			);
		});
		expectNear(pixel(23, 23), {255, 255, 255, 255}); // 45 degrees, radius about 9.9
		expectNear(pixel(16, 16), {0, 0, 0, 0});		 // the hole
		expectNear(pixel(30, 30), {0, 0, 0, 0});		 // past the outer radius
		expectNear(pixel(23, 9), {0, 0, 0, 0});			 // above the centre: outside the sweep
		expectNear(pixel(9, 23), {0, 0, 0, 0});			 // left of the centre: outside the sweep
	}

	TEST_F(PrimitivesDrawTest, ACircleIsTheArcsDiskWithItsBorderRingOverIt) {
		const cedar::Color clear(0.0F, 0.0F, 0.0F, 0.0F);
		const cedar::Color red(1.0F, 0.0F, 0.0F, 1.0F);
		render(clear, [&] { Primitives::drawCircle({.center = {16.0F, 16.0F}, .radius = 10.0F, .style = {.fill = red}}); });
		const std::vector<uint8_t> circle = pixels;
		render(clear, [&] { Primitives::drawArc({.center = {16.0F, 16.0F}, .outerRadius = 10.0F, .color = red}); });
		EXPECT_EQ(circle, pixels);

		// The centred border is the ring from 8 to 12. Along the row through the centre the
		// pixel centres sit at 8.5 past it, half a pixel inside the ring's inner edge, then
		// 10.5, in it, then 12.5, half a pixel past its outer edge; the edge ramps over a
		// pixel either side, 0.85 half a pixel in and 0.15 half a pixel out.
		render(clear, [&] {
			Primitives::drawCircle(
				{.center = {16.0F, 16.0F},
				 .radius = 10.0F,
				 .style = {.fill = red, .border = cedar::BorderStyle{.color = {0.0F, 0.0F, 1.0F, 1.0F}, .width = 4.0F}}}
			);
		});
		expectNear(pixel(16, 16), {255, 0, 0, 255});
		expectNear(pixel(22, 16), {255, 0, 0, 255}); // 6.5 out: the fill
		expectNear(pixel(24, 16), {38, 0, 217, 255}, 2);
		expectNear(pixel(26, 16), {0, 0, 255, 255});
		expectNear(pixel(28, 16), {0, 0, 38, 38}, 2);
		expectNear(pixel(29, 16), {0, 0, 0, 0});

		// A translucent border covers each pixel once: no pixel's alpha past the border's,
		// where the line segments it was drawn as overlapped at every joint.
		render(clear, [&] {
			Primitives::drawCircle(
				{.center = {16.0F, 16.0F},
				 .radius = 10.0F,
				 .style = {.fill = clear, .border = cedar::BorderStyle{.color = {1.0F, 1.0F, 1.0F, 0.5F}, .width = 4.0F}}}
			);
		});
		int most = 0;
		for (size_t i = 3; i < pixels.size(); i += 4) {
			most = std::max(most, static_cast<int>(pixels[i]));
		}
		EXPECT_LE(most, 129);
		expectNear(pixel(26, 16), {128, 128, 128, 128});
	}

	TEST_F(PrimitivesDrawTest, ARectsTranslucentBorderLiesOverTheFillInsideAndBesideItOutside) {
		const cedar::Color clear(0.0F, 0.0F, 0.0F, 0.0F);
		const cedar::Color halfWhite(1.0F, 1.0F, 1.0F, 0.5F);
		const auto		   rect = [](const cedar::Color& fill, const cedar::BorderStyle& border) {
			Primitives::drawRect({.bounds = {8.0F, 8.0F, 16.0F, 16.0F}, .style = {.fill = fill, .border = border}});
		};

		// The rect runs from 8 to 24; along the middle row, pixel 10's centre is 2.5 in
		// from its edge and pixel 5's 2.5 out, each well clear of a ramp.
		render(clear, [&] {
			rect({1.0F, 0.0F, 0.0F, 1.0F}, {.color = halfWhite, .width = 4.0F, .position = cedar::BorderPosition::Inside});
		});
		expectNear(pixel(16, 16), {255, 0, 0, 255});
		expectNear(pixel(10, 16), {255, 128, 128, 255}); // half white over red

		render(clear, [&] {
			rect({1.0F, 0.0F, 0.0F, 1.0F}, {.color = halfWhite, .width = 4.0F, .position = cedar::BorderPosition::Outside});
		});
		expectNear(pixel(10, 16), {255, 0, 0, 255});
		expectNear(pixel(5, 16), {128, 128, 128, 128}); // the border alone: no fill under it

		// A half blue fill under a centred border 8 wide: over the fill inside the edge,
		// alone outside it.
		render(clear, [&] {
			rect({0.0F, 0.0F, 1.0F, 0.5F}, {.color = halfWhite, .width = 8.0F, .position = cedar::BorderPosition::Center});
		});
		expectNear(pixel(16, 16), {0, 0, 128, 128});
		expectNear(pixel(10, 16), {128, 128, 191, 191});
		expectNear(pixel(5, 16), {128, 128, 128, 128});
	}

	TEST_F(PrimitivesDrawTest, ABorderOnThreeSidesRunsSquareToTheBareOnesEdgeAndRoundsOnlyBetweenBorderedSides) {
		const auto tab = [&](cedar::BorderPosition position) {
			render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
				Primitives::drawRect(
					{.bounds = {4.0F, 4.0F, 24.0F, 24.0F},
					 .style = {
						 .fill = cedar::Color::red(),
						 .border = cedar::BorderStyle{
							 .color = cedar::Color::white(),
							 .width = 3.0F,
							 .cornerRadius = 8.0F,
							 .position = position,
							 .sides = {.bottom = false}
						 }
					 }}
				);
			});
		};
		const std::array<int, 4> white{255, 255, 255, 255};
		const std::array<int, 4> red{255, 0, 0, 255};
		const std::array<int, 4> clear{0, 0, 0, 0};

		tab(cedar::BorderPosition::Inside);
		expectNear(pixel(5, 16), white);
		expectNear(pixel(16, 5), white);
		expectNear(pixel(16, 26), red);	 // the bare bottom
		expectNear(pixel(5, 26), white); // the left side runs on to the bottom edge, its corner square
		expectNear(pixel(4, 4), clear);	 // the top-left corner, between two bordered sides, rounds
		expectNear(pixel(16, 29), clear);

		// Centred, the left side reaches a pixel and a half outside, and still stops at the bottom
		// edge, where a bottom border would cover half of this last pixel.
		tab(cedar::BorderPosition::Center);
		expectNear(pixel(3, 26), white);
		expectNear(pixel(3, 29), clear);
		expectNear(pixel(16, 26), red);
	}

	TEST_F(PrimitivesDrawTest, DashesCutALineAndARectsBorderAlongTheirLength) {
		const cedar::Color clear(0.0F, 0.0F, 0.0F, 0.0F);
		const auto		   line = [&](const cedar::DashPattern& dash) {
			const std::array<cedar::Vec2, 2> points{{{0.0F, 16.0F}, {32.0F, 16.0F}}};
			render(clear, [&] { Primitives::drawPolyline({.points = points, .width = 4.0F, .dash = dash}); });
		};
		// Butt dashes 4 on, 4 off from the line's start: x 0 to 4 drawn, 4 to 8 not.
		line({.dash = 4.0F, .gap = 4.0F});
		EXPECT_EQ(pixel(2, 16)[3], 255);
		EXPECT_EQ(pixel(6, 16)[3], 0);
		EXPECT_EQ(pixel(10, 16)[3], 255);
		// Round dots, a width across, every 8 px.
		line({.dash = 0.0F, .gap = 8.0F, .cap = cedar::DashCap::Round});
		EXPECT_EQ(pixel(8, 16)[3], 255);
		EXPECT_EQ(pixel(12, 16)[3], 0);

		// A rect's inside border 4 wide, its centre line 80 round: seven periods of 80 / 7, a dash
		// centred on the top-left corner, measured clockwise along the top.
		render(clear, [] {
			Primitives::drawRect(
				{.bounds = {4.0F, 4.0F, 24.0F, 24.0F},
				 .style = {
					 .fill = cedar::Color(0.0F, 0.0F, 0.0F, 0.0F),
					 .border = cedar::BorderStyle{
						 .width = 4.0F, .position = cedar::BorderPosition::Inside, .dash = cedar::DashPattern{.dash = 6.0F, .gap = 6.0F}
					 }
				 }}
			);
		});
		EXPECT_EQ(pixel(6, 5)[3], 255);
		EXPECT_EQ(pixel(12, 5)[3], 0);
		EXPECT_EQ(pixel(17, 5)[3], 255);
	}

	TEST_F(PrimitivesDrawTest, PolygonFillsAndItsBorderSitsOutside) {
		const std::array<cedar::Vec2, 4> square = {{{8.0F, 8.0F}, {24.0F, 8.0F}, {24.0F, 24.0F}, {8.0F, 24.0F}}};
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			Primitives::drawPolygon(
				{.vertices = square,
				 .style = {.fill = {1.0F, 0.0F, 0.0F, 1.0F}, .border = cedar::LineStyle{.color = {0.0F, 0.0F, 1.0F, 1.0F}, .width = 4.0F}}}
			);
		});
		expectNear(pixel(16, 16), {255, 0, 0, 255}); // fill
		expectNear(pixel(10, 16), {255, 0, 0, 255}); // a pixel in from the edge: fill only
		// The seam. The fill ends at x = 8; the border's inner edge runs a pixel in, at 9,
		// so its ramp (0.84 at half a pixel inside, 0.16 at half outside) lies over fill and
		// no background shows through on either side.
		expectNear(pixel(9, 16), {215, 0, 40, 255}, 2);
		expectNear(pixel(8, 16), {40, 0, 215, 255}, 2);
		expectNear(pixel(7, 16), {0, 0, 255, 255});
		expectNear(pixel(6, 16), {0, 0, 255, 255});
		expectNear(pixel(5, 5), {0, 0, 255, 255}); // the mitered corner
		expectNear(pixel(2, 16), {0, 0, 0, 0});	   // past the border
	}

	TEST_F(PrimitivesDrawTest, TranslucentAndAdditiveStrokesCoverEachPixelOnce) {
		// Each stroke alone over transparent, at alpha 0.5: one cover stores 128 in alpha
		// (or, additive, in the colour), two would store 191. `inside` is a pixel well
		// within the stroke.
		struct Case {
			const char*				 name;
			std::vector<cedar::Vec2> points;
			float					 width;
			Primitives::LineCap		 cap;
			Primitives::LineJoin	 join;
			bool					 closed;
			std::array<int, 2>		 inside;
		};
		const std::vector<cedar::Vec2> elbow = {{4.0F, 6.0F}, {26.0F, 6.0F}, {26.0F, 28.0F}};
		const std::vector<cedar::Vec2> zigzag = {{3.0F, 26.0F}, {10.0F, 8.0F}, {17.0F, 26.0F}, {24.0F, 8.0F}, {30.0F, 26.0F}};
		const std::vector<cedar::Vec2> square = {{6.0F, 6.0F}, {26.0F, 6.0F}, {26.0F, 26.0F}, {6.0F, 26.0F}};
		const std::vector<cedar::Vec2> triangle = {{4.0F, 27.0F}, {16.0F, 4.0F}, {28.0F, 27.0F}};
		const std::vector<Case>		   cases = {
			   {"round elbow, butt caps", elbow, 6.0F, Primitives::LineCap::Butt, Primitives::LineJoin::Round, false, {15, 6}},
			   {"mitered elbow, square caps", elbow, 6.0F, Primitives::LineCap::Square, Primitives::LineJoin::Miter, false, {26, 15}},
			   {"round zigzag, round caps", zigzag, 4.0F, Primitives::LineCap::Round, Primitives::LineJoin::Round, false, {13, 16}},
			   {"mitered closed square", square, 4.0F, Primitives::LineCap::Butt, Primitives::LineJoin::Miter, true, {16, 6}},
			   {"round closed triangle", triangle, 5.0F, Primitives::LineCap::Butt, Primitives::LineJoin::Round, true, {15, 27}},
		   };
		for (const Primitives::BlendMode blend : {Primitives::BlendMode::Alpha, Primitives::BlendMode::Additive}) {
			const int channel = blend == Primitives::BlendMode::Alpha ? 3 : 1;
			for (const Case& stroke : cases) {
				render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
					Primitives::drawPolyline(
						{.points = stroke.points,
						 .width = stroke.width,
						 .color = {0.0F, 1.0F, 0.0F, 0.5F},
						 .cap = stroke.cap,
						 .join = stroke.join,
						 .closed = stroke.closed,
						 .blend = blend}
					);
				});
				int most = 0;
				for (int y = 0; y < kSize; ++y) {
					for (int x = 0; x < kSize; ++x) {
						most = std::max(most, pixel(x, y)[channel]);
					}
				}
				EXPECT_LE(most, 129) << stroke.name << (channel == 3 ? ", alpha" : ", additive");
				EXPECT_NEAR(pixel(stroke.inside[0], stroke.inside[1])[channel], 128, 1) << stroke.name;
			}
		}

		// A border-only polygon at alpha 0.5, its 53-degree notch mitered into the corner.
		const std::array<cedar::Vec2, 7> notched = {
			{{6.0F, 6.0F}, {12.0F, 6.0F}, {16.0F, 14.0F}, {20.0F, 6.0F}, {26.0F, 6.0F}, {26.0F, 26.0F}, {6.0F, 26.0F}}
		};
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			Primitives::drawPolygon(
				{.vertices = notched,
				 .style = {
					 .fill = cedar::Color::transparent(), .border = cedar::LineStyle{.color = {1.0F, 1.0F, 1.0F, 0.5F}, .width = 3.0F}
				 }}
			);
		});
		int most = 0;
		for (int y = 0; y < kSize; ++y) {
			for (int x = 0; x < kSize; ++x) {
				most = std::max(most, pixel(x, y)[3]);
			}
		}
		EXPECT_LE(most, 129);
		EXPECT_NEAR(pixel(4, 16)[3], 128, 1);
	}

	TEST_F(PrimitivesDrawTest, AMiteredJointDrawsNoSeamAcrossTheStroke) {
		// Opaque white over black: every pixel whose centre is a pixel and a half inside the
		// stroke is whole. A cut miter's box once ended inside its piece at a gentle turn,
		// and its end face's ramp drew a darker column across the stroke at the joint.
		const auto expectWhole = [&](const char* name, const auto& inside) {
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					if (inside(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F)) {
						EXPECT_GE(pixel(x, y)[0], 254) << name << " at " << x << ", " << y;
					}
				}
			}
		};
		const auto mitered = [](const std::vector<cedar::Vec2>& points, float width) {
			Primitives::drawPolyline(
				{.points = points, .width = width, .color = cedar::Color::white(), .join = Primitives::LineJoin::Miter}
			);
		};

		// Straight through a joint on a pixel's centre, then on a pixel's edge, width 10: drawPolyline
		// drops a point that straight, so a 3-degree turn keeps its joint.
		for (const float joint : {16.5F, 16.0F}) {
			const std::vector<cedar::Vec2> line = {{2.0F, 16.5F}, {joint, 16.5F}, {30.0F, 16.5F}};
			render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] { mitered(line, 10.0F); });
			expectWhole("straight", [](float x, float y) { return x > 3.5F && x < 28.5F && std::abs(y - 16.5F) < 3.5F; });
		}

		const float					   slight = 3.0F * std::numbers::pi_v<float> / 180.0F;
		const std::vector<cedar::Vec2> nearlyStraight = {
			{2.0F, 16.5F}, {16.5F, 16.5F}, cedar::Vec2(16.5F, 16.5F) + (cedar::Vec2(std::cos(slight), std::sin(slight)) * 13.5F)
		};
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] { mitered(nearlyStraight, 10.0F); });
		expectWhole("3 degrees", [&](float x, float y) {
			const cedar::Vec2 p = cedar::Vec2(x, y) - nearlyStraight[1];
			const cedar::Vec2 direction(std::cos(slight), std::sin(slight));
			const float		  before = x < nearlyStraight[1].x && x > 3.5F ? std::abs(p.y) : 99.0F;
			const float		  along = glm::dot(p, direction);
			const float		  after = along > 0.0F && along < 12.0F ? std::abs((direction.x * p.y) - (direction.y * p.x)) : 99.0F;
			return std::min(before, after) < 3.5F;
		});

		// A 10-degree turn.
		const float					   turn = 10.0F * std::numbers::pi_v<float> / 180.0F;
		const cedar::Vec2			   direction(std::cos(turn), std::sin(turn));
		const std::vector<cedar::Vec2> bend = {{2.0F, 12.5F}, {16.5F, 12.5F}, cedar::Vec2(16.5F, 12.5F) + (direction * 14.0F)};
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] { mitered(bend, 10.0F); });
		expectWhole("10 degrees", [&](float x, float y) {
			const cedar::Vec2 p = cedar::Vec2(x, y) - bend[1];
			const float		  before = x < bend[1].x && x > 3.5F ? std::abs(p.y) : 99.0F;
			const float		  along = glm::dot(p, direction);
			const float		  after = along > 0.0F && along < 12.5F ? std::abs((direction.x * p.y) - (direction.y * p.x)) : 99.0F;
			return std::min(before, after) < 3.5F;
		});

		// A 32-gon's border, 3 wide: mitered at every vertex, its band whole all round.
		std::vector<cedar::Vec2> gon;
		for (int k = 0; k < 32; ++k) {
			const float angle = static_cast<float>(k) * 2.0F * std::numbers::pi_v<float> / 32.0F;
			gon.emplace_back(16.0F + (9.0F * std::cos(angle)), 16.0F + (9.0F * std::sin(angle)));
		}
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] {
			Primitives::drawPolygon(
				{.vertices = gon,
				 .style = {.fill = cedar::Color::transparent(), .border = cedar::LineStyle{.color = cedar::Color::white(), .width = 3.0F}}}
			);
		});
		// The band runs from a pixel inside the outline to 3 outside it, about 8 to 12 from the
		// centre; a pixel in from both its edges is 9 to 11.
		expectWhole("32-gon border", [](float x, float y) {
			const float r = std::hypot(x - 16.0F, y - 16.0F);
			return r > 9.4F && r < 10.9F;
		});
	}

	TEST_F(PrimitivesDrawTest, ABorderFoldedOverASmallBumpDrawsNothingPastItsWidth) {
		// A 60 x 60 square at (10, 10) with a bump on one edge smaller than its 8-wide border.
		// The border's centre line folds over the bump; a flat piece once took its tip from
		// that fold and ran a solid spike some 60 pixels out of the square.
		constexpr int kLarge = 160;
		RenderTarget  large = RenderTarget::create(kLarge, kLarge);
		ASSERT_TRUE(large.isValid());
		std::vector<cedar::Vec2> bump = {
			{0.0F, 0.0F}, {20.0F, 0.0F}, {25.0F, 3.0F}, {27.0F, 4.0F}, {32.0F, 0.0F}, {60.0F, 0.0F}, {60.0F, 60.0F}, {0.0F, 60.0F}
		};
		for (cedar::Vec2& point : bump) {
			point += cedar::Vec2(10.0F, 10.0F);
		}
		drawInto(large, cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] {
			Primitives::drawPolygon(
				{.vertices = bump,
				 .style = {.fill = cedar::Color::transparent(), .border = cedar::LineStyle{.color = cedar::Color::white(), .width = 8.0F}}}
			);
		});
		std::vector<uint8_t> read(static_cast<size_t>(kLarge) * kLarge * 4, 0);
		large.readPixels(read);
		// The border's outer edge is at 78 on the far sides; nothing lit two pixels past it.
		int outside = 0;
		for (int y = 0; y < kLarge; ++y) {
			for (int x = 0; x < kLarge; ++x) {
				const uint8_t red = read[((static_cast<size_t>(kLarge - 1 - y) * kLarge) + static_cast<size_t>(x)) * 4];
				if (red > 0 && (x >= 80 || y >= 80)) {
					++outside;
				}
			}
		}
		EXPECT_EQ(outside, 0);
	}

	TEST_F(PrimitivesDrawTest, ASharpNotchsBorderCoversItAllTheWayDown) {
		// Red fill, white border, over black, into a target of its own: the border's green.
		constexpr int kLarge = 140;
		RenderTarget  large = RenderTarget::create(kLarge, kLarge);
		ASSERT_TRUE(large.isValid());
		std::vector<uint8_t> read(static_cast<size_t>(kLarge) * kLarge * 4, 0);
		const auto			 drawBorder = [&](const std::vector<cedar::Vec2>& outline, float width) {
			  drawInto(large, cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] {
				  Primitives::drawPolygon(
					  {.vertices = outline,
							   .style = {.fill = cedar::Color::red(), .border = cedar::LineStyle{.color = cedar::Color::white(), .width = width}}}
				  );
			  });
			  large.readPixels(read);
		};
		const auto green = [&](int x, int y) {
			return read[(((static_cast<size_t>(kLarge - 1 - y) * kLarge) + static_cast<size_t>(x)) * 4) + 1];
		};

		// A slit 30 deep and 4 wide, its axis on the centres of column 32, its bottom at
		// y 22. It turns 172 degrees, so its joint is left uncut and its centre line runs far
		// outside it; the flat piece has to reach from there to the slit's bottom. Down the
		// axis, from inside the fill above the bottom to the mouth, the border is whole.
		std::vector<cedar::Vec2> slit = {
			{0.0F, 0.0F}, {40.0F, 0.0F}, {40.0F, 40.0F}, {22.0F, 40.0F}, {20.0F, 10.0F}, {18.0F, 40.0F}, {0.0F, 40.0F}
		};
		for (cedar::Vec2& point : slit) {
			point += cedar::Vec2(12.5F, 12.0F);
		}
		for (const float width : {4.0F, 8.0F}) {
			drawBorder(slit, width);
			for (int y = 16; y < 52; ++y) {
				EXPECT_GE(green(32, y), 250) << "border " << width << ", y " << y;
			}
		}

		// A 24-pointed star, radii 50 and 10, its notches turning 161 degrees, border 6.
		// Round the notches every pixel outside it by half a pixel to a pixel short of the
		// border's width is at least half covered; at the tips, which the miter limit cuts
		// short, at least a quarter, as before the partition.
		std::vector<cedar::Vec2> star;
		for (int k = 0; k < 24; ++k) {
			const float radius = (k % 2 == 0) ? 50.0F : 10.0F;
			const float angle = static_cast<float>(k) * 2.0F * std::numbers::pi_v<float> / 24.0F;
			star.emplace_back(70.0F + (radius * std::cos(angle)), 70.0F + (radius * std::sin(angle)));
		}
		drawBorder(star, 6.0F);
		const auto signedDistance = [&](cedar::Vec2 p) {
			float distance = 1e30F;
			bool  inside = false;
			for (size_t i = 0, j = star.size() - 1; i < star.size(); j = i++) {
				const cedar::Vec2 a = star[j];
				const cedar::Vec2 ab = star[i] - a;
				const float		  t = std::clamp(glm::dot(p - a, ab) / glm::dot(ab, ab), 0.0F, 1.0F);
				distance = std::min(distance, glm::length(p - (a + (ab * t))));
				if ((star[i].y > p.y) != (a.y > p.y) && p.x < star[i].x + ((a.x - star[i].x) * (p.y - star[i].y) / (a.y - star[i].y))) {
					inside = !inside;
				}
			}
			return inside ? -distance : distance;
		};
		int band = 0;
		for (int y = 0; y < kLarge; ++y) {
			for (int x = 0; x < kLarge; ++x) {
				const float distance = signedDistance({static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F});
				if (distance > 0.5F && distance < 5.0F) {
					++band;
					const bool nearNotch = std::hypot(static_cast<float>(x) + 0.5F - 70.0F, static_cast<float>(y) + 0.5F - 70.0F) < 40.0F;
					EXPECT_GE(green(x, y), nearNotch ? 128 : 60) << x << ", " << y;
				}
			}
		}
		EXPECT_GT(band, 1000);
	}

	TEST_F(PrimitivesDrawTest, APolygonsFillRampsOverThePixelOutsideItsEdge) {
		const std::array<cedar::Vec2, 4> square = {{{8.0F, 8.0F}, {24.0F, 8.0F}, {24.0F, 24.0F}, {8.0F, 24.0F}}};
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			Primitives::drawPolygon({.vertices = square, .style = {.fill = cedar::Color::white()}});
		});
		for (int y = 8; y < 24; ++y) {
			for (int x = 8; x < 24; ++x) {
				expectNear(pixel(x, y), {255, 255, 255, 255});
			}
		}
		// Half a pixel out, half the ramp; a pixel and a half out, nothing.
		expectNear(pixel(7, 16), {128, 128, 128, 128}, 2);
		expectNear(pixel(24, 16), {128, 128, 128, 128}, 2);
		expectNear(pixel(16, 7), {128, 128, 128, 128}, 2);
		expectNear(pixel(6, 16), {0, 0, 0, 0});
		expectNear(pixel(25, 16), {0, 0, 0, 0});
	}

	TEST_F(PrimitivesDrawTest, TwoOpaquePolygonsSharingAnEdgeShowNoSeam) {
		// Off the pixel grid, so the shared diagonal crosses pixels anywhere.
		const std::array<cedar::Vec2, 3> first = {{{8.3F, 8.2F}, {24.7F, 8.2F}, {8.3F, 24.9F}}};
		const std::array<cedar::Vec2, 3> second = {{{24.7F, 8.2F}, {24.7F, 24.9F}, {8.3F, 24.9F}}};
		const cedar::Color				 fill(0.4F, 0.6F, 0.8F, 1.0F);
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] {
			Primitives::drawPolygon({.vertices = first, .style = {.fill = fill}});
			Primitives::drawPolygon({.vertices = second, .style = {.fill = fill}});
		});
		for (int y = 9; y < 24; ++y) {
			for (int x = 9; x < 24; ++x) {
				expectNear(pixel(x, y), {102, 153, 204, 255});
			}
		}
	}

	TEST_F(PrimitivesDrawTest, TwoTranslucentPolygonsSharingAnEdgeShowADenserBandAlongIt) {
		// The feather's trade: at alpha 0.5 over transparent each fill stores 128, and along
		// the shared diagonal each one's ring lies over the other's fill, up to
		// 0.5 + 0.5 * 0.5 = 0.75 (191) where the ring starts. Away from it, one cover.
		const std::array<cedar::Vec2, 3> first = {{{8.3F, 8.2F}, {24.7F, 8.2F}, {8.3F, 24.9F}}};
		const std::array<cedar::Vec2, 3> second = {{{24.7F, 8.2F}, {24.7F, 24.9F}, {8.3F, 24.9F}}};
		const cedar::Color				 fill(1.0F, 1.0F, 1.0F, 0.5F);
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			Primitives::drawPolygon({.vertices = first, .style = {.fill = fill}});
			Primitives::drawPolygon({.vertices = second, .style = {.fill = fill}});
		});
		// Signed distance from the shared diagonal, 16.7 x + 16.4 y = 16.7 * 24.7 + 16.4 * 8.2.
		const auto fromDiagonal = [](int x, int y) {
			const float cx = static_cast<float>(x) + 0.5F;
			const float cy = static_cast<float>(y) + 0.5F;
			return ((16.7F * cx) + (16.4F * cy) - ((16.7F * 24.7F) + (16.4F * 8.2F))) / std::hypot(16.7F, 16.4F);
		};
		int denser = 0;
		for (int y = 10; y < 23; ++y) {
			for (int x = 10; x < 23; ++x) {
				const int	alpha = pixel(x, y)[3];
				const float away = std::abs(fromDiagonal(x, y));
				EXPECT_LE(alpha, 192) << x << ", " << y;
				if (away > 1.5F) {
					EXPECT_NEAR(alpha, 128, 1) << x << ", " << y;
				} else if (alpha > 140) {
					++denser;
				}
			}
		}
		EXPECT_GT(denser, 8);
	}

	TEST_F(PrimitivesDrawTest, AClipKeepsItsWidthInColumnsWhereverItsEdgesFall) {
		// Half-open: a pixel survives when its centre is at or past the left and top edges
		// and before the right and bottom ones, so a 10 by 8 clip keeps 10 columns and 8
		// rows, even with its edges on pixel centres, where a closed test kept 11 by 9.
		struct Case {
			cedar::Rect clip;
			int			left;
			int			top;
		};
		for (const Case& c : {Case{{4.0F, 6.0F, 10.0F, 8.0F}, 4, 6}, Case{{4.5F, 6.5F, 10.0F, 8.0F}, 4, 6}}) {
			render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
				Primitives::pushClip(c.clip);
				fill(cedar::Color::red(), Primitives::BlendMode::Alpha);
				Primitives::popClip();
			});
			int lit = 0;
			int minX = kSize;
			int maxX = -1;
			int minY = kSize;
			int maxY = -1;
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					if (pixel(x, y)[3] != 0) {
						++lit;
						minX = std::min(minX, x);
						maxX = std::max(maxX, x);
						minY = std::min(minY, y);
						maxY = std::max(maxY, y);
					}
				}
			}
			EXPECT_EQ(lit, 80) << c.clip.x;
			EXPECT_EQ(minX, c.left) << c.clip.x;
			EXPECT_EQ(maxX, c.left + 9) << c.clip.x;
			EXPECT_EQ(minY, c.top) << c.clip.x;
			EXPECT_EQ(maxY, c.top + 7) << c.clip.x;
		}
	}

	TEST_F(PrimitivesDrawTest, ClearStoresPremultipliedColour) {
		RenderTarget half = RenderTarget::create(kSize, kSize);
		ASSERT_TRUE(half.isValid());
		drawInto(half, cedar::Color(1.0F, 1.0F, 1.0F, 0.5F), [] {});
		std::vector<uint8_t> cleared(static_cast<size_t>(kSize) * kSize * 4, 0);
		half.readPixels(cleared);
		EXPECT_LE(std::abs(cleared[0] - 128), 1);
		EXPECT_LE(std::abs(cleared[3] - 128), 1);

		// Composited over black it is half white, as a premultiplied target must be.
		const cedar::Rect bounds{0.0F, 0.0F, static_cast<float>(kSize), static_cast<float>(kSize)};
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] { Primitives::drawImage({.texture = half.texture(), .bounds = bounds}); });
		expectNear(pixel(16, 16), {128, 128, 128, 255});
	}

	TEST_F(PrimitivesDrawTest, ARenderTargetDrawsUprightWithFlippedUvs) {
		RenderTarget source = RenderTarget::create(kSize, kSize);
		ASSERT_TRUE(source.isValid());
		const float size = static_cast<float>(kSize);
		drawInto(source, cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] {
			Primitives::drawRect({.bounds = {0.0F, 0.0F, size, size * 0.5F}, .style = {.fill = cedar::Color::red()}});
			Primitives::drawRect({.bounds = {0.0F, size * 0.5F, size, size * 0.5F}, .style = {.fill = cedar::Color::blue()}});
		});
		const cedar::Rect bounds{0.0F, 0.0F, size, size};

		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] {
			Primitives::drawImage({.texture = source.texture(), .bounds = bounds, .uvMin = {0.0F, 1.0F}, .uvMax = {1.0F, 0.0F}});
		});
		expectNear(pixel(16, 4), {255, 0, 0, 255});
		expectNear(pixel(16, 28), {0, 0, 255, 255});

		// With the default UVs it draws upside down: its bottom row is texture row 0.
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [&] { Primitives::drawImage({.texture = source.texture(), .bounds = bounds}); });
		expectNear(pixel(16, 4), {0, 0, 255, 255});
		expectNear(pixel(16, 28), {255, 0, 0, 255});
	}

	TEST_F(PrimitivesDrawTest, ABatchPastTheStreamBuffersFirstSizeDrawsWhole) {
		// 2,048 quads, 8,192 vertices and 12,288 indices: twice what the stream buffers
		// start with. Only the last quad shows; a short upload would lose it.
		render(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F), [] {
			for (int i = 0; i < 2047; ++i) {
				fill({1.0F, 1.0F, 1.0F, 0.0F}, Primitives::BlendMode::Alpha);
			}
			fill({0.0F, 0.0F, 1.0F, 1.0F}, Primitives::BlendMode::Alpha);
		});
		expectNear(pixel(16, 16), {0, 0, 255, 255});
		expectNear(pixel(1, 30), {0, 0, 255, 255});
	}

	TEST_F(PrimitivesDrawTest, InstancedDrawsPastTheUniformRingEachReadTheirOwnCamera) {
		// One 1 x 1 square, drawn twice at each of the kSize * kSize pixels with that
		// pixel's camera and tint: 1,024 sets of uniforms, twice round the backend's ring
		// of 512, and each second draw a repeat that binds the slot just written. Every
		// pixel has its own camera, so a draw reading another's uniforms shows.
		cedar::TessellatedMesh square;
		square.vertices = {{0.0F, 0.0F}, {1.0F, 0.0F}, {1.0F, 1.0F}, {0.0F, 1.0F}};
		square.indices = {0, 1, 2, 0, 2, 3};
		InstancedMeshHandle mesh = Primitives::uploadInstancedMesh(square, 1);
		ASSERT_TRUE(mesh.isValid());
		const float half = static_cast<float>(kSize) * 0.5F;
		render(cedar::Color(0.0F, 0.0F, 0.0F, 0.0F), [&] {
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					const InstanceData instance({0.0F, 0.0F}, 0.0F, 1.0F, cedar::Vec4(x / 31.0F, y / 31.0F, 0.5F, 1.0F));
					// The square lands at screen (x, y): world minus camera, plus the viewport's centre.
					const Primitives::WorldCamera camera{.position = {half - static_cast<float>(x), half - static_cast<float>(y)}};
					Primitives::drawInstanced(mesh, &instance, 1, camera);
					Primitives::drawInstanced(mesh, &instance, 1, camera);
				}
			}
		});
		for (int y = 0; y < kSize; ++y) {
			for (int x = 0; x < kSize; ++x) {
				const std::array<int, 4> expected = {(x * 255 + 15) / 31, (y * 255 + 15) / 31, 128, 255};
				expectNear(pixel(x, y), expected);
			}
		}
	}

	TEST_F(PrimitivesDrawTest, AnIndexRangeDrawsOnlyItsTriangles) {
		// Two squares in one mesh: the left half of the screen at indices 0 to 5, the right at 6 to 11.
		const float			   size = static_cast<float>(kSize);
		const float			   half = size * 0.5F;
		cedar::TessellatedMesh halves;
		halves.vertices = {{0.0F, 0.0F}, {half, 0.0F}, {half, size}, {0.0F, size}, {half, 0.0F}, {size, 0.0F}, {size, size}, {half, size}};
		halves.indices = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
		InstancedMeshHandle mesh = Primitives::uploadInstancedMesh(halves, 2);
		ASSERT_TRUE(mesh.isValid());
		// Two instances, so each draws the range: the second's tint shows over the first's.
		const std::array<InstanceData, 2> instances = {
			InstanceData({0.0F, 0.0F}, 0.0F, 1.0F, cedar::Vec4(1.0F, 0.0F, 0.0F, 1.0F)),
			InstanceData({0.0F, 0.0F}, 0.0F, 1.0F, cedar::Vec4(0.0F, 0.0F, 1.0F, 1.0F))
		};
		const Primitives::WorldCamera camera{.position = {half, half}};
		const cedar::Color			  clear(0.0F, 0.0F, 0.0F, 0.0F);

		render(clear, [&] { Primitives::drawInstanced(mesh, instances.data(), 2, camera, {.first = 6, .count = 6}); });
		expectNear(pixel(8, 16), {0, 0, 0, 0});
		expectNear(pixel(24, 16), {0, 0, 255, 255});

		render(clear, [&] { Primitives::drawInstanced(mesh, instances.data(), 2, camera, {.first = 0, .count = 6}); });
		expectNear(pixel(8, 16), {0, 0, 255, 255});
		expectNear(pixel(24, 16), {0, 0, 0, 0});

		render(clear, [&] { Primitives::drawInstanced(mesh, instances.data(), 2, camera); });
		expectNear(pixel(8, 16), {0, 0, 255, 255});
		expectNear(pixel(24, 16), {0, 0, 255, 255});

		// A range past the mesh's twelve indices draws nothing.
		render(clear, [&] { Primitives::drawInstanced(mesh, instances.data(), 2, camera, {.first = 6, .count = 9}); });
		expectNear(pixel(8, 16), {0, 0, 0, 0});
		expectNear(pixel(24, 16), {0, 0, 0, 0});
	}

} // namespace cedar
