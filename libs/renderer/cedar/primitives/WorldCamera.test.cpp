// The world camera's turn and bend (docs/world-camera.md): what reaches the backend, headless on the
// null backend, and where each path that draws through the camera puts known points, drawn into a
// RenderTarget on a hidden GL 3.3 core context and read back (skipped where no context can be made).

#include "cedar/primitives/WorldCamera.h"

#include "BaseShader.h"
#include "cedar/backend/NullBackend.h"
#include "cedar/backend/gl/GLBackend.h"
#include "cedar/primitives/Primitives.h"
#include "cedar/resources/RenderTarget.h"
#include "cedar/vector/Types.h"
#include "generated/OffsetHookShader.h"

#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <glm/gtc/packing.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace cedar {

	using Primitives::BakedVertices;
	using Primitives::MaskElement;
	using Primitives::MaskImage;
	using Primitives::MaskLayer;
	using Primitives::WorldCamera;

	namespace {
		constexpr float kPi = std::numbers::pi_v<float>;

		// A regular polygon of 24 sides about `center`, added to `mesh`.
		void addDisc(cedar::TessellatedMesh& mesh, cedar::Vec2 center, float radius) {
			constexpr uint16_t kSides = 24;
			const auto		   first = static_cast<uint16_t>(mesh.vertices.size());
			mesh.vertices.push_back(center);
			for (uint16_t side = 0; side < kSides; ++side) {
				const float angle = 2.0F * kPi * static_cast<float>(side) / static_cast<float>(kSides);
				mesh.vertices.push_back(center + (cedar::Vec2(std::cos(angle), std::sin(angle)) * radius));
				mesh.indices.insert(
					mesh.indices.end(),
					{first, static_cast<uint16_t>(first + 1 + side), static_cast<uint16_t>(first + 1 + ((side + 1) % kSides))}
				);
			}
		}

		// A width x height rectangle about the origin.
		cedar::TessellatedMesh rectangleMesh(float width, float height) {
			const cedar::Vec2	   half(width * 0.5F, height * 0.5F);
			cedar::TessellatedMesh mesh;
			mesh.vertices = {{-half.x, -half.y}, {half.x, -half.y}, {half.x, half.y}, {-half.x, half.y}};
			mesh.indices = {0, 1, 2, 0, 2, 3};
			return mesh;
		}
	} // namespace

	// --- On the null backend ---

	class WorldCameraUniformsTest : public ::testing::Test {
	  protected:
		void SetUp() override {
			auto owned = std::make_unique<backend::NullBackend>();
			gpu = owned.get();
			Primitives::init(std::move(owned), base_shader::source());
			Primitives::setCoordinateSystem(nullptr);
			Primitives::setViewport(64, 64);
			mesh = Primitives::uploadInstancedMesh(rectangleMesh(4.0F, 4.0F), 1);
			Primitives::beginFrame();
			gpu->clearRecord();
		}

		void TearDown() override {
			mesh = InstancedMeshHandle();
			Primitives::shutdown();
		}

		backend::NullBackend* gpu = nullptr;
		InstancedMeshHandle	  mesh;
	};

	TEST_F(WorldCameraUniformsTest, TheTurnGoesAsItsCosineAndSineAndNoneIsExactlyOneAndZero) {
		const InstanceData instance;
		Primitives::drawInstanced(mesh, &instance, 1, {});
		Primitives::beginBakedPass({});
		Primitives::endBakedPass();
		Primitives::drawInstanced(mesh, &instance, 1, {.turn = 0.5F, .bend = {0.25F, -0.125F}});
		Primitives::beginBakedPass({.turn = 0.5F, .bend = {0.25F, -0.125F}});
		Primitives::endBakedPass();

		const std::vector<backend::DrawUniforms>& writes = gpu->uniformWrites();
		ASSERT_EQ(writes.size(), 4U);
		for (size_t index = 0; index < 2; ++index) {
			EXPECT_EQ(writes[index].cameraTurn, cedar::Vec2(1.0F, 0.0F));
			EXPECT_EQ(writes[index].cameraBend, cedar::Vec2(0.0F, 0.0F));
		}
		for (size_t index = 2; index < 4; ++index) {
			EXPECT_EQ(writes[index].cameraTurn, cedar::Vec2(std::cos(0.5F), std::sin(0.5F)));
			EXPECT_EQ(writes[index].cameraBend, cedar::Vec2(0.25F, -0.125F));
		}
	}

	TEST_F(WorldCameraUniformsTest, ABakedPassIsFlatUnlessItsVerticesAreSaidToBeUpright) {
		Primitives::beginBakedPass({});
		Primitives::endBakedPass();
		Primitives::beginBakedPass({}, BakedVertices::Upright);
		Primitives::endBakedPass();
		const std::vector<backend::DrawUniforms>& writes = gpu->uniformWrites();
		ASSERT_EQ(writes.size(), 2U);
		EXPECT_EQ(writes[0].instanced, 2);
		EXPECT_EQ(writes[1].instanced, 3);
	}

	TEST_F(WorldCameraUniformsTest, MasksThatDifferOnlyInTheTurnOrTheBendAreBuiltApart) {
		const std::array<WorldCamera, 4> cameras = {{{}, {}, {.turn = 0.5F}, {.bend = {0.0F, 0.01F}}}};
		for (const WorldCamera& camera : cameras) {
			const std::array<MaskLayer, 1> mask = {{{.image = MaskImage::mesh(mesh, camera)}}};
			Primitives::drawRect({.bounds = {0.0F, 0.0F, 64.0F, 64.0F}, .style = {.fill = cedar::Color::red()}, .mask = mask});
		}
		Primitives::endFrame();
		EXPECT_EQ(gpu->stencilClears().size(), 3U); // the first two share one
	}

	// --- Pixels on GL ---

	class WorldCameraDrawTest : public ::testing::Test {
	  protected:
		static constexpr int   kSize = 256;
		static constexpr float kHalf = static_cast<float>(kSize) * 0.5F;
		static constexpr float kScale = 2.0F; // pixels a world unit, under every camera here
		static constexpr float kMarkRadius = 2.0F;

		// The paths that draw through the camera.
		enum class Path : uint8_t { Instanced, Baked, MaskLayer, MaskElement };
		static constexpr std::array<Path, 4> kPaths = {Path::Instanced, Path::Baked, Path::MaskLayer, Path::MaskElement};

		WorldCameraDrawTest() = default;
		explicit WorldCameraDrawTest(const backend::ShaderSource& (*source)())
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
			Primitives::init(std::move(gl), shader());
			Primitives::setCoordinateSystem(nullptr);
			Primitives::setViewport(kSize, kSize);
			target = RenderTarget::create(kSize, kSize, TextureFormat::Rgba8, RenderTarget::Attachments::ColourAndStencil);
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

		// Run `draw` into the target over opaque black, then read it back.
		template <typename Draw>
		void render(Draw draw) {
			target.begin();
			Primitives::clear(cedar::Color(0.0F, 0.0F, 0.0F, 1.0F));
			Primitives::beginFrame();
			draw();
			Primitives::endFrame();
			target.end();
			pixels.assign(static_cast<size_t>(kSize) * kSize * 4, 0);
			target.readPixels(pixels);
		}

		// `mesh`, in world space, through `camera` by `path`, in `color`.
		static void drawMesh(Path path, const cedar::TessellatedMesh& mesh, const WorldCamera& camera, const cedar::Color& color) {
			if (path == Path::Baked) {
				drawBaked(mesh, camera, color);
				return;
			}
			const InstancedMeshHandle handle = Primitives::uploadInstancedMesh(mesh, 1);
			if (path == Path::Instanced) {
				const InstanceData origin({0.0F, 0.0F}, 0.0F, 1.0F, color);
				Primitives::drawInstanced(handle, &origin, 1, camera);
				return;
			}
			const std::array<MaskElement, 1> elements = {{{.mesh = {handle, camera}}}};
			const std::array<MaskLayer, 1>	 mask = {
				  {{.image = path == Path::MaskLayer ? MaskImage::mesh(handle, camera) : MaskImage::svgMask(elements)}}
			  };
			const float reach = static_cast<float>(kSize) + 8.0F; // the rect's own soft edge falls outside
			Primitives::drawRect({.bounds = {-4.0F, -4.0F, reach, reach}, .style = {.fill = color}, .mask = mask});
			Primitives::flush();
		}

		// The mesh in vertex arrays of the test's own, under the baked pass. `fromBase` is each
		// vertex's offset from its base point, as two halves; without it the array has no such attribute.
		static void drawBaked(
			const cedar::TessellatedMesh& mesh,
			const WorldCamera&			  camera,
			const cedar::Color&			  color,
			BakedVertices				  baked = BakedVertices::Flat,
			std::span<const cedar::Vec2>  fromBase = {}
		) {
			std::vector<InstancedMeshVertex> vertices;
			vertices.reserve(mesh.vertices.size());
			for (const cedar::Vec2& position : mesh.vertices) {
				vertices.push_back({.position = position, .color = color});
			}
			GLuint				  vertexArray = 0;
			std::array<GLuint, 3> buffers{};
			glGenVertexArrays(1, &vertexArray);
			glGenBuffers(3, buffers.data());
			glBindVertexArray(vertexArray);
			glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
			glBufferData(
				GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(InstancedMeshVertex)), vertices.data(), GL_STATIC_DRAW
			);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
			glBufferData(
				GL_ELEMENT_ARRAY_BUFFER,
				static_cast<GLsizeiptr>(mesh.indices.size() * sizeof(uint16_t)),
				mesh.indices.data(),
				GL_STATIC_DRAW
			);
			const auto attribute = [](GLuint location, GLint count, size_t offset) {
				glEnableVertexAttribArray(location);
				glVertexAttribPointer(
					location,
					count,
					GL_FLOAT,
					GL_FALSE,
					sizeof(InstancedMeshVertex),
					reinterpret_cast<const void*>(offset) // NOLINT(performance-no-int-to-ptr)
				);
			};
			attribute(0, 2, offsetof(InstancedMeshVertex, position));
			attribute(2, 4, offsetof(InstancedMeshVertex, color));
			if (!fromBase.empty()) {
				std::vector<uint32_t> halves;
				halves.reserve(fromBase.size());
				for (const cedar::Vec2& offset : fromBase) {
					halves.push_back(glm::packHalf2x16(offset));
				}
				glBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
				glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(halves.size() * sizeof(uint32_t)), halves.data(), GL_STATIC_DRAW);
				glEnableVertexAttribArray(14);
				glVertexAttribPointer(14, 2, GL_HALF_FLOAT, GL_FALSE, sizeof(uint32_t), nullptr);
			}

			Primitives::flush();
			Primitives::beginBakedPass(camera, baked);
			glBindVertexArray(vertexArray);
			glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.indices.size()), GL_UNSIGNED_SHORT, nullptr);
			glBindVertexArray(0);
			Primitives::endBakedPass();
			glDeleteBuffers(3, buffers.data());
			glDeleteVertexArrays(1, &vertexArray);
		}

		// Where the camera puts a world point, by the formula in WorldCamera.h, worked in doubles.
		static cedar::Vec2 onScreen(const WorldCamera& camera, cedar::Vec2 world) {
			const std::complex<double> offset(
				static_cast<double>(world.x) - camera.position.x, static_cast<double>(world.y) - camera.position.y
			);
			const std::complex<double> bend(camera.bend.x, camera.bend.y);
			const std::complex<double> placed =
				std::polar(static_cast<double>(camera.zoom) * camera.pixelsPerMeter, static_cast<double>(camera.turn)) *
				(offset + (bend * offset * offset));
			return {kHalf + static_cast<float>(placed.real()), kHalf + static_cast<float>(placed.imag())};
		}

		// The pixel at (x, y), y down, as RGBA8; readPixels rows run bottom up.
		std::array<int, 4> pixel(int x, int y) const {
			const size_t at = ((static_cast<size_t>(kSize - 1 - y) * kSize) + static_cast<size_t>(x)) * 4;
			return {pixels[at], pixels[at + 1], pixels[at + 2], pixels[at + 3]};
		}

		// Whether anything but the black it was cleared to is at (x, y).
		bool lit(int x, int y) const {
			const std::array<int, 4> color = pixel(x, y);
			return color[0] + color[1] + color[2] > 0;
		}

		int litCount() const {
			int count = 0;
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					count += lit(x, y) ? 1 : 0;
				}
			}
			return count;
		}

		// A disc is centred on each of `expected`, to a third of a pixel, and nothing is drawn anywhere else.
		void expectMarks(std::span<const cedar::Vec2> expected, const std::string& what, float tolerance = 0.33F) const {
			int counted = 0;
			for (const cedar::Vec2& point : expected) {
				constexpr int kReach = 9;
				cedar::Vec2	  sum(0.0F, 0.0F);
				int			  count = 0;
				for (int y = static_cast<int>(point.y) - kReach; y <= static_cast<int>(point.y) + kReach; ++y) {
					for (int x = static_cast<int>(point.x) - kReach; x <= static_cast<int>(point.x) + kReach; ++x) {
						if (x >= 0 && y >= 0 && x < kSize && y < kSize && lit(x, y)) {
							sum += cedar::Vec2(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F);
							++count;
						}
					}
				}
				ASSERT_GT(count, 20) << what << ": no mark at " << point.x << ", " << point.y;
				EXPECT_NEAR(sum.x / static_cast<float>(count), point.x, tolerance) << what;
				EXPECT_NEAR(sum.y / static_cast<float>(count), point.y, tolerance) << what;
				counted += count;
			}
			EXPECT_EQ(litCount(), counted) << what;
		}

		static WorldCamera camera(float turn, cedar::Vec2 bend = {0.0F, 0.0F}) {
			return {.position = {100.0F, -40.0F}, .zoom = 0.5F, .pixelsPerMeter = 4.0F, .turn = turn, .bend = bend};
		}

		// Turned, bent, and both. The bends move a point 45 units out by 4 units, 8 pixels.
		static std::vector<WorldCamera> cameras() {
			return {
				camera(0.0F),
				camera(0.6F),
				camera(-2.4F),
				camera(kPi),
				camera(0.0F, {0.002F, 0.0F}),
				camera(0.0F, {0.0F, 0.002F}),
				camera(0.6F, {0.0012F, -0.0016F}),
				camera(-2.4F, {-0.0016F, 0.0012F}),
			};
		}

		static std::string name(const WorldCamera& camera, Path path) {
			return "path " + std::to_string(static_cast<int>(path)) + ", turn " + std::to_string(camera.turn) + ", bend " +
				   std::to_string(camera.bend.x) + ", " + std::to_string(camera.bend.y);
		}

		GLFWwindow*			 window = nullptr;
		RenderTarget		 target;
		std::vector<uint8_t> pixels;

	  private:
		const backend::ShaderSource& (*shader)() = base_shader::source;
	};

	TEST_F(WorldCameraDrawTest, AQuarterTurnTakesEastToSouthAndABendTakesTheSquareOfTheOffset) {
		cedar::TessellatedMesh east;
		addDisc(east, {120.0F, -40.0F}, kMarkRadius); // 20 units along +x from the camera
		cedar::TessellatedMesh south;
		addDisc(south, {100.0F, -20.0F}, kMarkRadius); // and along +y
		for (const Path path : kPaths) {
			const std::string what = name({}, path);
			render([&] { drawMesh(path, east, camera(kPi * 0.5F), cedar::Color::white()); });
			expectMarks(std::array{cedar::Vec2(128.0F, 168.0F)}, what);
			render([&] { drawMesh(path, south, camera(kPi * 0.5F), cedar::Color::white()); });
			expectMarks(std::array{cedar::Vec2(88.0F, 128.0F)}, what);

			// 0.01 * 20^2 is 4 units, 8 pixels: along +x where the offset squared is real and
			// positive, along -x where the offset is imaginary, and turned a quarter by a bend of i.
			render([&] { drawMesh(path, east, camera(0.0F, {0.01F, 0.0F}), cedar::Color::white()); });
			expectMarks(std::array{cedar::Vec2(176.0F, 128.0F)}, what);
			render([&] { drawMesh(path, south, camera(0.0F, {0.01F, 0.0F}), cedar::Color::white()); });
			expectMarks(std::array{cedar::Vec2(120.0F, 168.0F)}, what);
			render([&] { drawMesh(path, east, camera(0.0F, {0.0F, 0.01F}), cedar::Color::white()); });
			expectMarks(std::array{cedar::Vec2(168.0F, 136.0F)}, what);
		}
	}

	TEST_F(WorldCameraDrawTest, EveryPathPutsKnownPointsOnTheirPixelsTurnedAndBent) {
		constexpr std::array<cedar::Vec2, 5> kOffsets = {{{0.0F, 0.0F}, {45.0F, 0.0F}, {0.0F, 30.0F}, {-35.0F, -25.0F}, {20.0F, -42.0F}}};
		for (const WorldCamera& camera : cameras()) {
			cedar::TessellatedMesh	 marks;
			std::vector<cedar::Vec2> expected;
			for (const cedar::Vec2& offset : kOffsets) {
				addDisc(marks, camera.position + offset, kMarkRadius);
				expected.push_back(onScreen(camera, camera.position + offset));
			}
			for (const Path path : kPaths) {
				render([&] { drawMesh(path, marks, camera, cedar::Color::white()); });
				expectMarks(expected, name(camera, path));
			}
		}
	}

	TEST_F(WorldCameraDrawTest, InstancesWithTheirOwnTransformsArePlacedByTheSameCamera) {
		cedar::TessellatedMesh disc;
		addDisc(disc, {3.0F, 0.0F}, 1.0F); // off its instance's origin, so the rotation and scale show
		const InstancedMeshHandle mesh = Primitives::uploadInstancedMesh(disc, 2);
		for (const WorldCamera& camera : cameras()) {
			const std::array<InstanceData, 2> instances = {
				InstanceData(camera.position + cedar::Vec2(30.0F, 10.0F), 0.0F, 2.0F, cedar::Color::white()),
				InstanceData(camera.position + cedar::Vec2(-20.0F, 15.0F), kPi * 0.5F, 2.0F, cedar::Color::white()),
			};
			render([&] { Primitives::drawInstanced(mesh, instances.data(), 2, camera); });
			expectMarks(
				std::array{
					onScreen(camera, camera.position + cedar::Vec2(36.0F, 10.0F)),
					onScreen(camera, camera.position + cedar::Vec2(-20.0F, 21.0F))
				},
				name(camera, Path::Instanced)
			);
		}
	}

	TEST_F(WorldCameraDrawTest, AMapsDerivativesMakeTheCameraThatDrawsItsSheetWhereItBelongs) {
		// Two sheets of one ground, a point z of the first at f(z) = c * e^(z / 500) on the second, a
		// conformal map. The first drawn through the camera docs/world-camera.md makes from f'
		// and f'' lands where f puts it, under a plain camera on the second sheet. What is left
		// is the third order, |offset|^3 / (6 * 500^2), an eighth of a pixel at 45 units.
		constexpr double		   kLength = 500.0;
		const std::complex<double> factor = std::polar(kLength * 0.8, 1.1);
		const auto				   map = [&](std::complex<double> point) {
			return factor * std::exp(point / kLength);
		};
		const std::complex<double> center(37.0, 12.0);
		const std::complex<double> first = map(center) / kLength;
		const std::complex<double> second = first / kLength;
		const std::complex<double> bend = second / (2.0 * first);
		const WorldCamera		   sheet{
					 .position = {37.0F, 12.0F},
					 .zoom = static_cast<float>(0.5 * std::abs(first)),
					 .pixelsPerMeter = 4.0F,
					 .turn = static_cast<float>(std::arg(first)),
					 .bend = {static_cast<float>(bend.real()), static_cast<float>(bend.imag())},
		 };
		cedar::TessellatedMesh	 marks;
		std::vector<cedar::Vec2> expected;
		for (const std::complex<double> offset : {std::complex(0.0, 0.0), {45.0, 0.0}, {0.0, 45.0}, {-32.0, -32.0}, {32.0, -32.0}}) {
			const std::complex<double> point = center + offset;
			addDisc(marks, {static_cast<float>(point.real()), static_cast<float>(point.imag())}, kMarkRadius);
			const std::complex<double> placed = static_cast<double>(kScale) * (map(point) - map(center));
			expected.emplace_back(kHalf + static_cast<float>(placed.real()), kHalf + static_cast<float>(placed.imag()));
		}
		for (const Path path : kPaths) {
			render([&] { drawMesh(path, marks, sheet, cedar::Color::white()); });
			expectMarks(expected, name(sheet, path), 0.45F);
		}
	}

	TEST_F(WorldCameraDrawTest, AMaskCoversExactlyThePixelsOfTheMeshItMasks) {
		cedar::TessellatedMesh star; // slanted edges all round, so one drawn a hair off shows
		addDisc(star, {90.0F, -52.0F}, 21.0F);
		addDisc(star, {125.0F, -20.0F}, 13.0F);
		for (const WorldCamera& camera : cameras()) {
			render([&] { drawMesh(Path::Instanced, star, camera, cedar::Color::red()); });
			const std::vector<uint8_t> mesh = pixels;
			const int				   covered = litCount();
			ASSERT_GT(covered, 1000);
			for (const Path path : {Path::Baked, Path::MaskLayer, Path::MaskElement}) {
				render([&] {
					drawMesh(Path::Instanced, star, camera, cedar::Color::red());
					drawMesh(path, star, camera, cedar::Color::blue());
				});
				// Blue wherever the mesh was red, and nowhere else: no red rim and no blue one.
				int stray = 0;
				for (size_t index = 0; index < pixels.size(); index += 4) {
					const bool inside = mesh[index] > 0;
					stray += pixels[index] > 2 || pixels[index + 2] != (inside ? 255 : 0) ? 1 : 0;
				}
				EXPECT_EQ(stray, 0) << name(camera, path);
			}
		}
	}

	TEST_F(WorldCameraDrawTest, ALineAndAFadedEdgeKeepTheirWidthOnScreenAtEveryTurn) {
		// A bar 60 units long and 3 wide, 6 pixels, along the world's x; and a bar whose alpha falls
		// from 1 to 0 across 6 units, 12 pixels.
		const cedar::TessellatedMesh line = rectangleMesh(60.0F, 3.0F);
		cedar::TessellatedMesh		 faded = rectangleMesh(60.0F, 6.0F);
		const cedar::Color			 clear(1.0F, 1.0F, 1.0F, 0.0F);
		faded.colors = {cedar::Color::white(), cedar::Color::white(), clear, clear};
		const InstancedMeshHandle lineMesh = Primitives::uploadInstancedMesh(line, 1);
		const InstancedMeshHandle fadedMesh = Primitives::uploadInstancedMesh(faded, 1);
		for (const float turn : {0.0F, 0.3F, 0.785F, 1.5F, 2.9F, -1.1F}) {
			const WorldCamera  view = camera(turn);
			const InstanceData instance(view.position, 0.0F, 1.0F, cedar::Color::white());
			// Along the bar and across it, in pixels from its middle: the world's axes, turned.
			const auto along = [&](int x, int y) {
				const cedar::Vec2 from(static_cast<float>(x) + 0.5F - kHalf, static_cast<float>(y) + 0.5F - kHalf);
				return cedar::Vec2(
					(from.x * std::cos(turn)) + (from.y * std::sin(turn)), (from.y * std::cos(turn)) - (from.x * std::sin(turn))
				);
			};
			const auto eachPixel = [&](float halfWidth, auto check) {
				for (int y = 0; y < kSize; ++y) {
					for (int x = 0; x < kSize; ++x) {
						const cedar::Vec2 from = along(x, y);
						const float		  outside = std::max(std::abs(from.x) - 60.0F, std::abs(from.y) - halfWidth);
						if (std::abs(outside) > 0.02F) { // off the edge, where the centre could go either way
							check(x, y, from, outside < 0.0F);
						}
					}
				}
			};
			render([&] { Primitives::drawInstanced(lineMesh, &instance, 1, view); });
			int wrong = 0;
			eachPixel(3.0F, [&](int x, int y, cedar::Vec2 /*from*/, bool inside) { wrong += lit(x, y) != inside ? 1 : 0; });
			EXPECT_EQ(wrong, 0) << "turn " << turn;

			render([&] { Primitives::drawInstanced(fadedMesh, &instance, 1, view); });
			float worst = 0.0F;
			eachPixel(6.0F, [&](int x, int y, cedar::Vec2 from, bool inside) {
				const float expected = inside ? 255.0F * (0.5F - (from.y / 12.0F)) : 0.0F;
				worst = std::max(worst, std::abs(static_cast<float>(pixel(x, y)[0]) - expected));
			});
			EXPECT_LE(worst, 1.5F) << "turn " << turn;
		}
	}

	TEST_F(WorldCameraDrawTest, AnInstanceTurnedBackStandsUprightOnTheScreen) {
		// A post 4 units wide and 20 tall standing on its instance's position, drawn with the rotation
		// docs/world-camera.md gives: back by the turn, and by what the bend turns the ground there.
		cedar::TessellatedMesh post;
		post.vertices = {{-2.0F, -20.0F}, {2.0F, -20.0F}, {2.0F, 0.0F}, {-2.0F, 0.0F}};
		post.indices = {0, 1, 2, 0, 2, 3};
		const InstancedMeshHandle mesh = Primitives::uploadInstancedMesh(post, 1);
		const cedar::Vec2		  offset(22.0F, 14.0F);
		for (const WorldCamera& camera : cameras()) {
			const std::complex<float> ground =
				1.0F + (2.0F * std::complex(camera.bend.x, camera.bend.y) * std::complex(offset.x, offset.y));
			const InstanceData instance(
				camera.position + offset, -camera.turn - std::arg(ground), 1.0F / std::abs(ground), cedar::Color::white()
			);
			render([&] { Primitives::drawInstanced(mesh, &instance, 1, camera); });
			const cedar::Vec2 base = onScreen(camera, camera.position + offset);
			// The bend's own curve over the post's 20 units is up to 0.8 of a unit, 1.6 pixels.
			const float slack = camera.bend == cedar::Vec2(0.0F, 0.0F) ? 0.05F : 2.0F;
			int			wrong = 0;
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					const cedar::Vec2 from = cedar::Vec2(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F) - base;
					const float		  outside = std::max({std::abs(from.x) - 4.0F, -40.0F - from.y, from.y});
					wrong += std::abs(outside) > slack && lit(x, y) != (outside < 0.0F) ? 1 : 0;
				}
			}
			EXPECT_EQ(wrong, 0) << name(camera, Path::Instanced);
		}
	}

	TEST_F(WorldCameraDrawTest, ABakedMeshOfManyThingsStandsEachUprightOnItsOwnBase) {
		// Three posts 4 units wide and 20 tall in one mesh, 8 by 40 pixels on the screen whatever
		// the camera, each standing on where the camera puts its base.
		constexpr std::array<cedar::Vec2, 3> kBases = {{{22.0F, 14.0F}, {-25.0F, 20.0F}, {-4.0F, -24.0F}}};
		constexpr std::array<cedar::Vec2, 4> kPost = {{{-2.0F, -20.0F}, {2.0F, -20.0F}, {2.0F, 0.0F}, {-2.0F, 0.0F}}};
		cedar::TessellatedMesh				 posts;
		std::vector<cedar::Vec2>			 fromBase;
		for (const cedar::Vec2& base : kBases) {
			const auto first = static_cast<uint16_t>(posts.vertices.size());
			for (const cedar::Vec2& corner : kPost) {
				posts.vertices.push_back(camera(0.0F).position + base + corner);
				fromBase.push_back(corner);
			}
			for (const uint16_t index : {0, 1, 2, 0, 2, 3}) {
				posts.indices.push_back(static_cast<uint16_t>(first + index));
			}
		}
		for (const WorldCamera& camera : cameras()) {
			render([&] { drawBaked(posts, camera, cedar::Color::white(), BakedVertices::Upright, fromBase); });
			int wrong = 0;
			for (int y = 0; y < kSize; ++y) {
				for (int x = 0; x < kSize; ++x) {
					float outside = static_cast<float>(kSize); // of the nearest post
					for (const cedar::Vec2& base : kBases) {
						const cedar::Vec2 from = cedar::Vec2(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F) -
												 onScreen(camera, camera.position + base);
						outside = std::min(outside, std::max({std::abs(from.x) - 4.0F, -40.0F - from.y, from.y}));
					}
					wrong += std::abs(outside) > 0.02F && lit(x, y) != (outside < 0.0F) ? 1 : 0;
				}
			}
			EXPECT_EQ(wrong, 0) << name(camera, Path::Baked);
		}
	}

	TEST_F(WorldCameraDrawTest, BasesChangeNoPixelWithoutATurnOrABendNorWhereOffsetsAreZeroNorInAFlatPass) {
		// Triangles at places and offsets that neither floats nor halves hold exactly, each vertex on
		// a base of its own, so one placed a hair off would move an edge across some pixel's centre;
		// thin enough to see through, so an edge shows where others cover it.
		const cedar::Color		 thin(1.0F, 1.0F, 1.0F, 0.1F);
		const cedar::Vec2		 place(411.3F, -377.7F);
		cedar::TessellatedMesh	 mesh;
		std::vector<cedar::Vec2> fromBase;
		for (uint16_t index = 0; index < 240; ++index) {
			const auto value = static_cast<float>(index);
			mesh.vertices.push_back(place + cedar::Vec2(std::sin(value * 12.9898F), std::sin(value * 78.233F)) * 58.37F);
			mesh.indices.push_back(index);
			fromBase.push_back(cedar::Vec2(std::sin(value * 4.1414F), std::sin(value * 39.425F)) * 3.71F);
		}
		std::vector<WorldCamera> plain;
		for (int step = 0; step < 20; ++step) {
			const float part = static_cast<float>(step) / 7.0F;
			plain.push_back({.position = place + cedar::Vec2(part, -part), .zoom = 0.31F + (part * 0.1F), .pixelsPerMeter = 4.7F});
		}
		for (const WorldCamera& camera : plain) {
			render([&] { drawBaked(mesh, camera, thin); });
			const std::vector<uint8_t> flat = pixels;
			ASSERT_GT(litCount(), 1000);
			render([&] { drawBaked(mesh, camera, thin, BakedVertices::Upright, fromBase); });
			EXPECT_TRUE(pixels == flat) << "zoom " << camera.zoom;
		}
		const std::vector<cedar::Vec2> onBase(mesh.vertices.size(), cedar::Vec2(0.0F, 0.0F));
		for (WorldCamera camera : cameras()) {
			camera.position = place;
			render([&] { drawBaked(mesh, camera, thin); });
			const std::vector<uint8_t> flat = pixels;
			render([&] { drawBaked(mesh, camera, thin, BakedVertices::Upright, onBase); });
			EXPECT_TRUE(pixels == flat) << "zero offsets, " << name(camera, Path::Baked);
			render([&] { drawBaked(mesh, camera, thin, BakedVertices::Flat, fromBase); });
			EXPECT_TRUE(pixels == flat) << "a flat pass over an array with it, " << name(camera, Path::Baked);
		}
	}

	TEST_F(WorldCameraDrawTest, WithNeitherTermAPointIsItsOffsetScaledToTheBit) {
		// Vertices, camera and scale that floats hold exactly, so the same triangles put on the
		// screen by hand and drawn in the batch cover the same pixels, edges and all.
		const WorldCamera	   plain{.position = {100.0F, -40.0F}, .zoom = 0.5F, .pixelsPerMeter = 4.0F};
		cedar::TessellatedMesh mesh;
		for (uint16_t index = 0; index < 60; ++index) {
			const float x = static_cast<float>((index * 37) % 113) - 56.0F;
			const float y = static_cast<float>((index * index * 13) % 109) - 54.0F;
			mesh.vertices.push_back(plain.position + cedar::Vec2(x, y));
			mesh.indices.push_back(index);
		}
		std::vector<cedar::Vec2> screen;
		screen.reserve(mesh.vertices.size());
		for (const cedar::Vec2& point : mesh.vertices) {
			screen.push_back(((point - plain.position) * kScale) + cedar::Vec2(kHalf, kHalf));
		}
		render([&] {
			Primitives::drawTriangles(
				{.vertices = screen.data(),
				 .indices = mesh.indices.data(),
				 .vertexCount = screen.size(),
				 .indexCount = mesh.indices.size(),
				 .color = cedar::Color::white()}
			);
		});
		const std::vector<uint8_t> byHand = pixels;
		ASSERT_GT(litCount(), 1000);
		for (const Path path : kPaths) {
			render([&] { drawMesh(path, mesh, plain, cedar::Color::white()); });
			EXPECT_TRUE(pixels == byHand) << name(plain, path);
		}
	}

	TEST_F(WorldCameraDrawTest, WhatIsNotDrawnThroughTheCameraIsUntouchedByIt) {
		const auto shapes = [] {
			Primitives::drawRect(
				{.bounds = {20.0F, 30.0F, 90.0F, 50.0F},
				 .style = {
					 .fill = cedar::Color::blue(),
					 .border = cedar::BorderStyle{.color = cedar::Color::white(), .width = 2.0F, .cornerRadius = 9.0F}
				 }}
			);
			Primitives::drawLine(
				{.start = {30.0F, 200.0F}, .end = {220.0F, 110.0F}, .style = {.color = cedar::Color::red(), .width = 3.0F}}
			);
			Primitives::drawCircle({.center = {180.0F, 60.0F}, .radius = 25.0F, .style = {.fill = cedar::Color::green()}});
		};
		render(shapes);
		const std::vector<uint8_t> alone = pixels;
		ASSERT_GT(litCount(), 1000);

		cedar::TessellatedMesh farAway;
		addDisc(farAway, {5000.0F, 0.0F}, kMarkRadius);
		const WorldCamera turned = camera(0.6F, {0.0012F, -0.0016F});
		for (const Path path : kPaths) {
			render([&] {
				drawMesh(path, farAway, turned, cedar::Color::white());
				shapes();
			});
			EXPECT_TRUE(pixels == alone) << name(turned, path);
		}
	}

	// tests/hooks/offset.vert.glsl's block.
	struct WorldCameraHookOffsets {
		cedar::Vec2 local{0.0F, 0.0F};
		cedar::Vec2 world{0.0F, 0.0F};
	};
	static_assert(sizeof(WorldCameraHookOffsets) == offset_hook_shader::kOffset.size);

	class WorldCameraHookTest : public WorldCameraDrawTest {
	  protected:
		WorldCameraHookTest()
			: WorldCameraDrawTest(offset_hook_shader::source) {}
	};

	TEST_F(WorldCameraHookTest, HooksMoveAVertexInTheWorldBeforeTheBendAndTheTurn) {
		cedar::TessellatedMesh disc;
		addDisc(disc, {0.0F, 0.0F}, kMarkRadius);
		const InstancedMeshHandle mesh = Primitives::uploadInstancedMesh(disc, 1);
		const auto				  draw = [&](const WorldCamera& camera, cedar::Vec2 place, const WorldCameraHookOffsets& offsets) {
			   const InstanceData instance(place, kPi * 0.5F, 1.0F, cedar::Color::white());
			   render([&] {
				   Primitives::setHookUniforms(offset_hook_shader::kOffset, std::as_bytes(std::span(&offsets, 1)));
				   Primitives::drawInstanced(mesh, &instance, 1, camera);
			   });
		};
		for (const WorldCamera& camera : cameras()) {
			const std::string what = name(camera, Path::Instanced);
			const cedar::Vec2 place = camera.position + cedar::Vec2(10.0F, -15.0F);
			draw(camera, place, {.world = {20.0F, 5.0F}});
			expectMarks(std::array{onScreen(camera, place + cedar::Vec2(20.0F, 5.0F))}, what);
			// In mesh space the instance's quarter turn applies too: +x is the world's +y.
			draw(camera, place, {.local = {20.0F, 0.0F}});
			expectMarks(std::array{onScreen(camera, place + cedar::Vec2(0.0F, 20.0F))}, what);
		}
		// Up the screen, in the world's axes, is (-sin, -cos) of the turn (docs/shader-hooks.md).
		for (const float turn : {0.0F, 0.6F, -2.4F}) {
			const WorldCamera view = camera(turn);
			draw(view, view.position, {.world = {-std::sin(turn) * 20.0F, -std::cos(turn) * 20.0F}});
			expectMarks(std::array{cedar::Vec2(kHalf, kHalf - 40.0F)}, name(view, Path::Instanced));
		}
	}

} // namespace cedar
