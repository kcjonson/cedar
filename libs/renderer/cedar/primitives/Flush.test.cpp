// What a flush hands the backend, end to end through Primitives on the null
// backend: the buffers it uploads, the draw calls it submits and the uniforms they
// read. Headless; no GL anywhere.

#include "BaseShader.h"
#include "cedar/backend/NullBackend.h"
#include "cedar/primitives/BatchRenderer.h"
#include "cedar/primitives/Primitives.h"
#include "cedar/vector/Types.h"
#include "generated/OffsetHookShader.h"
#include "generated/StripesShader.h"

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cedar {

	using Primitives::BlendMode;

	class FlushTest : public ::testing::Test {
	  protected:
		static constexpr int   kWidth = 320;
		static constexpr int   kHeight = 200;
		static constexpr float kTolerance = 1e-4F;

		void SetUp() override {
			auto owned = std::make_unique<backend::NullBackend>();
			gpu = owned.get();
			Primitives::init(std::move(owned), base_shader::source());
			Primitives::setCoordinateSystem(nullptr);
			Primitives::setViewport(kWidth, kHeight);
			gpu->clearRecord();
		}

		void TearDown() override { Primitives::shutdown(); }

		template <typename T>
		std::vector<T> contents(BufferHandle buffer) const {
			const std::span<const uint8_t> bytes = gpu->bufferContents(buffer);
			std::vector<T>				   out(bytes.size() / sizeof(T));
			std::memcpy(out.data(), bytes.data(), out.size() * sizeof(T));
			return out;
		}

		// What the draw's geometry holds now: the last flush's upload, its quads in emit order.
		std::vector<BatchInstance> quads(const backend::NullBackend::RecordedDraw& draw) const {
			return contents<BatchInstance>(gpu->geometry(draw.call.geometry)->vertices);
		}

		static std::vector<float> lefts(const std::vector<BatchInstance>& uploaded) {
			std::vector<float> out;
			for (const BatchInstance& quad : uploaded) {
				out.push_back(quad.corners[0].x);
			}
			return out;
		}

		static void rect(float x, BlendMode blend = BlendMode::Alpha, int32_t key = 0) {
			Primitives::drawRect({.bounds = {x, 0.0F, 10.0F, 10.0F}, .style = {.fill = cedar::Color::red()}, .key = key, .blend = blend});
		}

		static void glyph(float x) {
			const FontRenderer::GlyphQuad quad{
				.position = {x, 0.0F},
				.size = {8.0F, 8.0F},
				.uvMin = {0.0F, 0.0F},
				.uvMax = {0.1F, 0.1F},
				.color = {1.0F, 1.0F, 1.0F, 1.0F},
				.runOrigin = {x, 8.0F}
			};
			Primitives::drawGlyphs(&quad, 1);
		}

		backend::NullBackend* gpu = nullptr;
	};

	TEST_F(FlushTest, InitMakesThePipelineAndTheStreamGeometry) {
		const backend::NullBackend::Counts live = gpu->live();
		EXPECT_EQ(live.pipelines, 1U);
		EXPECT_EQ(live.buffers, 1U);
		EXPECT_EQ(live.geometries, 1U);

		rect(0.0F);
		Primitives::flush();
		ASSERT_EQ(gpu->draws().size(), 1U);
		const PipelineHandle pipeline = gpu->draws()[0].call.pipeline;
		ASSERT_NE(gpu->pipeline(pipeline), nullptr);
		EXPECT_EQ(gpu->pipeline(pipeline)->vertex, base_shader::source().vertex);
		EXPECT_EQ(gpu->pipeline(pipeline)->fragment, base_shader::source().fragment);
		EXPECT_TRUE(gpu->pipeline(pipeline)->hookBlocks.empty());
		EXPECT_EQ(gpu->geometry(gpu->draws()[0].call.geometry)->layout, backend::VertexLayout::Batched);
	}

	TEST_F(FlushTest, AnEmptyFlushSubmitsNothing) {
		Primitives::beginFrame();
		Primitives::endFrame();
		EXPECT_TRUE(gpu->draws().empty());
		EXPECT_TRUE(gpu->uniformWrites().empty());
		EXPECT_EQ(gpu->frames(), 1);
	}

	TEST_F(FlushTest, TheKeySortReachesTheUpload) {
		Primitives::beginFrame();
		rect(0.0F, BlendMode::Alpha, 1);
		rect(20.0F, BlendMode::Alpha, 0);
		rect(40.0F, BlendMode::Alpha, 0);
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const backend::DrawCall& call = gpu->draws()[0].call;
		EXPECT_EQ(call.firstInstance, 0U);
		EXPECT_EQ(call.instanceCount, 3U);

		// Key 0 in submission order, then key 1.
		EXPECT_EQ(lefts(quads(gpu->draws()[0])), (std::vector{20.0F, 40.0F, 0.0F}));
	}

	TEST_F(FlushTest, ACirclesBorderDrawsAtItsKeyStraightAfterItsFill) {
		Primitives::beginFrame();
		Primitives::drawCircle(
			{.center = {100.0F, 100.0F},
			 .radius = 20.0F,
			 .style = {.fill = cedar::Color::red(), .border = cedar::BorderStyle{.color = cedar::Color::white(), .width = 2.0F}},
			 .key = 2}
		);
		rect(0.0F, BlendMode::Alpha, 1);  // submitted after the circle, below its key
		rect(20.0F, BlendMode::Alpha, 2); // submitted after the circle, at its key
		Primitives::endFrame();

		// The key 1 rect, the fill, the border over it at the same key, then the key 2 rect.
		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 4U);
		EXPECT_EQ(static_cast<QuadMode>(uploaded[0].mode), QuadMode::Rect);
		EXPECT_EQ(uploaded[0].corners[0].x, 0.0F);
		EXPECT_EQ(static_cast<QuadMode>(uploaded[1].mode), QuadMode::Arc);
		EXPECT_EQ(uploaded[1].geometry.x, 0.0F); // the fill, no hole
		EXPECT_EQ(static_cast<QuadMode>(uploaded[2].mode), QuadMode::Arc);
		EXPECT_EQ(uploaded[2].geometry.x, 19.0F); // the border's ring
		EXPECT_EQ(uploaded[3].corners[0].x, 20.0F);
	}

	TEST_F(FlushTest, KeysSortAsSignedIntegersAndTiesKeepSubmissionOrder) {
		constexpr int32_t kLowest = std::numeric_limits<int32_t>::min();
		constexpr int32_t kHighest = std::numeric_limits<int32_t>::max();
		Primitives::beginFrame();
		rect(0.0F, BlendMode::Alpha, 0);
		rect(10.0F, BlendMode::Alpha, kHighest);
		rect(20.0F, BlendMode::Alpha, -5);
		glyph(30.0F); // key 0 after the rect at 0
		rect(40.0F, BlendMode::Alpha, 3);
		rect(50.0F, BlendMode::Alpha, -5);
		rect(60.0F, BlendMode::Alpha, kLowest);
		Primitives::endFrame();

		// The lowest key, both -5s as submitted, the rect then the glyph at 0, 3, the highest.
		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(lefts(quads(gpu->draws()[0])), (std::vector{60.0F, 20.0F, 50.0F, 0.0F, 30.0F, 40.0F, 10.0F}));
	}

	TEST_F(FlushTest, AClipIsMappedThroughTheTransformItIsPushedUnder) {
		const auto pushedUnder = [&](const cedar::Mat4& transform, const cedar::Rect& clip) {
			gpu->clearRecord();
			Primitives::beginFrame();
			Primitives::PushTransform(transform);
			Primitives::pushClip(clip);
			rect(0.0F);
			Primitives::popClip();
			Primitives::PopTransform();
			Primitives::endFrame();
			EXPECT_EQ(gpu->draws().size(), 1U);
			return gpu->draws().empty() ? cedar::Vec4(-1.0F) : quads(gpu->draws()[0])[0].clip;
		};
		const cedar::Rect clip{10.0F, 20.0F, 100.0F, 50.0F};
		const cedar::Mat4 identity(1.0F);
		EXPECT_EQ(pushedUnder(identity, clip), cedar::Vec4(10.0F, 20.0F, 110.0F, 70.0F));
		EXPECT_EQ(pushedUnder(glm::translate(identity, cedar::Vec3(30.0F, 40.0F, 0.0F)), clip), cedar::Vec4(40.0F, 60.0F, 140.0F, 110.0F));
		EXPECT_EQ(pushedUnder(glm::scale(identity, cedar::Vec3(2.0F, 0.5F, 1.0F)), clip), cedar::Vec4(20.0F, 10.0F, 220.0F, 35.0F));
		// A mirror turns the rect round; its bounds are the same box.
		EXPECT_EQ(pushedUnder(glm::scale(identity, cedar::Vec3(-1.0F, 1.0F, 1.0F)), clip), cedar::Vec4(-110.0F, 20.0F, -10.0F, 70.0F));
		// A quarter turn takes (x, y) to (-y, x): the box around the turned rect.
		const cedar::Vec4 turned =
			pushedUnder(glm::rotate(identity, std::numbers::pi_v<float> * 0.5F, cedar::Vec3(0.0F, 0.0F, 1.0F)), clip);
		EXPECT_NEAR(turned.x, -70.0F, kTolerance);
		EXPECT_NEAR(turned.y, 10.0F, kTolerance);
		EXPECT_NEAR(turned.z, -20.0F, kTolerance);
		EXPECT_NEAR(turned.w, 110.0F, kTolerance);
	}

	TEST_F(FlushTest, AClipStaysWhereItWasPushedWhateverIsPushedOverIt) {
		const cedar::Mat4 offset = glm::translate(cedar::Mat4(1.0F), cedar::Vec3(30.0F, 0.0F, 0.0F));
		Primitives::beginFrame();
		Primitives::PushTransform(offset);
		Primitives::pushClip(cedar::Rect{0.0F, 0.0F, 100.0F, 100.0F}); // 30 to 130 on screen
		Primitives::PushTransform(offset);							   // a content offset inside the clip
		rect(0.0F);
		Primitives::pushClip(cedar::Rect{50.0F, 0.0F, 100.0F, 50.0F}); // 110 to 210 under both offsets, cut at 130
		rect(60.0F);
		Primitives::popClip();
		Primitives::PopTransform();
		Primitives::popClip();
		Primitives::PopTransform();
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 2U);
		EXPECT_EQ(uploaded[0].corners[0].x, 60.0F);
		EXPECT_EQ(uploaded[0].clip, cedar::Vec4(30.0F, 0.0F, 130.0F, 100.0F));
		EXPECT_EQ(uploaded[1].clip, cedar::Vec4(110.0F, 0.0F, 130.0F, 50.0F));
	}

	TEST_F(FlushTest, AResetPushDrawsUnclippedAndAClipPushedOverItClipsAgain) {
		Primitives::beginFrame();
		Primitives::pushClip(cedar::Rect{0.0F, 0.0F, 50.0F, 50.0F});
		Primitives::pushClipReset();
		rect(100.0F); // outside the clip it escaped
		Primitives::pushClip(cedar::Rect{90.0F, 0.0F, 40.0F, 40.0F});
		rect(95.0F);
		Primitives::popClip();
		Primitives::popClip();
		rect(10.0F); // under the first clip again
		Primitives::popClip();
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 3U);
		EXPECT_EQ(uploaded[0].clip, cedar::Vec4(0.0F)); // none
		EXPECT_EQ(uploaded[1].clip, cedar::Vec4(90.0F, 0.0F, 130.0F, 40.0F));
		EXPECT_EQ(uploaded[2].clip, cedar::Vec4(0.0F, 0.0F, 50.0F, 50.0F));
	}

	TEST_F(FlushTest, ANegativeExtentIsEmptyUnderAMirrorToo) {
		Primitives::beginFrame();
		Primitives::PushTransform(glm::scale(cedar::Mat4(1.0F), cedar::Vec3(-1.0F, -1.0F, 1.0F)));
		Primitives::pushClip(cedar::Rect{-10.0F, -10.0F, -50.0F, 50.0F});
		rect(-5.0F);
		Primitives::popClip();
		Primitives::pushClip(cedar::Rect{-10.0F, -10.0F, 50.0F, -50.0F});
		rect(-5.0F);
		Primitives::popClip();
		Primitives::PopTransform();
		Primitives::endFrame();
		EXPECT_TRUE(gpu->draws().empty());
	}

	TEST_F(FlushTest, ClipsThatShareAnEdgeShareNoPixel) {
		// Half-open, a clip's right and bottom edges are outside it, so the next clip over
		// starts where it ends and the two meet in nothing.
		Primitives::beginFrame();
		Primitives::pushClip(cedar::Rect{0.0F, 0.0F, 50.0F, 50.0F});
		Primitives::pushClip(cedar::Rect{50.0F, 0.0F, 50.0F, 50.0F});
		rect(45.0F);
		Primitives::popClip();
		Primitives::pushClip(cedar::Rect{0.0F, 50.0F, 50.0F, 50.0F});
		rect(45.0F);
		Primitives::popClip();
		Primitives::popClip();
		Primitives::endFrame();
		EXPECT_TRUE(gpu->draws().empty());
	}

	TEST_F(FlushTest, ACirclesFillAndBorderAreAnArcQuadEach) {
		const cedar::Color fill(0.2F, 0.4F, 0.6F, 0.8F);
		const cedar::Color edge(1.0F, 1.0F, 1.0F, 0.5F);
		Primitives::beginFrame();
		Primitives::pushClip(cedar::Rect{10.0F, 20.0F, 200.0F, 100.0F});
		Primitives::drawCircle(
			{.center = {100.0F, 60.0F},
			 .radius = 20.0F,
			 .style = {.fill = fill, .border = cedar::BorderStyle{.color = edge, .width = 4.0F}}}
		);
		Primitives::popClip();
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 2U);

		const float						 pi = std::numbers::pi_v<float>;
		const std::array<cedar::Vec2, 4> corners = {{{-1.0F, -1.0F}, {1.0F, -1.0F}, {1.0F, 1.0F}, {-1.0F, 1.0F}}};
		// Each quad reaches a pixel past its outer radius: the fill's 20, the centred
		// border's 22. A full ring's middle is at pi.
		const auto expectArc = [&](const BatchInstance& quad, float innerRadius, float outerRadius, const cedar::Color& color) {
			const float reach = outerRadius + 1.0F;
			EXPECT_EQ(static_cast<QuadMode>(quad.mode), QuadMode::Arc);
			for (size_t k = 0; k < 4; ++k) {
				EXPECT_NEAR(quad.corners[k].x, 100.0F + (corners[k].x * reach), kTolerance) << k;
				EXPECT_NEAR(quad.corners[k].y, 60.0F + (corners[k].y * reach), kTolerance) << k;
				const cedar::Vec4 c = color.toVec4();
				EXPECT_EQ(quad.fills[k], glm::packUnorm4x8(cedar::Vec4(cedar::Vec3(c) * c.a, c.a)));
			}
			EXPECT_EQ(quad.geometry, cedar::Vec4(innerRadius, outerRadius, pi, pi));
			EXPECT_EQ(glm::unpackHalf2x16(quad.shape[0]).y, 1.0F);
			EXPECT_EQ(quad.clip, cedar::Vec4(10.0F, 20.0F, 210.0F, 120.0F));
		};
		expectArc(uploaded[0], 0.0F, 20.0F, fill);
		expectArc(uploaded[1], 18.0F, 22.0F, edge);
	}

	TEST_F(FlushTest, ACirclesBorderRadiiFollowItsPosition) {
		// The border alone (the fill is transparent, so it adds nothing), radius 20, width 4.
		const auto ring = [&](const cedar::BorderStyle& border) {
			gpu->clearRecord();
			Primitives::beginFrame();
			Primitives::drawCircle(
				{.center = {50.0F, 50.0F}, .radius = 20.0F, .style = {.fill = {1.0F, 1.0F, 1.0F, 0.0F}, .border = border}}
			);
			Primitives::endFrame();
			EXPECT_EQ(gpu->draws().size(), 1U);
			const std::vector<BatchInstance> uploaded = gpu->draws().empty() ? std::vector<BatchInstance>{} : quads(gpu->draws()[0]);
			EXPECT_EQ(uploaded.size(), 1U);
			return uploaded.empty() ? cedar::Vec2(-1.0F) : cedar::Vec2(uploaded[0].geometry.x, uploaded[0].geometry.y);
		};
		using cedar::BorderPosition;
		EXPECT_EQ(ring({.width = 4.0F}), cedar::Vec2(18.0F, 22.0F)); // centred by default, as the line segments were
		EXPECT_EQ(ring({.width = 4.0F, .position = BorderPosition::Center}), cedar::Vec2(18.0F, 22.0F));
		EXPECT_EQ(ring({.width = 4.0F, .position = BorderPosition::Inside}), cedar::Vec2(16.0F, 20.0F));
		EXPECT_EQ(ring({.width = 4.0F, .position = BorderPosition::Outside}), cedar::Vec2(20.0F, 24.0F));
		// Wider than the radius: a disk, its outer edge still where the position puts it.
		EXPECT_EQ(ring({.width = 30.0F, .position = BorderPosition::Inside}), cedar::Vec2(0.0F, 20.0F));
		EXPECT_EQ(ring({.width = 50.0F}), cedar::Vec2(0.0F, 45.0F));
	}

	TEST_F(FlushTest, ACircleWithNoRadiusNoWidthOrNoFillAddsNothing) {
		const cedar::BorderStyle border{.width = 2.0F};
		Primitives::beginFrame();
		Primitives::drawCircle({.center = {50.0F, 50.0F}, .radius = 0.0F, .style = {.border = border}});
		Primitives::drawCircle({.center = {50.0F, 50.0F}, .radius = -5.0F, .style = {.border = border}});
		Primitives::drawCircle(
			{.center = {50.0F, 50.0F},
			 .radius = 5.0F,
			 .style = {.fill = {1.0F, 1.0F, 1.0F, 0.0F}, .border = cedar::BorderStyle{.width = 0.0F}}}
		);
		Primitives::endFrame();
		EXPECT_TRUE(gpu->draws().empty());
	}

	TEST_F(FlushTest, DrawCircleAndDrawArcAgreeOnADiskUnderEveryTransform) {
		// Bit for bit, both quads, and in the additive mode when asked: the same disk.
		const cedar::Mat4 identity(1.0F);
		const cedar::Mat4 turned =
			glm::scale(glm::rotate(glm::translate(identity, {100.3F, 50.7F, 0.0F}), 0.37F, {0.0F, 0.0F, 1.0F}), {1.7F, 1.7F, 1.0F});
		const cedar::Mat4  mirrored = glm::scale(glm::translate(identity, {200.0F, 0.0F, 0.0F}), {-1.0F, 0.5F, 1.0F});
		const cedar::Color color(0.9F, 0.8F, 0.1F, 0.6F);
		for (const cedar::Mat4* transform : {&identity, &turned, &mirrored}) {
			for (const BlendMode blend : {BlendMode::Alpha, BlendMode::Additive}) {
				gpu->clearRecord();
				Primitives::beginFrame();
				Primitives::PushTransform(*transform);
				Primitives::drawCircle({.center = {30.0F, 40.0F}, .radius = 12.5F, .style = {.fill = color}, .blend = blend});
				Primitives::drawArc({.center = {30.0F, 40.0F}, .outerRadius = 12.5F, .color = color, .blend = blend});
				Primitives::PopTransform();
				Primitives::endFrame();

				ASSERT_EQ(gpu->draws().size(), 1U);
				const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
				ASSERT_EQ(uploaded.size(), 2U);
				EXPECT_EQ(std::memcmp(&uploaded[0], &uploaded[1], sizeof(BatchInstance)), 0);
				EXPECT_EQ(static_cast<QuadMode>(uploaded[0].mode), QuadMode::Arc);
				EXPECT_EQ(uploaded[0].flags, blend == BlendMode::Additive ? kQuadAdditive : 0);
			}
		}
	}

	TEST_F(FlushTest, ACirclesQuadsCarryTheTransformAndItsSdfStaysLocal) {
		// The corners go through the transform; the SDF's coordinates and radii stay in the
		// circle's own units, so the disk becomes the ellipse the transform makes of it. The
		// quad's pixel of padding is a local pixel, 1 / sqrt(|det|): 2 here.
		const cedar::Mat4 stretched = glm::scale(
			glm::rotate(glm::translate(cedar::Mat4(1.0F), {80.0F, 60.0F, 0.0F}), 0.5F, {0.0F, 0.0F, 1.0F}), {2.0F, 0.125F, 1.0F}
		);
		Primitives::beginFrame();
		Primitives::PushTransform(stretched);
		Primitives::drawCircle(
			{.center = {10.0F, -5.0F},
			 .radius = 8.0F,
			 .style = {
				 .fill = cedar::Color::red(), .border = cedar::BorderStyle{.width = 2.0F, .position = cedar::BorderPosition::Outside}
			 }}
		);
		Primitives::PopTransform();
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 2U);
		const std::array<cedar::Vec2, 4> corners = {{{-1.0F, -1.0F}, {1.0F, -1.0F}, {1.0F, 1.0F}, {-1.0F, 1.0F}}};
		for (size_t q = 0; q < 2; ++q) {
			const float reach = (q == 0 ? 8.0F : 10.0F) + 2.0F;
			for (size_t k = 0; k < 4; ++k) {
				const cedar::Vec4 local(10.0F + (corners[k].x * reach), -5.0F + (corners[k].y * reach), 0.0F, 1.0F);
				const cedar::Vec4 expected = stretched * local;
				EXPECT_NEAR(uploaded[q].corners[k].x, expected.x, 1e-3F) << q << ", " << k;
				EXPECT_NEAR(uploaded[q].corners[k].y, expected.y, 1e-3F) << q << ", " << k;
			}
			EXPECT_EQ(glm::unpackHalf2x16(uploaded[q].shape[0]).y, 2.0F); // a local pixel
		}
		EXPECT_EQ(uploaded[0].geometry.y, 8.0F);
		EXPECT_EQ(uploaded[1].geometry.x, 8.0F);
		EXPECT_EQ(uploaded[1].geometry.y, 10.0F);
	}

	TEST_F(FlushTest, AlphaAndAdditiveShareOneDrawCall) {
		Primitives::beginFrame();
		rect(0.0F, BlendMode::Alpha);
		rect(20.0F, BlendMode::Additive);
		Primitives::drawArc({.center = {50.0F, 50.0F}, .outerRadius = 8.0F, .blend = BlendMode::Additive});
		rect(40.0F, BlendMode::Alpha);
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(gpu->draws()[0].call.blend, backend::BlendState::Alpha);
		EXPECT_EQ(gpu->draws()[0].call.instanceCount, 4U);
		// The blend rides on the quads instead.
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 4U);
		EXPECT_EQ(uploaded[0].flags & kQuadAdditive, 0);
		EXPECT_EQ(uploaded[1].flags & kQuadAdditive, kQuadAdditive);
		EXPECT_EQ(uploaded[2].flags & kQuadAdditive, kQuadAdditive);
		EXPECT_EQ(static_cast<QuadMode>(uploaded[2].mode), QuadMode::Arc);
	}

	TEST_F(FlushTest, AtlasesAndImagesShareADrawCall) {
		const Texture		atlasTexture = Primitives::createTexture({.width = 4, .height = 4, .format = TextureFormat::Rgb8});
		const Texture		imageTexture = Primitives::createTexture({.width = 4, .height = 4});
		const TextureHandle atlas = atlasTexture.handle();
		const TextureHandle image = imageTexture.handle();
		Primitives::setFontAtlas(atlas);

		Primitives::beginFrame();
		glyph(0.0F);
		rect(10.0F); // a shape takes whatever is bound
		Primitives::drawImage({.texture = image, .bounds = {0.0F, 20.0F, 4.0F, 4.0F}});
		glyph(20.0F);
		Primitives::endFrame();

		const std::vector<backend::NullBackend::RecordedDraw>& draws = gpu->draws();
		ASSERT_EQ(draws.size(), 1U);
		EXPECT_EQ(draws[0].call.textures[0], atlas);
		EXPECT_EQ(draws[0].call.textures[1], image);
		EXPECT_EQ(draws[0].call.firstInstance, 0U);
		EXPECT_EQ(draws[0].call.instanceCount, 4U);
		std::vector<uint8_t> slots;
		for (const BatchInstance& quad : quads(draws[0])) {
			slots.push_back(quad.slot);
		}
		EXPECT_EQ(slots, (std::vector<uint8_t>{0, 0, 1, 0}));
		EXPECT_EQ(gpu->uniformWrites().size(), 1U);
		EXPECT_EQ(Primitives::getStats().drawCalls, 1U);
	}

	TEST_F(FlushTest, ClipBoundsRideOnTheQuadsAndTheUniformsCarryTheFlip) {
		Primitives::beginFrame();
		Primitives::pushClip(cedar::Rect{10.0F, 20.0F, 100.0F, 50.0F});
		rect(0.0F);
		Primitives::pushClip(cedar::Rect{50.0F, 0.0F, 100.0F, 100.0F});
		rect(60.0F);
		Primitives::popClip();
		Primitives::popClip();
		rect(200.0F);
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 3U);
		EXPECT_EQ(uploaded[0].clip, cedar::Vec4(10.0F, 20.0F, 110.0F, 70.0F));
		EXPECT_EQ(uploaded[1].clip, cedar::Vec4(50.0F, 20.0F, 110.0F, 70.0F)); // nested: the intersection
		EXPECT_EQ(uploaded[2].clip, cedar::Vec4(0.0F));

		const backend::DrawUniforms& uniforms = gpu->draws()[0].uniforms;
		EXPECT_EQ(uniforms.instanced, 0);
		EXPECT_EQ(uniforms.viewportHeight, static_cast<float>(kHeight));
		EXPECT_EQ(uniforms.pixelRatio, 1.0F);
		EXPECT_EQ(uniforms.projection, glm::ortho(0.0F, static_cast<float>(kWidth), static_cast<float>(kHeight), 0.0F, -1.0F, 1.0F));
		EXPECT_EQ(uniforms.transform, cedar::Mat4(1.0F));
	}

	TEST_F(FlushTest, ClipsThatMissEachOtherCullWhatIsDrawnUnderThemUntilPopped) {
		const auto clip = [](float x, float width) {
			Primitives::pushClip(cedar::Rect{x, 0.0F, width, 50.0F});
		};
		Primitives::beginFrame();
		clip(0.0F, 50.0F);
		clip(100.0F, 50.0F); // misses the first: the empty clip
		rect(0.0F);
		clip(0.0F, 320.0F); // over the empty clip, still empty
		rect(110.0F);
		Primitives::popClip();
		rect(120.0F);
		Primitives::popClip();
		rect(10.0F); // in the first clip again
		Primitives::popClip();
		rect(200.0F);
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 2U);
		EXPECT_EQ(uploaded[0].corners[0].x, 10.0F);
		EXPECT_EQ(uploaded[0].clip, cedar::Vec4(0.0F, 0.0F, 50.0F, 50.0F));
		EXPECT_EQ(uploaded[1].corners[0].x, 200.0F);
		EXPECT_EQ(uploaded[1].clip, cedar::Vec4(0.0F));
	}

	TEST_F(FlushTest, ANanClipIsEmptyInsideAClipAsAtTheTop) {
		const float nan = std::numeric_limits<float>::quiet_NaN();
		Primitives::beginFrame();
		Primitives::pushClip(cedar::Rect{nan, 0.0F, 50.0F, 50.0F});
		rect(0.0F);
		Primitives::popClip();
		Primitives::pushClip(cedar::Rect{0.0F, 0.0F, 100.0F, 100.0F});
		Primitives::pushClip(cedar::Rect{0.0F, 0.0F, nan, 50.0F});
		rect(10.0F);
		Primitives::pushClip(cedar::Rect{0.0F, 0.0F, 50.0F, 50.0F}); // over the empty clip, still empty
		rect(20.0F);
		Primitives::popClip();
		Primitives::popClip();
		Primitives::popClip();
		Primitives::endFrame();
		EXPECT_TRUE(gpu->draws().empty());
	}

	TEST_F(FlushTest, AClipOrTransformLeftPushedIsDroppedAtTheNextFrame) {
		// A frame whose render threw between its pushes and their pops.
		Primitives::beginFrame();
		Primitives::PushTransform(glm::translate(cedar::Mat4(1.0F), cedar::Vec3(30.0F, 0.0F, 0.0F)));
		Primitives::pushClip(cedar::Rect{0.0F, 0.0F, 50.0F, 50.0F});
		Primitives::pushClip(cedar::Rect{100.0F, 0.0F, 50.0F, 50.0F}); // the empty clip
		Primitives::endFrame();

		Primitives::beginFrame();
		rect(10.0F);
		Primitives::endFrame();
		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 1U);
		EXPECT_EQ(uploaded[0].corners[0].x, 10.0F);
		EXPECT_EQ(uploaded[0].clip, cedar::Vec4(0.0F));
		EXPECT_EQ(Primitives::getCurrentTransform(), cedar::Mat4(1.0F));
	}

	TEST_F(FlushTest, AClipWithNoAreaCullsEveryKindOfDraw) {
		const Texture					 image = Primitives::createTexture({.width = 1, .height = 1});
		const std::array<cedar::Vec2, 3> triangle = {{{0.0F, 0.0F}, {10.0F, 0.0F}, {0.0F, 10.0F}}};
		const std::array<uint16_t, 3>	 triangleIndices = {0, 1, 2};
		Primitives::beginFrame();
		Primitives::pushClip(cedar::Rect{20.0F, 20.0F, 0.0F, 40.0F});
		rect(0.0F);
		Primitives::drawRect({.bounds = {0.0F, 0.0F, 10.0F, 10.0F}, .style = {.boxShadow = cedar::BoxShadow{}}});
		glyph(0.0F);
		Primitives::drawLine({.start = {0.0F, 0.0F}, .end = {10.0F, 10.0F}});
		Primitives::drawTriangles(
			{.vertices = triangle.data(),
			 .indices = triangleIndices.data(),
			 .vertexCount = triangle.size(),
			 .indexCount = triangleIndices.size(),
			 .color = cedar::Color::white(),
			 .antiAlias = true}
		);
		Primitives::drawCircle({.center = {10.0F, 10.0F}, .radius = 5.0F, .style = {.border = cedar::BorderStyle{}}});
		Primitives::drawPolygon({.vertices = triangle, .style = {.border = cedar::LineStyle{}}});
		Primitives::drawPolyline({.points = triangle, .width = 2.0F});
		Primitives::drawArc({.center = {10.0F, 10.0F}, .outerRadius = 5.0F});
		Primitives::drawImage({.texture = image.handle(), .bounds = {0.0F, 0.0F, 4.0F, 4.0F}});
		Primitives::popClip();
		Primitives::endFrame();

		EXPECT_TRUE(gpu->draws().empty());
	}

	TEST_F(FlushTest, ATextureIsFreedOnceByWhicheverOwnerHoldsItLast) {
		{
			Texture				first = Primitives::createTexture({.width = 2, .height = 2});
			const TextureHandle firstHandle = first.handle();
			Texture				moved(std::move(first));
			EXPECT_FALSE(first.isValid()); // NOLINT(bugprone-use-after-move): moved from, as the test means
			EXPECT_EQ(moved.handle(), firstHandle);
			EXPECT_EQ(gpu->live().textures, 1U);

			Texture				second = Primitives::createTexture({.width = 4, .height = 4});
			const TextureHandle secondHandle = second.handle();
			second = std::move(moved); // frees what second held
			EXPECT_EQ(gpu->texture(secondHandle), nullptr);
			EXPECT_NE(gpu->texture(firstHandle), nullptr);
			EXPECT_EQ(gpu->live().textures, 1U);
		}
		EXPECT_EQ(gpu->live().textures, 0U);
		EXPECT_EQ(gpu->texturesMade(), 2);
	}

	TEST_F(FlushTest, AStaleTextureDrawsNothing) {
		Texture				image = Primitives::createTexture({.width = 2, .height = 2});
		const TextureHandle stale = image.handle();
		image = {};
		Primitives::setFontAtlas(stale);

		Primitives::beginFrame();
		Primitives::drawImage({.texture = stale, .bounds = {0.0F, 0.0F, 4.0F, 4.0F}});
		const FontRenderer::GlyphQuad quad{.position = {0.0F, 0.0F}, .size = {8.0F, 8.0F}, .atlas = stale, .pixelRange = 4.0F};
		Primitives::drawGlyphs(&quad, 1);
		glyph(10.0F); // the default atlas, freed too
		Primitives::endFrame();
		EXPECT_TRUE(gpu->draws().empty());
	}

	TEST_F(FlushTest, ATextureFreedUnderAPendingDrawLivesUntilTheFlush) {
		Texture				image = Primitives::createTexture({.width = 2, .height = 2});
		const TextureHandle handle = image.handle();

		Primitives::beginFrame();
		Primitives::drawImage({.texture = handle, .bounds = {0.0F, 0.0F, 4.0F, 4.0F}});
		image = {};
		EXPECT_NE(gpu->texture(handle), nullptr);										 // the draw above still samples it
		Primitives::drawImage({.texture = handle, .bounds = {10.0F, 0.0F, 4.0F, 4.0F}}); // but nothing new does
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(gpu->draws()[0].call.textures[0], handle);
		EXPECT_EQ(gpu->draws()[0].call.instanceCount, 1U);
		EXPECT_EQ(gpu->texture(handle), nullptr);
		EXPECT_EQ(gpu->live().textures, 0U);
	}

	TEST_F(FlushTest, EachFlushIsASubmissionThatStartsTheBuffersOver) {
		Primitives::beginFrame();
		rect(0.0F);
		rect(20.0F);
		Primitives::flush();
		rect(40.0F);
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 2U);
		EXPECT_EQ(gpu->draws()[0].submission, 0);
		EXPECT_EQ(gpu->draws()[1].submission, 1);
		EXPECT_EQ(gpu->draws()[1].call.instanceCount, 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[1]);
		ASSERT_EQ(uploaded.size(), 1U); // the stream buffer holds the second flush only
		EXPECT_EQ(uploaded[0].corners[0].x, 40.0F);
		EXPECT_EQ(gpu->uniformWrites().size(), 2U);

		const Primitives::RenderStats stats = Primitives::getStats();
		EXPECT_EQ(stats.flushCount, 2U);
		EXPECT_EQ(stats.uploadBytes, 3 * sizeof(BatchInstance)); // each flush's quads, once
		EXPECT_EQ(stats.instanceCount, 3U);
		EXPECT_EQ(stats.vertexCount, 18U);
		EXPECT_GE(stats.flushMs, 0.0F);
	}

	TEST_F(FlushTest, GpuTimingBracketsEachSubmissionOnceTurnedOn) {
		Primitives::beginFrameStats();
		Primitives::beginFrame();
		rect(0.0F);
		Primitives::endFrame();
		EXPECT_EQ(gpu->timestampsWritten(), 0); // off by default

		Primitives::setGpuTiming(true);
		for (int frame = 0; frame < 5; ++frame) {
			Primitives::beginFrameStats();
			Primitives::beginFrame();
			rect(0.0F);
			Primitives::flush();
			rect(20.0F);
			Primitives::endFrame();
		}
		EXPECT_EQ(gpu->timestampsWritten(), 20); // two flushes a frame, a pair each
		EXPECT_EQ(Primitives::getGpuFrameTime().frames, 1U);
		EXPECT_TRUE(Primitives::getGpuTiming());

		Primitives::setGpuTiming(false);
		Primitives::beginFrameStats();
		Primitives::beginFrame();
		rect(0.0F);
		Primitives::endFrame();
		EXPECT_EQ(gpu->timestampsWritten(), 20);
	}

	TEST_F(FlushTest, ABatchBegunInsideAFrameAddsToItsStatisticsAndGpuFrame) {
		Primitives::setGpuTiming(true);
		for (int frame = 0; frame < 5; ++frame) {
			Primitives::beginFrameStats();
			Primitives::beginFrame();
			rect(0.0F);
			Primitives::endFrame();
			Primitives::beginFrame(); // an offscreen pass inside the app's frame
			rect(20.0F);
			rect(40.0F);
			Primitives::endFrame();
		}
		const Primitives::RenderStats stats = Primitives::getStats();
		EXPECT_EQ(stats.drawCalls, 2U);
		EXPECT_EQ(stats.instanceCount, 3U);
		EXPECT_EQ(stats.flushCount, 2U);
		EXPECT_EQ(Primitives::getGpuFrameTime().frames, 1U); // five frames, not ten: the first is back four later
		Primitives::setGpuTiming(false);

		Primitives::beginFrameStats();
		EXPECT_EQ(Primitives::getStats().drawCalls, 0U);
	}

	TEST_F(FlushTest, InstancedDrawsCarryTheirCameraAndInstances) {
		cedar::TessellatedMesh triangle;
		triangle.vertices = {{0.0F, 0.0F}, {1.0F, 0.0F}, {0.0F, 1.0F}};
		triangle.indices = {0, 1, 2};
		const backend::NullBackend::Counts before = gpu->live();
		{
			InstancedMeshHandle mesh = Primitives::uploadInstancedMesh(triangle, 8);
			ASSERT_TRUE(mesh.isValid());
			EXPECT_EQ(gpu->live().buffers, before.buffers + 3);
			EXPECT_EQ(gpu->live().geometries, before.geometries + 1);

			const InstanceData instances[2] = {
				InstanceData({1.0F, 2.0F}, 0.0F, 1.0F, cedar::Vec4(1.0F)), InstanceData({3.0F, 4.0F}, 0.5F, 2.0F, cedar::Vec4(0.5F))
			};
			Primitives::drawInstanced(mesh, instances, 2, {.position = {5.0F, 6.0F}, .zoom = 2.0F, .pixelsPerMeter = 16.0F});

			ASSERT_EQ(gpu->draws().size(), 1U);
			const backend::NullBackend::RecordedDraw& draw = gpu->draws()[0];
			EXPECT_EQ(draw.call.instanceCount, 2U);
			EXPECT_EQ(draw.call.indexOffset, 0U);
			EXPECT_EQ(draw.call.indexCount, 3U);
			EXPECT_FALSE(draw.call.textures[0].isValid());
			const backend::GeometryDesc* geometry = gpu->geometry(draw.call.geometry);
			ASSERT_NE(geometry, nullptr);
			EXPECT_EQ(geometry->layout, backend::VertexLayout::InstancedMesh);
			const std::vector<InstanceData> uploaded = contents<InstanceData>(geometry->instances);
			ASSERT_EQ(uploaded.size(), 8U); // the instance buffer's whole capacity
			EXPECT_EQ(uploaded[1].worldPosition, cedar::Vec2(3.0F, 4.0F));
			EXPECT_EQ(uploaded[1].scale, 2.0F);
			const std::vector<uint16_t> meshIndices = contents<uint16_t>(geometry->indices);
			EXPECT_EQ(meshIndices, (std::vector<uint16_t>{0, 1, 2}));

			EXPECT_EQ(draw.uniforms.instanced, 1);
			EXPECT_EQ(draw.uniforms.cameraPosition, cedar::Vec2(5.0F, 6.0F));
			EXPECT_EQ(draw.uniforms.cameraZoom, 2.0F);
			EXPECT_EQ(draw.uniforms.pixelsPerMeter, 16.0F);
			EXPECT_EQ(draw.uniforms.viewportSize, cedar::Vec2(static_cast<float>(kWidth), static_cast<float>(kHeight)));
			EXPECT_EQ(draw.uniforms.bakedAlpha, 1.0F);
			EXPECT_EQ(Primitives::getStats().instanceCount, 2U);
			EXPECT_EQ(Primitives::getStats().uploadBytes, 2 * sizeof(InstanceData)); // what was drawn, not the capacity
		}
		EXPECT_EQ(gpu->live().buffers, before.buffers);
		EXPECT_EQ(gpu->live().geometries, before.geometries);
	}

	TEST_F(FlushTest, AnInstancedMeshUploadsItsEdgeSidesAndZeroWhereItHasNone) {
		static_assert(offsetof(InstancedMeshVertex, position) == 0);
		static_assert(offsetof(InstancedMeshVertex, color) == 8);
		static_assert(offsetof(InstancedMeshVertex, edgeSide) == 24);
		EXPECT_EQ(InstancedMeshVertex{}.edgeSide, 0.0F);
		EXPECT_TRUE(cedar::TessellatedMesh().edgeSides.empty());

		// What the mesh's one draw holds in its vertex buffer.
		const auto uploaded = [&](const cedar::TessellatedMesh& mesh) {
			InstancedMeshHandle handle = Primitives::uploadInstancedMesh(mesh, 1);
			const InstanceData	instance;
			gpu->clearRecord();
			Primitives::drawInstanced(handle, &instance, 1, {});
			return contents<InstancedMeshVertex>(gpu->geometry(gpu->draws().at(0).call.geometry)->vertices);
		};
		cedar::TessellatedMesh quad;
		quad.vertices = {{0.0F, 0.0F}, {1.0F, 0.0F}, {1.0F, 1.0F}, {0.0F, 1.0F}};
		quad.indices = {0, 1, 2, 0, 2, 3};

		// Without sides every vertex is in the shape, white without colours either.
		const std::vector<InstancedMeshVertex> plain = uploaded(quad);
		ASSERT_EQ(plain.size(), 4U);
		for (size_t corner = 0; corner < plain.size(); ++corner) {
			EXPECT_EQ(plain[corner].position, quad.vertices[corner]);
			const cedar::Color& color = plain[corner].color;
			EXPECT_EQ(cedar::Vec4(color.r, color.g, color.b, color.a), cedar::Vec4(1.0F));
			EXPECT_EQ(plain[corner].edgeSide, 0.0F);
		}

		// Sides for the first three: the fourth is past their end.
		quad.edgeSides = {0.0F, 1.0F, 0.5F};
		const std::vector<InstancedMeshVertex> edged = uploaded(quad);
		ASSERT_EQ(edged.size(), 4U);
		EXPECT_EQ(edged[0].edgeSide, 0.0F);
		EXPECT_EQ(edged[1].edgeSide, 1.0F);
		EXPECT_EQ(edged[2].edgeSide, 0.5F);
		EXPECT_EQ(edged[3].edgeSide, 0.0F);

		quad.clear();
		EXPECT_TRUE(quad.edgeSides.empty());
	}

	TEST_F(FlushTest, AnInstancedIndexRangeDrawsItsSliceAndRejectsWhatIsNotWholeTriangles) {
		// Three quads, 18 indices.
		cedar::TessellatedMesh quads;
		for (uint16_t quad = 0; quad < 3; ++quad) {
			const float left = static_cast<float>(quad);
			quads.vertices.insert(quads.vertices.end(), {{left, 0.0F}, {left + 1.0F, 0.0F}, {left + 1.0F, 1.0F}, {left, 1.0F}});
			const auto base = static_cast<uint16_t>(quad * 4);
			quads.indices.insert(
				quads.indices.end(),
				{base,
				 static_cast<uint16_t>(base + 1),
				 static_cast<uint16_t>(base + 2),
				 base,
				 static_cast<uint16_t>(base + 2),
				 static_cast<uint16_t>(base + 3)}
			);
		}
		InstancedMeshHandle mesh = Primitives::uploadInstancedMesh(quads, 4);
		ASSERT_TRUE(mesh.isValid());
		const InstanceData instance;
		Primitives::beginFrameStats();

		Primitives::drawInstanced(mesh, &instance, 1, {}, {.first = 6, .count = 6});
		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(gpu->draws()[0].call.indexOffset, 6U);
		EXPECT_EQ(gpu->draws()[0].call.indexCount, 6U);
		EXPECT_EQ(Primitives::getStats().drawCalls, 1U);
		EXPECT_EQ(Primitives::getStats().triangleCount, 2U);

		// Past the end, empty, and not whole triangles: no draw, no instance upload, no count.
		const uint64_t uploaded = Primitives::getStats().uploadBytes;
		for (const Primitives::IndexRange range : {
				 Primitives::IndexRange{.first = 21},
				 Primitives::IndexRange{.first = 12, .count = 9},
				 Primitives::IndexRange{.first = 6, .count = 0},
				 Primitives::IndexRange{.first = 18},
				 Primitives::IndexRange{.first = 1, .count = 6},
				 Primitives::IndexRange{.first = 6, .count = 4},
				 Primitives::IndexRange{.first = 4},
			 }) {
			Primitives::drawInstanced(mesh, &instance, 1, {}, range);
		}
		EXPECT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(Primitives::getStats().drawCalls, 1U);
		EXPECT_EQ(Primitives::getStats().uploadBytes, uploaded);

		// "To the end" is checked as resolved: a mesh of 7 indices leaves a stray index after its
		// whole triangles, drawn from the start or from index 3.
		cedar::TessellatedMesh ragged = quads;
		ragged.indices.resize(7);
		InstancedMeshHandle raggedMesh = Primitives::uploadInstancedMesh(ragged, 4);
		ASSERT_TRUE(raggedMesh.isValid());
		Primitives::drawInstanced(raggedMesh, &instance, 1, {});
		Primitives::drawInstanced(raggedMesh, &instance, 1, {}, {.first = 3});
		EXPECT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(Primitives::getStats().drawCalls, 1U);
	}

	TEST_F(FlushTest, TheBakedPassBracketsTheCallersDrawsAndRestoresAlpha) {
		Primitives::setBakedAlpha(0.25F); // outside a pass: kept for the next draw, nothing submitted
		EXPECT_TRUE(gpu->uniformWrites().empty());

		Primitives::beginBakedPass({.position = {1.0F, 2.0F}, .zoom = 1.5F, .pixelsPerMeter = 8.0F});
		ASSERT_EQ(gpu->uniformWrites().size(), 1U);
		EXPECT_EQ(gpu->uniformWrites()[0].instanced, 2);
		EXPECT_EQ(gpu->uniformWrites()[0].bakedAlpha, 1.0F);
		EXPECT_EQ(gpu->uniformWrites()[0].cameraZoom, 1.5F);
		EXPECT_EQ(
			gpu->uniformWrites()[0].projection, glm::ortho(0.0F, static_cast<float>(kWidth), static_cast<float>(kHeight), 0.0F, -1.0F, 1.0F)
		);
		EXPECT_EQ(gpu->foreignDrawsBegun(), 1);
		EXPECT_TRUE(gpu->foreignPipeline().isValid());

		Primitives::setBakedAlpha(0.5F); // inside: at once, for the caller's next draw
		ASSERT_EQ(gpu->uniformWrites().size(), 2U);
		EXPECT_EQ(gpu->uniformWrites()[1].bakedAlpha, 0.5F);
		EXPECT_EQ(gpu->uniformWrites()[1].instanced, 2);

		Primitives::endBakedPass();
		EXPECT_EQ(gpu->foreignDrawsEnded(), 1);
		EXPECT_TRUE(gpu->draws().empty()); // the pass's draws are the caller's own

		// The next batch draw reads alpha 1 again.
		rect(0.0F);
		Primitives::flush();
		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(gpu->draws()[0].uniforms.bakedAlpha, 1.0F);
		EXPECT_EQ(gpu->draws()[0].uniforms.instanced, 0);
	}

	TEST_F(FlushTest, FrameAndStateCallsReachTheBackend) {
		Primitives::beginFrame();
		Primitives::invalidateState();
		Primitives::endFrame();
		EXPECT_EQ(gpu->frames(), 1);
		EXPECT_EQ(gpu->invalidations(), 1);

		int width = 0;
		int height = 0;
		Primitives::readBackbuffer({}, width, height);
		EXPECT_EQ(width, kWidth);
		EXPECT_EQ(height, kHeight);
		EXPECT_EQ(gpu->windowWidth(), kWidth);
		std::vector<uint8_t> pixels(static_cast<size_t>(width * height * 4), 9);
		Primitives::readBackbuffer(pixels, width, height);
		EXPECT_EQ(pixels[0], 0);
	}

	namespace {

		const std::array<cedar::Vec2, 4> kSquare = {{{10.0F, 10.0F}, {30.0F, 10.0F}, {30.0F, 30.0F}, {10.0F, 30.0F}}};
		const std::array<uint16_t, 6>	 kSquareIndices = {0, 1, 2, 0, 2, 3};

		// The corners where a feather ring's quads fade out: those whose fill is transparent.
		std::vector<cedar::Vec2> fadedCorners(const std::vector<BatchInstance>& uploaded) {
			std::vector<cedar::Vec2> out;
			for (const BatchInstance& quad : uploaded) {
				for (int k = 0; k < 4; ++k) {
					if (quad.fills[k] == 0U) {
						out.push_back(quad.corners[k]);
					}
				}
			}
			return out;
		}

	} // namespace

	TEST_F(FlushTest, APolygonsFillCarriesItsFeatherRingInItsGroup) {
		Primitives::beginFrame();
		Primitives::drawPolygon({.vertices = kSquare, .style = {.fill = {0.2F, 0.4F, 0.6F, 0.8F}}});
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		// Two triangles, then a quad an edge, its outer two corners transparent.
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 6U);
		const std::vector<cedar::Vec2> faded = fadedCorners(uploaded);
		EXPECT_EQ(faded.size(), 8U);
		// Every outer corner a pixel out from both edges at its corner.
		for (const cedar::Vec2& corner : faded) {
			const bool onX = std::abs(corner.x - 9.0F) < 1e-5F || std::abs(corner.x - 31.0F) < 1e-5F;
			const bool onY = std::abs(corner.y - 9.0F) < 1e-5F || std::abs(corner.y - 31.0F) < 1e-5F;
			EXPECT_TRUE(onX && onY) << corner.x << ", " << corner.y;
		}
		EXPECT_EQ(gpu->draws()[0].call.instanceCount, 6U);

		// Drawn again, from the cache: the same ring.
		gpu->clearRecord();
		Primitives::beginFrame();
		Primitives::drawPolygon({.vertices = kSquare, .style = {.fill = {0.2F, 0.4F, 0.6F, 0.8F}}});
		Primitives::drawPolygon({.vertices = kSquare, .style = {.fill = {0.2F, 0.4F, 0.6F, 0.8F}}});
		Primitives::endFrame();
		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(fadedCorners(quads(gpu->draws()[0])).size(), 16U);
		EXPECT_EQ(gpu->draws()[0].call.instanceCount, 12U);
	}

	TEST_F(FlushTest, ACirclesShadowIsARectShadowRoundedWholeAndAPolygonsIsItsFillMovedAndFeathered) {
		const cedar::BoxShadow shadow{.color = {0.0F, 0.0F, 0.0F, 0.5F}, .blur = 4.0F, .spread = 2.0F, .offset = {3.0F, 5.0F}};
		Primitives::beginFrame();
		Primitives::drawCircle({.center = {100.0F, 100.0F}, .radius = 20.0F, .style = {.shadow = shadow}});
		Primitives::endFrame();
		std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 2U);
		// Behind the fill: the disk grown by the spread, its radius its half size, reaching the blur past it.
		EXPECT_EQ(static_cast<QuadMode>(uploaded[0].mode), QuadMode::Shadow);
		EXPECT_EQ(uploaded[0].geometry, cedar::Vec4(22.0F, 22.0F, 26.0F, 26.0F));
		EXPECT_EQ(glm::unpackHalf2x16(uploaded[0].radii[0]), cedar::Vec2(22.0F, 22.0F));
		EXPECT_EQ(uploaded[0].radii[1], uploaded[0].radii[0]);
		EXPECT_EQ(uploaded[0].corners[0], cedar::Vec2(77.0F, 79.0F));
		EXPECT_EQ(static_cast<QuadMode>(uploaded[1].mode), QuadMode::Arc);

		// A polygon's shadow, no spread: its fill's two triangles and four ring quads moved by the
		// offset, the ring the blur wide, before the fill's own, whose ring is a pixel.
		gpu->clearRecord();
		Primitives::beginFrame();
		Primitives::drawPolygon(
			{.vertices = kSquare,
			 .style = {.fill = cedar::Color::white(), .shadow = cedar::BoxShadow{.blur = 4.0F, .offset = {3.0F, 5.0F}}}}
		);
		Primitives::endFrame();
		uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 12U);
		const std::vector<cedar::Vec2> cast = fadedCorners({uploaded.begin(), uploaded.begin() + 6});
		ASSERT_EQ(cast.size(), 8U);
		for (const cedar::Vec2& corner : cast) {
			const bool onX = std::abs(corner.x - 9.0F) < 1e-4F || std::abs(corner.x - 37.0F) < 1e-4F;
			const bool onY = std::abs(corner.y - 11.0F) < 1e-4F || std::abs(corner.y - 39.0F) < 1e-4F;
			EXPECT_TRUE(onX && onY) << corner.x << ", " << corner.y;
		}
		for (const cedar::Vec2& corner : fadedCorners({uploaded.begin() + 6, uploaded.end()})) {
			EXPECT_TRUE(std::abs(corner.x - 9.0F) < 1e-4F || std::abs(corner.x - 31.0F) < 1e-4F) << corner.x;
		}

		// Spread grows the outline first: the ring's corners move out by it as well.
		gpu->clearRecord();
		Primitives::beginFrame();
		Primitives::drawPolygon(
			{.vertices = kSquare,
			 .style = {.fill = cedar::Color::white(), .shadow = cedar::BoxShadow{.blur = 4.0F, .spread = 2.0F, .offset = {3.0F, 5.0F}}}}
		);
		Primitives::endFrame();
		uploaded = quads(gpu->draws()[0]);
		for (const cedar::Vec2& corner : fadedCorners({uploaded.begin(), uploaded.begin() + 6})) {
			EXPECT_TRUE(std::abs(corner.x - 7.0F) < 1e-4F || std::abs(corner.x - 39.0F) < 1e-4F) << corner.x;
		}
	}

	TEST_F(FlushTest, APolylineDropsTheSamePointsAtEveryZoomAndNoneFurtherOffThanAQuarterPixel) {
		// Drawn at 1x and at 2x, a closed three-point line and a line whose second point turns
		// its butt cap upload the same pieces; under scale(4, 0.25) a point 0.24 units off the
		// line, 0.96 pixels across the stretch, stays.
		const auto pieceVertices = [&](const std::vector<cedar::Vec2>& points, float width, bool closed, const cedar::Mat4& transform) {
			gpu->clearRecord();
			Primitives::beginFrame();
			Primitives::PushTransform(transform);
			Primitives::drawPolyline({.points = points, .width = width, .closed = closed});
			Primitives::PopTransform();
			Primitives::endFrame();
			return gpu->draws().empty() ? size_t{0} : quads(gpu->draws()[0]).size();
		};
		const cedar::Mat4			   one(1.0F);
		const cedar::Mat4			   two = glm::scale(one, cedar::Vec3(2.0F, 2.0F, 1.0F));
		const std::vector<cedar::Vec2> flat = {{10.0F, 10.0F}, {20.0F, 10.2F}, {30.0F, 10.0F}};
		EXPECT_EQ(pieceVertices(flat, 10.0F, true, one), pieceVertices(flat, 10.0F, true, two));
		const std::vector<cedar::Vec2> hooked = {{10.0F, 50.0F}, {11.0F, 50.2F}, {110.0F, 50.2F}};
		EXPECT_EQ(pieceVertices(hooked, 40.0F, false, one), pieceVertices(hooked, 40.0F, false, two));
		const std::vector<cedar::Vec2> bent = {{10.0F, 10.0F}, {10.24F, 20.0F}, {10.0F, 30.0F}};
		const cedar::Mat4			   stretched = glm::scale(one, cedar::Vec3(4.0F, 0.25F, 1.0F));
		const std::vector<cedar::Vec2> straight = {{10.0F, 10.0F}, {10.0F, 30.0F}};
		EXPECT_GT(pieceVertices(bent, 2.0F, false, stretched), pieceVertices(straight, 2.0F, false, stretched));
	}

	TEST_F(FlushTest, AnOutlineThatRepeatsItsFirstPointStillFeathersInEitherWinding) {
		// Tessellated with the repeat, the fan held a zero-area triangle whose edge ran the
		// same way as its neighbour's in one winding, and the fill lost its ring.
		const std::vector<cedar::Vec2> closed = {{10.0F, 10.0F}, {10.0F, 30.0F}, {30.0F, 30.0F}, {30.0F, 10.0F}, {10.0F, 10.0F}};
		const std::vector<cedar::Vec2> reversed(closed.rbegin(), closed.rend());
		for (const std::vector<cedar::Vec2>* outline : {&closed, &reversed}) {
			gpu->clearRecord();
			Primitives::beginFrame();
			Primitives::drawPolygon({.vertices = *outline, .style = {.fill = {0.2F, 0.4F, 0.6F, 0.8F}}});
			Primitives::endFrame();
			ASSERT_EQ(gpu->draws().size(), 1U);
			EXPECT_EQ(fadedCorners(quads(gpu->draws()[0])).size(), 8U);
			EXPECT_EQ(gpu->draws()[0].call.instanceCount, 6U);
		}
	}

	TEST_F(FlushTest, DrawTrianglesIsAliasedUnlessItsAskedToAntiAlias) {
		Primitives::beginFrame();
		Primitives::drawTriangles(
			{.vertices = kSquare.data(),
			 .indices = kSquareIndices.data(),
			 .vertexCount = 4,
			 .indexCount = 6,
			 .color = cedar::Color::white()}
		);
		Primitives::endFrame();
		ASSERT_EQ(gpu->draws().size(), 1U);
		// Exactly the mesh: a flat quad a triangle, its last corner repeated.
		const std::vector<BatchInstance> aliased = quads(gpu->draws()[0]);
		ASSERT_EQ(aliased.size(), 2U);
		for (size_t t = 0; t < 2; ++t) {
			EXPECT_EQ(static_cast<QuadMode>(aliased[t].mode), QuadMode::Flat);
			for (size_t k = 0; k < 4; ++k) {
				EXPECT_EQ(aliased[t].corners[k], kSquare[kSquareIndices[(t * 3) + std::min<size_t>(k, 2)]]) << t << ", " << k;
				EXPECT_EQ(aliased[t].fills[k], 0xFFFFFFFFU);
			}
		}

		gpu->clearRecord();
		Primitives::beginFrame();
		Primitives::drawTriangles(
			{.vertices = kSquare.data(),
			 .indices = kSquareIndices.data(),
			 .vertexCount = 4,
			 .indexCount = 6,
			 .color = cedar::Color::white(),
			 .antiAlias = true}
		);
		Primitives::endFrame();
		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> feathered = quads(gpu->draws()[0]);
		ASSERT_EQ(feathered.size(), 6U);
		EXPECT_EQ(feathered[2].corners[3], cedar::Vec2(9.0F, 9.0F));
		EXPECT_EQ(feathered[2].fills[3], 0U);
		EXPECT_EQ(gpu->draws()[0].call.instanceCount, 6U);
	}

	TEST_F(FlushTest, AMeshWhoseBoundaryPinchesStaysAliasedWhenAskedToAntiAlias) {
		const std::array<cedar::Vec2, 5> bowtie = {{{0.0F, 0.0F}, {10.0F, 0.0F}, {5.0F, 5.0F}, {0.0F, 10.0F}, {10.0F, 10.0F}}};
		const std::array<uint16_t, 6>	 pinched = {0, 1, 2, 2, 4, 3};
		Primitives::beginFrame();
		Primitives::drawTriangles(
			{.vertices = bowtie.data(),
			 .indices = pinched.data(),
			 .vertexCount = 5,
			 .indexCount = 6,
			 .color = cedar::Color::white(),
			 .antiAlias = true}
		);
		Primitives::endFrame();
		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(quads(gpu->draws()[0]).size(), 2U);
		EXPECT_EQ(gpu->draws()[0].call.instanceCount, 2U);
	}

	TEST_F(FlushTest, APolylinesPiecesShareTheirCutsBitForBitThroughTheTransform) {
		// Under a rotation and scale the cut's two ends, transformed once per piece, land
		// on the same floats in both pieces.
		const std::array<cedar::Vec2, 3> elbow = {{{0.0F, 0.0F}, {40.0F, 0.0F}, {40.0F, 40.0F}}};
		Primitives::beginFrame();
		Primitives::PushTransform(
			glm::scale(glm::rotate(glm::translate(cedar::Mat4(1.0F), {100.3F, 50.7F, 0.0F}), 0.37F, {0.0F, 0.0F, 1.0F}), {1.7F, 1.7F, 1.0F})
		);
		Primitives::drawPolyline({.points = elbow, .width = 9.0F, .color = {1.0F, 1.0F, 1.0F, 0.5F}, .join = Primitives::LineJoin::Miter});
		Primitives::PopTransform();
		Primitives::endFrame();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 2U); // two pieces of four corners, a quad each
		const auto shared = [&](int a, int b) {
			return std::memcmp(&uploaded[0].corners[a], &uploaded[1].corners[b], sizeof(cedar::Vec2)) == 0;
		};
		// The first piece ends outer, inner; the second starts inner, outer.
		EXPECT_TRUE(shared(0, 3));
		EXPECT_TRUE(shared(1, 2));
	}

	// The same through the base shader with the test hook, tests/hooks/offset.vert.glsl.
	class FlushHookTest : public ::testing::Test {
	  protected:
		void SetUp() override {
			auto owned = std::make_unique<backend::NullBackend>();
			gpu = owned.get();
			Primitives::init(std::move(owned), offset_hook_shader::source());
			Primitives::setCoordinateSystem(nullptr);
			Primitives::setViewport(32, 32);
			gpu->clearRecord();

			cedar::TessellatedMesh triangle;
			triangle.vertices = {{0.0F, 0.0F}, {1.0F, 0.0F}, {0.0F, 1.0F}};
			triangle.indices = {0, 1, 2};
			mesh = Primitives::uploadInstancedMesh(triangle, 1);
		}

		void TearDown() override {
			mesh = InstancedMeshHandle();
			Primitives::shutdown();
		}

		void drawTriangle() const {
			const InstanceData instance({1.0F, 2.0F}, 0.0F, 1.0F, cedar::Vec4(1.0F));
			Primitives::drawInstanced(mesh, &instance, 1, {});
		}

		static std::vector<std::byte> bytes(const std::array<float, 4>& values) {
			const std::span<const std::byte> raw = std::as_bytes(std::span(values));
			return {raw.begin(), raw.end()};
		}

		static std::vector<std::byte> bytes(std::span<const std::byte> raw) { return {raw.begin(), raw.end()}; }

		backend::NullBackend* gpu = nullptr;
		InstancedMeshHandle	  mesh;
	};

	TEST_F(FlushHookTest, ThePipelineDeclaresTheHooksBlock) {
		Primitives::drawRect({.bounds = {0.0F, 0.0F, 4.0F, 4.0F}, .style = {.fill = cedar::Color::red()}});
		Primitives::flush();
		ASSERT_EQ(gpu->draws().size(), 1U);
		const backend::NullBackend::PipelineRecord* pipeline = gpu->pipeline(gpu->draws()[0].call.pipeline);
		ASSERT_NE(pipeline, nullptr);
		EXPECT_EQ(pipeline->vertex, offset_hook_shader::source().vertex);
		ASSERT_EQ(pipeline->hookBlocks.size(), 1U);
		EXPECT_STREQ(pipeline->hookBlocks[0].hook, "offset");
		EXPECT_STREQ(pipeline->hookBlocks[0].block, "OffsetUniforms");
		EXPECT_EQ(pipeline->hookBlocks[0].binding, 1U);
		EXPECT_EQ(pipeline->hookBlocks[0].size, 16U);
	}

	TEST_F(FlushHookTest, HookUniformsReachTheBackendInOrderWithTheDraws) {
		const std::array<float, 4> first = {1.0F, 2.0F, 3.0F, 4.0F};
		const std::array<float, 4> second = {5.0F, 6.0F, 7.0F, 8.0F};

		drawTriangle(); // the block as it starts: nothing written
		Primitives::setHookUniforms(offset_hook_shader::kOffset, std::as_bytes(std::span(first)));
		drawTriangle();
		Primitives::setHookUniforms("offset", std::as_bytes(std::span(second)));
		drawTriangle();

		ASSERT_EQ(gpu->draws().size(), 3U);
		EXPECT_TRUE(gpu->draws()[0].hookBlock(1).empty());
		EXPECT_EQ(bytes(gpu->draws()[1].hookBlock(1)), bytes(first));
		EXPECT_EQ(bytes(gpu->draws()[2].hookBlock(1)), bytes(second));
		ASSERT_EQ(gpu->hookUniformWrites().size(), 2U);
		EXPECT_EQ(gpu->hookUniformWrites()[0].binding, 1U);
		EXPECT_EQ(gpu->hookUniformWrites()[1].bytes, bytes(second));
	}

	TEST_F(FlushHookTest, AnUnknownHookOrBlockOrTheWrongSizeWritesNothing) {
		const std::array<float, 4>		 values = {1.0F, 2.0F, 3.0F, 4.0F};
		const std::span<const std::byte> all = std::as_bytes(std::span(values));
		Primitives::setHookUniforms(offset_hook_shader::kOffset, all.first(8));
		Primitives::setHookUniforms("offsets", all);
		Primitives::setHookUniforms({.hook = "offset", .block = "OffsetUniforms", .binding = 2, .size = 16}, all);
		EXPECT_TRUE(gpu->hookUniformWrites().empty());

		Primitives::shutdown();
		Primitives::setHookUniforms(offset_hook_shader::kOffset, all); // after shutdown: nothing to write to
		auto				  owned = std::make_unique<backend::NullBackend>();
		backend::NullBackend* other = owned.get();
		Primitives::init(std::move(owned), base_shader::source());
		Primitives::setHookUniforms(offset_hook_shader::kOffset, all); // a base shader without the hook
		EXPECT_TRUE(other->hookUniformWrites().empty());
	}

	// The same through the base shader with the test fill hook, tests/fill_hooks/stripes.frag.glsl.
	class FlushFillHookTest : public ::testing::Test {
	  protected:
		static constexpr std::array<uint32_t, 3> kParams = {0x11223344U, 0x55667788U, 0x99AABBCCU};

		void SetUp() override {
			auto owned = std::make_unique<backend::NullBackend>();
			gpu = owned.get();
			Primitives::init(std::move(owned), stripes_shader::source());
			Primitives::setCoordinateSystem(nullptr);
			Primitives::setViewport(32, 32);
			gpu->clearRecord();
		}

		void TearDown() override { Primitives::shutdown(); }

		static void rect(
			float										x,
			const Primitives::Fill&						fill,
			const std::optional<cedar::LinearGradient>& gradient = std::nullopt,
			const char*									id = nullptr
		) {
			Primitives::drawRect(
				{.bounds = {x, 0.0F, 4.0F, 4.0F}, .style = {.fill = cedar::Color::red(), .gradient = gradient}, .fill = fill, .id = id}
			);
		}

		static void shift(float by) {
			const std::array<float, 4> values = {by, 0.0F, 0.0F, 0.0F};
			Primitives::setHookUniforms(stripes_shader::kStripes, std::as_bytes(std::span(values)));
		}

		std::vector<BatchInstance> quads(const backend::NullBackend::RecordedDraw& draw) const {
			const std::span<const uint8_t> bytes = gpu->bufferContents(gpu->geometry(draw.call.geometry)->vertices);
			std::vector<BatchInstance>	   out(bytes.size() / sizeof(BatchInstance));
			std::memcpy(out.data(), bytes.data(), out.size() * sizeof(BatchInstance));
			return out;
		}

		backend::NullBackend* gpu = nullptr;
	};

	TEST_F(FlushFillHookTest, AHookedRectCarriesItsIndexAndParamsWhichTheRecordReadsBack) {
		const Texture				  first = Primitives::createTexture({.width = 1, .height = 1});
		const Texture				  second = Primitives::createTexture({.width = 1, .height = 1});
		const std::array<uint32_t, 3> other = {1U, 2U, 3U};
		const cedar::LinearGradient	  fade{.from = cedar::Color::white(), .to = cedar::Color::blue()};
		rect(0.0F, {.hook = &stripes_shader::kStripesFill, .params = kParams});
		rect(4.0F, {});
		Primitives::drawImage({.texture = first.handle(), .bounds = {8.0F, 0.0F, 4.0F, 4.0F}});
		Primitives::drawImage({.texture = second.handle(), .bounds = {12.0F, 0.0F, 4.0F, 4.0F}}); // slot 1, not a fill hook
		rect(16.0F, {.hook = &stripes_shader::kStripesFill, .params = other}, fade);			  // one fill: the gradient goes
		Primitives::flush();

		ASSERT_EQ(gpu->draws().size(), 1U);
		const std::vector<backend::NullBackend::RecordedFill>& fills = gpu->draws()[0].fills;
		ASSERT_EQ(fills.size(), 2U);
		EXPECT_EQ(fills[0].instance, 0U);
		EXPECT_EQ(fills[0].index, stripes_shader::kStripesFill.index);
		EXPECT_EQ(fills[0].params, kParams);
		EXPECT_EQ(fills[1].instance, 4U);
		EXPECT_EQ(fills[1].params, other);

		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 5U);
		const uint32_t red = glm::packUnorm4x8(cedar::Vec4(1.0F, 0.0F, 0.0F, 1.0F));
		EXPECT_EQ(uploaded[0].slot, 1U);
		EXPECT_EQ(uploaded[0].fills[0], red);
		EXPECT_EQ(uploaded[0].fills[3], kParams[2]);
		EXPECT_EQ(uploaded[1].slot, 0U);
		EXPECT_EQ(uploaded[3].slot, 1U);
		EXPECT_EQ(uploaded[4].fills[0], red); // style.fill, not the gradient's first stop
	}

	TEST_F(FlushFillHookTest, AHookFromAnotherShaderDrawsAsAPlainRect) {
		const backend::FillHook		foreign{.hook = "paper", .index = 1};
		const backend::FillHook		renumbered{.hook = "stripes", .index = 2};
		const cedar::LinearGradient fade{.from = cedar::Color::white(), .to = cedar::Color::blue()};
		rect(0.0F, {.hook = &foreign, .params = kParams}, fade, "sheet");
		rect(4.0F, {.hook = &renumbered, .params = kParams}, std::nullopt, "sheet");
		Primitives::flush();

		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_TRUE(gpu->draws()[0].fills.empty());
		const std::vector<BatchInstance> uploaded = quads(gpu->draws()[0]);
		ASSERT_EQ(uploaded.size(), 2U);
		EXPECT_EQ(uploaded[0].slot, 0U);
		EXPECT_EQ(uploaded[0].fills[0], glm::packUnorm4x8(cedar::Vec4(1.0F))); // its gradient, kept
		EXPECT_EQ(uploaded[1].fills[1], glm::packUnorm4x8(cedar::Vec4(1.0F, 0.0F, 0.0F, 1.0F)));
	}

	TEST_F(FlushFillHookTest, ItsBlockFlushesFirstOnlyWhenAPendingRectNamesIt) {
		const auto bytes = [](float by) {
			const std::array<float, 4>		 values = {by, 0.0F, 0.0F, 0.0F};
			const std::span<const std::byte> raw = std::as_bytes(std::span(values));
			return std::vector<std::byte>(raw.begin(), raw.end());
		};
		const auto read = [](std::span<const std::byte> block) {
			return std::vector<std::byte>(block.begin(), block.end());
		};
		rect(0.0F, {});
		shift(2.0F); // nothing pending names the hook: no flush
		EXPECT_TRUE(gpu->draws().empty());

		rect(4.0F, {.hook = &stripes_shader::kStripesFill, .params = kParams});
		shift(4.0F); // the two rects go first, with the block they were drawn under
		ASSERT_EQ(gpu->draws().size(), 1U);
		EXPECT_EQ(gpu->draws()[0].call.instanceCount, 2U);
		rect(8.0F, {.hook = &stripes_shader::kStripesFill, .params = kParams});
		Primitives::flush();

		ASSERT_EQ(gpu->draws().size(), 2U);
		EXPECT_EQ(read(gpu->draws()[0].hookBlock(stripes_shader::kStripes.binding)), bytes(2.0F));
		EXPECT_EQ(read(gpu->draws()[1].hookBlock(stripes_shader::kStripes.binding)), bytes(4.0F));
	}

	TEST(FlushNoBackendTest, InitWithoutABackendLeavesTheRendererOff) {
		Primitives::init(std::unique_ptr<backend::Backend>{}, base_shader::source());
		Primitives::beginFrame();
		Primitives::drawRect({.bounds = {0.0F, 0.0F, 1.0F, 1.0F}});
		Primitives::endFrame();
		EXPECT_FALSE(Primitives::createTexture({.width = 1, .height = 1}).isValid());
		EXPECT_EQ(backend::active(), nullptr);
	}

	TEST(BatchRendererLifetimeTest, ItsObjectsGoWithIt) {
		backend::NullBackend gpu;
		{
			BatchRenderer batch(gpu, base_shader::source());
			EXPECT_EQ(gpu.live().pipelines, 1U);
			EXPECT_EQ(gpu.live().buffers, 1U);
			EXPECT_EQ(gpu.live().geometries, 1U);
		}
		EXPECT_EQ(gpu.live().pipelines, 0U);
		EXPECT_EQ(gpu.live().buffers, 0U);
		EXPECT_EQ(gpu.live().geometries, 0U);
	}

} // namespace cedar
