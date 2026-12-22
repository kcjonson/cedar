// The GL backend on a hidden GL 3.3 core context, skipped where none can be made;
// the fixture hands it to Primitives, as an app does. The headless case makes no GL
// call (a GL call with no context is undefined on macOS): with no backend in
// Primitives, name() answers without one.

#include "cedar/backend/gl/GLBackend.h"
#include "BaseShader.h"
#include "cedar/primitives/Primitives.h"
#include "generated/OffsetHookShader.h"

#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <glm/gtc/packing.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cedar::backend::gl {

	TEST(GLBackendNameTest, WithNoBackendEveryHandleNamesNothing) {
		EXPECT_EQ(name(TextureHandle{}), 0U);
		EXPECT_EQ(name(TextureHandle::make(999, 0)), 0U);
	}

	class GLBackendTest : public ::testing::Test {
	  protected:
		void SetUp() override {
			if (glfwInit() != GLFW_TRUE) {
				GTEST_SKIP() << "GLFW initialization failed (no display available)";
			}
			glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
			glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
			glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
			window = glfwCreateWindow(32, 32, "textures-test", nullptr, nullptr);
			if (window == nullptr) {
				glfwTerminate();
				GTEST_SKIP() << "Could not create GLFW window (no OpenGL context available)";
			}
			glfwMakeContextCurrent(window);
			std::unique_ptr<GLBackend> created = GLBackend::create();
			if (created == nullptr) {
				glfwDestroyWindow(window);
				window = nullptr;
				glfwTerminate();
				GTEST_SKIP() << "GLEW initialization failed";
			}
			gpu = created.get();
			Primitives::init(std::move(created), base_shader::source());
		}

		void TearDown() override {
			if (window != nullptr) {
				Primitives::shutdown();
				glfwDestroyWindow(window);
				glfwTerminate();
			}
		}

		TextureHandle createTexture(const TextureDesc& desc) { return gpu->createTexture(desc); }
		void		  updateTexture(TextureHandle handle, int x, int y, int width, int height, const void* pixels) {
			 gpu->updateTexture(handle, x, y, width, height, pixels);
		}
		void destroyTexture(TextureHandle handle) { gpu->destroyTexture(handle); }

		// The texture's level 0 as the GL side stores it, tightly packed.
		static std::vector<uint8_t> readBack(TextureHandle handle, int width, int height, int channels) {
			std::vector<uint8_t> pixels(static_cast<size_t>(width * height * channels));
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			glBindTexture(GL_TEXTURE_2D, name(handle));
			glGetTexImage(GL_TEXTURE_2D, 0, channels == 3 ? GL_RGB : GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
			glBindTexture(GL_TEXTURE_2D, 0);
			glPixelStorei(GL_PACK_ALIGNMENT, 4);
			return pixels;
		}

		static GLint texParameter(TextureHandle handle, GLenum parameter) {
			GLint value = 0;
			glBindTexture(GL_TEXTURE_2D, name(handle));
			glGetTexParameteriv(GL_TEXTURE_2D, parameter, &value);
			glBindTexture(GL_TEXTURE_2D, 0);
			return value;
		}

		static GLint internalFormat(TextureHandle handle) {
			GLint value = 0;
			glBindTexture(GL_TEXTURE_2D, name(handle));
			glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &value);
			glBindTexture(GL_TEXTURE_2D, 0);
			return value;
		}

		// The buffer's storage as GL holds it, in bytes.
		[[nodiscard]] GLint bufferSize(BufferHandle handle) const {
			GLint value = 0;
			glBindBuffer(GL_COPY_READ_BUFFER, gpu->bufferName(handle));
			glGetBufferParameteriv(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &value);
			glBindBuffer(GL_COPY_READ_BUFFER, 0);
			return value;
		}

		GLFWwindow* window = nullptr;
		GLBackend*	gpu = nullptr; // owned by Primitives
	};

	TEST_F(GLBackendTest, CreatedTextureNamesAGLTexture) {
		const TextureHandle handle = createTexture({.width = 4, .height = 4});
		ASSERT_TRUE(handle.isValid());
		EXPECT_NE(name(handle), 0U);
		EXPECT_TRUE(glIsTexture(name(handle)));
		EXPECT_EQ(internalFormat(handle), GL_RGBA8);
		EXPECT_EQ(texParameter(handle, GL_TEXTURE_MIN_FILTER), GL_LINEAR);
		EXPECT_EQ(texParameter(handle, GL_TEXTURE_MAG_FILTER), GL_LINEAR);
		EXPECT_EQ(texParameter(handle, GL_TEXTURE_WRAP_S), GL_CLAMP_TO_EDGE);
		EXPECT_EQ(texParameter(handle, GL_TEXTURE_WRAP_T), GL_CLAMP_TO_EDGE);
		GLint bound = -1;
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		EXPECT_EQ(bound, 0); // left unbound, as every creator unbound by hand before
		destroyTexture(handle);
	}

	TEST_F(GLBackendTest, DestroyedHandleIsStale) {
		const TextureHandle handle = createTexture({.width = 2, .height = 2});
		const GLuint		glName = name(handle);
		destroyTexture(handle);
		EXPECT_EQ(name(handle), 0U);
		EXPECT_FALSE(glIsTexture(glName));
		destroyTexture(handle); // twice is harmless
	}

	TEST_F(GLBackendTest, ReusedSlotGetsNewGeneration) {
		const TextureHandle stale = createTexture({.width = 2, .height = 2});
		destroyTexture(stale);
		const TextureHandle fresh = createTexture({.width = 2, .height = 2});
		EXPECT_EQ(fresh.index(), stale.index());
		EXPECT_NE(fresh.generation(), stale.generation());
		EXPECT_EQ(name(stale), 0U);
		EXPECT_NE(name(fresh), 0U);
		destroyTexture(fresh);
	}

	TEST_F(GLBackendTest, DistinctHandlesPerTexture) {
		const TextureHandle a = createTexture({.width = 2, .height = 2});
		const TextureHandle b = createTexture({.width = 2, .height = 2});
		EXPECT_NE(a, b);
		EXPECT_NE(name(a), name(b));
		destroyTexture(a);
		EXPECT_EQ(name(a), 0U);
		EXPECT_NE(name(b), 0U);
		destroyTexture(b);
	}

	TEST_F(GLBackendTest, PixelsUploadAndUpdate) {
		const std::array<uint8_t, 16> initial{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
		const TextureHandle			  handle = createTexture({.width = 2, .height = 2, .pixels = initial.data()});
		ASSERT_TRUE(handle.isValid());
		EXPECT_EQ(readBack(handle, 2, 2, 4), std::vector<uint8_t>(initial.begin(), initial.end()));

		const std::array<uint8_t, 4> patch{200, 201, 202, 203};
		updateTexture(handle, 1, 1, 1, 1, patch.data());
		std::vector<uint8_t> expected(initial.begin(), initial.end());
		std::copy(patch.begin(), patch.end(), expected.begin() + 12);
		EXPECT_EQ(readBack(handle, 2, 2, 4), expected);
		destroyTexture(handle);
	}

	TEST_F(GLBackendTest, Rgb8RowsNeedNoPadding) {
		// 3 x 2 RGB: nine-byte rows, which the default four-byte unpack alignment would misread.
		const std::array<uint8_t, 18> pixels{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
		const TextureHandle handle = createTexture({.width = 3, .height = 2, .format = TextureFormat::Rgb8, .pixels = pixels.data()});
		ASSERT_TRUE(handle.isValid());
		EXPECT_EQ(internalFormat(handle), GL_RGB8);
		EXPECT_EQ(readBack(handle, 3, 2, 3), std::vector<uint8_t>(pixels.begin(), pixels.end()));
		destroyTexture(handle);
	}

	TEST_F(GLBackendTest, UploadsUseUnitZeroAndPutBackTheHostsAlignment) {
		// What a game's pass might leave: another unit active with its texture, and its own alignment.
		GLuint foreign = 0;
		glGenTextures(1, &foreign);
		glActiveTexture(GL_TEXTURE3);
		glBindTexture(GL_TEXTURE_2D, foreign);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 8);

		const std::array<uint8_t, 18> pixels{};
		const TextureHandle handle = createTexture({.width = 3, .height = 2, .format = TextureFormat::Rgb8, .pixels = pixels.data()});
		ASSERT_TRUE(handle.isValid());
		updateTexture(handle, 0, 0, 3, 2, pixels.data());

		GLint alignment = 0;
		glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
		EXPECT_EQ(alignment, 8);
		GLint active = 0;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
		EXPECT_EQ(active, GL_TEXTURE0);
		glActiveTexture(GL_TEXTURE3);
		GLint bound = 0;
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		EXPECT_EQ(static_cast<GLuint>(bound), foreign); // unit 3 untouched

		glBindTexture(GL_TEXTURE_2D, 0);
		glActiveTexture(GL_TEXTURE0);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glDeleteTextures(1, &foreign);
		destroyTexture(handle);
	}

	TEST_F(GLBackendTest, NameResolvesThroughTheBackendPrimitivesHolds) {
		const Texture		texture = Primitives::createTexture({.width = 2, .height = 2});
		const TextureHandle handle = texture.handle();
		ASSERT_NE(name(handle), 0U);
		{
			// A second backend made and dropped (a test's, say) leaves name() answering from Primitives' one.
			const std::unique_ptr<GLBackend> spare = GLBackend::create();
			ASSERT_NE(spare, nullptr);
		}
		EXPECT_EQ(name(handle), gpu->textureName(handle));
		EXPECT_NE(name(handle), 0U);
	}

	TEST_F(GLBackendTest, FormatsAndFiltering) {
		const TextureHandle nearest = createTexture({.width = 2, .height = 2, .linear = false});
		EXPECT_EQ(texParameter(nearest, GL_TEXTURE_MIN_FILTER), GL_NEAREST);
		EXPECT_EQ(texParameter(nearest, GL_TEXTURE_MAG_FILTER), GL_NEAREST);
		destroyTexture(nearest);

		const TextureHandle half = createTexture({.width = 2, .height = 2, .format = TextureFormat::Rgba16F});
		EXPECT_EQ(internalFormat(half), GL_RGBA16F);
		destroyTexture(half);

		const TextureHandle single = createTexture({.width = 2, .height = 2, .format = TextureFormat::Rgba32F});
		EXPECT_EQ(internalFormat(single), GL_RGBA32F);
		destroyTexture(single);
	}

	TEST_F(GLBackendTest, UpdateAndDestroyOfInvalidHandleAreHarmless) {
		const std::array<uint8_t, 4> pixel{};
		updateTexture(TextureHandle{}, 0, 0, 1, 1, pixel.data());
		destroyTexture(TextureHandle{});
		destroyTexture(TextureHandle::make(999, 0));
		EXPECT_EQ(name(TextureHandle::make(999, 0)), 0U);
	}

	TEST_F(GLBackendTest, EmptySizeIsRefused) {
		EXPECT_FALSE(createTexture({.width = 0, .height = 4}).isValid());
		EXPECT_FALSE(createTexture({.width = 4, .height = -1}).isValid());
	}

	TEST_F(GLBackendTest, UpdateOutsideTheTextureIsRefused) {
		const std::array<uint8_t, 16> initial{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
		const TextureHandle			  handle = createTexture({.width = 2, .height = 2, .pixels = initial.data()});
		ASSERT_TRUE(handle.isValid());

		const std::array<uint8_t, 16> zeros{};
		updateTexture(handle, 1, 1, 2, 2, zeros.data()); // overhangs right and bottom
		updateTexture(handle, -1, 0, 1, 1, zeros.data());
		updateTexture(handle, 0, 0, 0, 1, zeros.data());
		updateTexture(handle, 0, 0, 3, 1, zeros.data());
		EXPECT_EQ(readBack(handle, 2, 2, 4), std::vector<uint8_t>(initial.begin(), initial.end()));
		destroyTexture(handle);
	}

	// One large flush must not leave every later flush allocating its size.
	TEST_F(GLBackendTest, AStreamWriteSizesTheBufferToItselfRoundedToAPowerOfTwo) {
		const BufferHandle		   stream = gpu->createBuffer(BufferUsage::Stream, 0, nullptr);
		const std::vector<uint8_t> bytes(size_t{1} << 20, 7);
		gpu->updateBuffer(stream, 0, bytes.size(), bytes.data());
		EXPECT_EQ(bufferSize(stream), GLint{1} << 20);
		gpu->updateBuffer(stream, 0, 100, bytes.data());
		EXPECT_EQ(bufferSize(stream), 128);
		gpu->updateBuffer(stream, 0, 1000, bytes.data());
		EXPECT_EQ(bufferSize(stream), 1024);
		gpu->destroyBuffer(stream);
	}

	TEST_F(GLBackendTest, TheUniformBlockMatchesDrawUniforms) {
		const PipelineHandle pipeline = gpu->createPipeline(base_shader::source());
		ASSERT_TRUE(pipeline.isValid());
		const GLuint program = gpu->programName(pipeline);
		const GLuint block = glGetUniformBlockIndex(program, kDrawUniformsBlock);
		ASSERT_NE(block, GL_INVALID_INDEX);

		GLint size = 0;
		glGetActiveUniformBlockiv(program, block, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
		EXPECT_GE(size, static_cast<GLint>(offsetof(DrawUniforms, straightOutput) + sizeof(int32_t)));
		EXPECT_LE(size, static_cast<GLint>(sizeof(DrawUniforms)));
		GLint binding = -1;
		glGetActiveUniformBlockiv(program, block, GL_UNIFORM_BLOCK_BINDING, &binding);
		EXPECT_EQ(binding, static_cast<GLint>(GLBackend::kUniformBinding));
		GLint members = 0;
		glGetActiveUniformBlockiv(program, block, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &members);
		EXPECT_EQ(members, 14);

		// Every member where std140 puts it, which is where the C++ struct has it.
		const std::pair<const char*, size_t> offsets[] = {
			{"u_projection", offsetof(DrawUniforms, projection)},
			{"u_transform", offsetof(DrawUniforms, transform)},
			{"u_cameraPosition", offsetof(DrawUniforms, cameraPosition)},
			{"u_viewportSize", offsetof(DrawUniforms, viewportSize)},
			{"u_cameraZoom", offsetof(DrawUniforms, cameraZoom)},
			{"u_pixelsPerMeter", offsetof(DrawUniforms, pixelsPerMeter)},
			{"u_bakedAlpha", offsetof(DrawUniforms, bakedAlpha)},
			{"u_viewportHeight", offsetof(DrawUniforms, viewportHeight)},
			{"u_pixelRatio", offsetof(DrawUniforms, pixelRatio)},
			{"u_instanced", offsetof(DrawUniforms, instanced)},
			{"u_coverageDepth", offsetof(DrawUniforms, coverageDepth)},
			{"u_cameraTurn", offsetof(DrawUniforms, cameraTurn)},
			{"u_cameraBend", offsetof(DrawUniforms, cameraBend)},
			{"u_straightOutput", offsetof(DrawUniforms, straightOutput)},
		};
		for (const auto& [member, offset] : offsets) {
			GLuint index = GL_INVALID_INDEX;
			glGetUniformIndices(program, 1, &member, &index);
			ASSERT_NE(index, GL_INVALID_INDEX) << member;
			GLint inBlock = -2;
			glGetActiveUniformsiv(program, 1, &index, GL_UNIFORM_BLOCK_INDEX, &inBlock);
			EXPECT_EQ(inBlock, static_cast<GLint>(block)) << member;
			GLint actual = -1;
			glGetActiveUniformsiv(program, 1, &index, GL_UNIFORM_OFFSET, &actual);
			EXPECT_EQ(actual, static_cast<GLint>(offset)) << member;
		}
		// The textures stay plain samplers, slot i on unit i.
		for (size_t slot = 0; slot < kTextureSlots; ++slot) {
			const std::string name = "u_textures[" + std::to_string(slot) + "]";
			GLint			  unit = -1;
			glGetUniformiv(program, glGetUniformLocation(program, name.c_str()), &unit);
			EXPECT_EQ(unit, static_cast<GLint>(slot)) << name;
		}
		gpu->destroyPipeline(pipeline);
	}

	TEST_F(GLBackendTest, FixedStateIsSetAgainAtBeginFrameAndInvalidateState) {
		const auto enableAll = [] {
			glEnable(GL_DEPTH_TEST);
			glEnable(GL_CULL_FACE);
			glEnable(GL_SCISSOR_TEST);
		};
		const auto expectAllOff = [] {
			EXPECT_FALSE(glIsEnabled(GL_DEPTH_TEST));
			EXPECT_FALSE(glIsEnabled(GL_CULL_FACE));
			EXPECT_FALSE(glIsEnabled(GL_SCISSOR_TEST));
		};
		expectAllOff(); // from create()
		enableAll();
		gpu->invalidateState();
		expectAllOff();
		enableAll();
		gpu->beginFrame();
		expectAllOff();
	}

	TEST_F(GLBackendTest, InvalidateStateRebindsTheUniforms) {
		gpu->setUniforms({});
		GLint ring = 0;
		glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, GLBackend::kUniformBinding, &ring);
		ASSERT_NE(ring, 0);

		// A game's uniform buffer on point 0, then the call that says so.
		GLuint foreign = 0;
		glGenBuffers(1, &foreign);
		glBindBuffer(GL_UNIFORM_BUFFER, foreign);
		glBufferData(GL_UNIFORM_BUFFER, 256, nullptr, GL_STATIC_DRAW);
		glBindBufferBase(GL_UNIFORM_BUFFER, GLBackend::kUniformBinding, foreign);
		gpu->invalidateState();

		GLint bound = 0;
		glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, GLBackend::kUniformBinding, &bound);
		EXPECT_EQ(bound, ring);
		glDeleteBuffers(1, &foreign);
	}

	// What binding point `binding` holds: its buffer and the range's start and size.
	struct UniformRange {
		GLint	buffer = 0;
		GLint64 start = -1;
		GLint64 size = 0;
	};

	UniformRange uniformRange(GLuint binding) {
		UniformRange range;
		glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, binding, &range.buffer);
		glGetInteger64i_v(GL_UNIFORM_BUFFER_START, binding, &range.start);
		glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, binding, &range.size);
		return range;
	}

	std::array<float, 4> uniformContents(const UniformRange& range) {
		std::array<float, 4> contents = {9.0F, 9.0F, 9.0F, 9.0F};
		glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(range.buffer));
		glGetBufferSubData(GL_UNIFORM_BUFFER, static_cast<GLintptr>(range.start), sizeof(contents), contents.data());
		return contents;
	}

	TEST_F(GLBackendTest, AHookBlockIsOnItsBindingPointAndStartsZeroed) {
		const PipelineHandle pipeline = gpu->createPipeline(offset_hook_shader::source());
		ASSERT_TRUE(pipeline.isValid());
		const GLuint program = gpu->programName(pipeline);
		const GLuint block = glGetUniformBlockIndex(program, offset_hook_shader::kOffset.block);
		ASSERT_NE(block, GL_INVALID_INDEX);
		GLint binding = -1;
		glGetActiveUniformBlockiv(program, block, GL_UNIFORM_BLOCK_BINDING, &binding);
		EXPECT_EQ(binding, 1);

		const UniformRange zeroed = uniformRange(1);
		ASSERT_NE(zeroed.buffer, 0);
		EXPECT_EQ(zeroed.size, 16);
		EXPECT_EQ(uniformContents(zeroed), (std::array<float, 4>{}));

		const std::array<float, 4> values = {1.0F, 2.0F, 3.0F, 4.0F};
		gpu->setHookUniforms(1, std::as_bytes(std::span(values)));
		const UniformRange written = uniformRange(1);
		EXPECT_NE(written.start, zeroed.start); // the next slot, so a draw in flight keeps the zeros
		EXPECT_EQ(uniformContents(written), values);
		EXPECT_EQ(uniformContents(zeroed), (std::array<float, 4>{}));
		gpu->destroyPipeline(pipeline);
	}

	TEST_F(GLBackendTest, AHookBlockOfAnotherSizeOrLayoutFailsThePipeline) {
		HookUniformBlock wrong = offset_hook_shader::kOffset;
		ShaderSource	 source = offset_hook_shader::source();
		source.hookBlocks = {&wrong, 1};
		wrong.size = 32;
		EXPECT_FALSE(gpu->createPipeline(source).isValid());
		wrong = offset_hook_shader::kOffset;
		wrong.binding = GLBackend::kUniformBinding;
		EXPECT_FALSE(gpu->createPipeline(source).isValid());

		// A member where the program doesn't have it.
		std::array<HookUniformMember, 2> moved = {offset_hook_shader::kOffsetLocal, offset_hook_shader::kOffsetWorld};
		moved[1].offset = 4;
		wrong = offset_hook_shader::kOffset;
		wrong.members = moved;
		EXPECT_FALSE(gpu->createPipeline(source).isValid());
		EXPECT_EQ(uniformRange(1).buffer, 0); // no ring made for a pipeline that failed
	}

	TEST_F(GLBackendTest, APipelineThatFailsOnALaterBlockMakesNoRingForAnEarlierOne) {
		HookUniformBlock second = offset_hook_shader::kOffset;
		second.binding = 2;
		second.size = 32;
		const std::array<HookUniformBlock, 2> blocks = {offset_hook_shader::kOffset, second};
		ShaderSource						  source = offset_hook_shader::source();
		source.hookBlocks = blocks;
		EXPECT_FALSE(gpu->createPipeline(source).isValid());
		EXPECT_EQ(uniformRange(1).buffer, 0);
		EXPECT_EQ(uniformRange(2).buffer, 0);
	}

	TEST_F(GLBackendTest, AnInactiveHookBlockIsSkippedAndItsWritesDropped) {
		// What a driver reports for a block whose reads it folded away: no such block.
		HookUniformBlock inactive = offset_hook_shader::kOffset;
		inactive.block = "NoSuchUniforms";
		inactive.binding = 3;
		ShaderSource source = offset_hook_shader::source();
		source.hookBlocks = {&inactive, 1};
		const PipelineHandle pipeline = gpu->createPipeline(source);
		ASSERT_TRUE(pipeline.isValid());
		EXPECT_EQ(uniformRange(3).buffer, 0);
		const std::array<float, 4> values = {1.0F, 2.0F, 3.0F, 4.0F};
		gpu->setHookUniforms(3, std::as_bytes(std::span(values)));
		EXPECT_EQ(uniformRange(3).buffer, 0);
		EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
		gpu->destroyPipeline(pipeline);
	}

	TEST_F(GLBackendTest, HookUniformsForAnUndeclaredPointOrOfAnotherSizeAreIgnored) {
		const PipelineHandle pipeline = gpu->createPipeline(offset_hook_shader::source());
		ASSERT_TRUE(pipeline.isValid());
		const UniformRange		   before = uniformRange(1);
		const std::array<float, 4> values = {1.0F, 2.0F, 3.0F, 4.0F};
		const auto				   bytes = std::as_bytes(std::span(values));
		gpu->setHookUniforms(1, bytes.first(8));
		gpu->setHookUniforms(5, bytes);
		EXPECT_EQ(uniformRange(1).start, before.start);
		EXPECT_EQ(uniformRange(5).buffer, 0);
		EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
		gpu->destroyPipeline(pipeline);
	}

	TEST_F(GLBackendTest, InvalidateStateRebindsTheHookBlocks) {
		const PipelineHandle pipeline = gpu->createPipeline(offset_hook_shader::source());
		ASSERT_TRUE(pipeline.isValid());
		const UniformRange ring = uniformRange(1);

		GLuint foreign = 0;
		glGenBuffers(1, &foreign);
		glBindBuffer(GL_UNIFORM_BUFFER, foreign);
		glBufferData(GL_UNIFORM_BUFFER, 256, nullptr, GL_STATIC_DRAW);
		glBindBufferBase(GL_UNIFORM_BUFFER, 1, foreign);
		gpu->invalidateState();

		EXPECT_EQ(uniformRange(1).buffer, ring.buffer);
		EXPECT_EQ(uniformRange(1).start, ring.start);
		glDeleteBuffers(1, &foreign);
		gpu->destroyPipeline(pipeline);
	}

	TEST_F(GLBackendTest, ForeignDrawsWithNoPipelineBindNoProgram) {
		const PipelineHandle pipeline = gpu->createPipeline(base_shader::source());
		ASSERT_TRUE(pipeline.isValid());
		glUseProgram(gpu->programName(pipeline)); // whatever a game's pass left bound
		gpu->beginForeignDraws({}, BlendState::Alpha);
		GLint program = -1;
		glGetIntegerv(GL_CURRENT_PROGRAM, &program);
		EXPECT_EQ(program, 0);
		gpu->endForeignDraws();
		gpu->destroyPipeline(pipeline);
	}

	TEST_F(GLBackendTest, ADrawBindsEverythingItUsesAndLeavesOnlyItsProgram) {
		const PipelineHandle pipeline = gpu->createPipeline(base_shader::source());
		ASSERT_TRUE(pipeline.isValid());
		// A stream buffer made empty grows to its first write.
		const BufferHandle	 instances = gpu->createBuffer(BufferUsage::Stream, 0, nullptr);
		const GeometryHandle geometry = gpu->createGeometry({.layout = VertexLayout::Batched, .vertices = instances});
		ASSERT_TRUE(geometry.isValid());

		// Two flat red triangles over a 4 x 4 target, each a quad repeating its last corner,
		// drawn as two calls, the second from instance 1.
		const uint32_t red = glm::packUnorm4x8(cedar::Vec4(1.0F, 0.0F, 0.0F, 1.0F));
		const auto	   triangle = [red](cedar::Vec2 a, cedar::Vec2 b, cedar::Vec2 c) {
			BatchInstance quad{}; // mode 0, flat
			quad.corners[0] = a;
			quad.corners[1] = b;
			quad.corners[2] = c;
			quad.corners[3] = c;
			std::fill(std::begin(quad.fills), std::end(quad.fills), red);
			return quad;
		};
		const std::array<BatchInstance, 2> triangles = {
			triangle({0.0F, 0.0F}, {4.0F, 0.0F}, {4.0F, 4.0F}), triangle({0.0F, 0.0F}, {4.0F, 4.0F}, {0.0F, 4.0F})
		};
		gpu->updateBuffer(instances, 0, sizeof(triangles), triangles.data());

		const TextureHandle		 atlas = createTexture({.width = 1, .height = 1});
		const TextureHandle		 colour = createTexture({.width = 4, .height = 4});
		const RenderTargetHandle target = gpu->createRenderTarget(colour, false);
		ASSERT_TRUE(target.isValid());
		gpu->setRenderTarget(target);
		gpu->clear({0.0F, 0.0F, 0.0F, 0.0F});
		gpu->setUniforms({.projection = glm::ortho(0.0F, 4.0F, 4.0F, 0.0F, -1.0F, 1.0F), .viewportHeight = 4.0F, .pixelRatio = 1.0F});

		// What a game's pass might leave: its own vertex array (holding an index
		// buffer of its own), program, active unit and textures.
		GLuint foreignArray = 0;
		GLuint foreignIndices = 0;
		glGenVertexArrays(1, &foreignArray);
		glGenBuffers(1, &foreignIndices);
		glBindVertexArray(foreignArray);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, foreignIndices);
		const TextureHandle foreignTexture = createTexture({.width = 1, .height = 1});
		glActiveTexture(GL_TEXTURE3);
		glBindTexture(GL_TEXTURE_2D, name(foreignTexture));
		glUseProgram(0);

		const std::array<DrawCall, 2> calls = {{
			{.pipeline = pipeline, .geometry = geometry, .textures = {atlas}, .firstInstance = 0, .instanceCount = 1},
			{.pipeline = pipeline, .geometry = geometry, .textures = {foreignTexture, atlas}, .firstInstance = 1, .instanceCount = 1},
		}};
		gpu->draw(calls);

		GLint boundArray = -1;
		glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &boundArray);
		EXPECT_EQ(boundArray, 0);
		GLint activeUnit = 0;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &activeUnit);
		EXPECT_EQ(activeUnit, GL_TEXTURE0);
		GLint boundTexture = -1;
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &boundTexture);
		EXPECT_EQ(boundTexture, 0);
		EXPECT_FALSE(glIsEnabled(GL_BLEND));
		GLint program = 0;
		glGetIntegerv(GL_CURRENT_PROGRAM, &program);
		EXPECT_EQ(static_cast<GLuint>(program), gpu->programName(pipeline));
		EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

		std::vector<uint8_t> pixels(4 * 4 * 4, 9);
		gpu->readPixels(target, pixels);
		for (size_t i = 0; i < pixels.size(); i += 4) {
			EXPECT_EQ(pixels[i], 255) << "pixel " << i / 4;
			EXPECT_EQ(pixels[i + 1], 0) << "pixel " << i / 4;
			EXPECT_EQ(pixels[i + 3], 255) << "pixel " << i / 4;
		}

		gpu->setRenderTarget({});
		glDeleteBuffers(1, &foreignIndices);
		glDeleteVertexArrays(1, &foreignArray);
		gpu->destroyRenderTarget(target);
		destroyTexture(foreignTexture);
		destroyTexture(colour);
		destroyTexture(atlas);
		gpu->destroyGeometry(geometry);
		gpu->destroyBuffer(instances);
		gpu->destroyPipeline(pipeline);
	}

	TEST_F(GLBackendTest, ATargetHasAlphaAndDepthWithAnAlphaColourAndAStencilBuffer) {
		const TextureHandle		 rgba = createTexture({.width = 2, .height = 2});
		const TextureHandle		 rgb = createTexture({.width = 2, .height = 2, .format = TextureFormat::Rgb8});
		const RenderTargetHandle withBoth = gpu->createRenderTarget(rgba, true);
		const RenderTargetHandle noDepth = gpu->createRenderTarget(rgba, false);
		const RenderTargetHandle noAlpha = gpu->createRenderTarget(rgb, true);
		gpu->setRenderTarget(withBoth);
		EXPECT_TRUE(gpu->hasAlphaAndDepth());
		gpu->setRenderTarget(noDepth);
		EXPECT_FALSE(gpu->hasAlphaAndDepth());
		gpu->setRenderTarget(noAlpha);
		EXPECT_FALSE(gpu->hasAlphaAndDepth());
		gpu->setRenderTarget({});
		gpu->destroyRenderTarget(noAlpha);
		gpu->destroyRenderTarget(noDepth);
		gpu->destroyRenderTarget(withBoth);
		destroyTexture(rgb);
		destroyTexture(rgba);
	}

	// The states a partial-coverage mask is evaluated in (docs/masks.md), one full-target quad a
	// call into a 4 x 4 target's alpha, then the fixed state back after the submission.
	TEST_F(GLBackendTest, TheCoverageStatesBlendWriteAndTestAsAMaskNeeds) {
		const PipelineHandle pipeline = gpu->createPipeline(base_shader::source());
		ASSERT_TRUE(pipeline.isValid());
		const auto quad = [](float red, float alpha) {
			BatchInstance instance{}; // flat
			instance.corners[0] = {0.0F, 0.0F};
			instance.corners[1] = {4.0F, 0.0F};
			instance.corners[2] = {4.0F, 4.0F};
			instance.corners[3] = {0.0F, 4.0F};
			std::fill(std::begin(instance.fills), std::end(instance.fills), glm::packUnorm4x8(cedar::Vec4(red, 0.0F, 0.0F, alpha)));
			return instance;
		};
		const std::array<BatchInstance, 6> quads = {
			quad(0.0F, 0.75F), quad(0.0F, 0.25F), quad(0.0F, 0.6F), quad(0.0F, 0.5F), quad(0.0F, 0.4F), quad(0.5F, 0.5F)
		};
		const BufferHandle	 instances = gpu->createBuffer(BufferUsage::Stream, 0, nullptr);
		const GeometryHandle geometry = gpu->createGeometry({.layout = VertexLayout::Batched, .vertices = instances});
		gpu->updateBuffer(instances, 0, sizeof(quads), quads.data());
		const TextureHandle		 colour = createTexture({.width = 4, .height = 4});
		const RenderTargetHandle target = gpu->createRenderTarget(colour, true);
		ASSERT_TRUE(target.isValid());
		gpu->setRenderTarget(target);
		gpu->clear({0.0F, 0.2F, 0.0F, 0.5F});
		const DrawUniforms flat{.projection = glm::ortho(0.0F, 4.0F, 4.0F, 0.0F, -1.0F, 1.0F), .viewportHeight = 4.0F, .pixelRatio = 1.0F};
		std::vector<uint8_t> pixels(4 * 4 * 4, 0);
		const auto			 drawn = [&](const DrawCall& call) {
			  gpu->draw({&call, 1});
			  gpu->readPixels(target, pixels);
			  return std::array<int, 4>{pixels[20], pixels[21], pixels[22], pixels[23]}; // pixel (1, 1)
		};
		const auto call = [&](uint32_t instance, BlendState blend, ChannelWrites writes, DepthState depth = DepthState::Off) {
			return DrawCall{
				.pipeline = pipeline,
				.geometry = geometry,
				.blend = blend,
				.writes = writes,
				.depth = depth,
				.firstInstance = instance,
				.instanceCount = 1
			};
		};
		// Within one of 8-bit rounding, which drivers differ in (0.75 is 191.25, 0.25 63.75).
		const auto expectNear = [](const std::array<int, 4>& actual, const std::array<int, 4>& expected) {
			for (size_t channel = 0; channel < 4; ++channel) {
				EXPECT_NEAR(actual[channel], expected[channel], 1) << "channel " << channel;
			}
		};
		gpu->setUniforms(flat);

		// The greater, then the lesser, of the alphas, and the alpha replaced, the colour kept each time.
		expectNear(drawn(call(0, BlendState::Max, ChannelWrites::Alpha)), {0, 51, 0, 191});
		expectNear(drawn(call(1, BlendState::Min, ChannelWrites::Alpha)), {0, 51, 0, 64});
		expectNear(drawn(call(2, BlendState::Replace, ChannelWrites::Alpha)), {0, 51, 0, 153});

		// Depth from the value: 0.5 written at the greater-or-equal test, 0.4 then refused by it, and
		// only the value whose depth is stored passes the equal test.
		gpu->clearDepth();
		DrawUniforms valued = flat;
		valued.coverageDepth = {0.25F, 0.5F}; // depth 0.25 plus half the value
		gpu->setUniforms(valued);
		drawn(call(3, BlendState::Alpha, ChannelWrites::None, DepthState::GreaterOrEqual));
		drawn(call(4, BlendState::Alpha, ChannelWrites::None, DepthState::GreaterOrEqual));
		EXPECT_NEAR(drawn(call(4, BlendState::Replace, ChannelWrites::Alpha, DepthState::Equal))[3], 153, 1);
		EXPECT_NEAR(drawn(call(3, BlendState::Replace, ChannelWrites::Alpha, DepthState::Equal))[3], 128, 1);

		// The weighted fill: destination alpha times the source's, then the straight colour over by it.
		gpu->setUniforms(flat);
		EXPECT_NEAR(drawn(call(3, BlendState::MultiplyDestinationAlpha, ChannelWrites::Alpha))[3], 64, 1);
		DrawUniforms straight = flat;
		straight.straightOutput = 1;
		gpu->setUniforms(straight);
		const std::array<int, 4> over = drawn(call(5, BlendState::OverByDestinationAlpha, ChannelWrites::Colour));
		EXPECT_NEAR(over[0], 64, 1); // straight red 1.0 at a quarter
		EXPECT_NEAR(over[1], 38, 1); // green 0.2 at three quarters
		EXPECT_NEAR(over[3], 64, 1);

		// One submission through every state a masked draw uses, the stencil's included, and a depth
		// clear; then the fixed state, as a game's GL finds it.
		DrawCall stencilled = call(3, BlendState::MultiplyDestinationAlpha, ChannelWrites::None, DepthState::Equal);
		stencilled.stencil = {.test = true, .reference = 0x10, .writeMask = 0x10, .pass = StencilOperation::Replace};
		const std::array<DrawCall, 3> masked = {
			call(0, BlendState::Max, ChannelWrites::None, DepthState::GreaterOrEqual),
			stencilled,
			call(5, BlendState::OverByDestinationAlpha, ChannelWrites::None),
		};
		gpu->draw(masked);
		gpu->clearDepth();

		EXPECT_FALSE(glIsEnabled(GL_DEPTH_TEST));
		EXPECT_FALSE(glIsEnabled(GL_BLEND));
		EXPECT_FALSE(glIsEnabled(GL_STENCIL_TEST));
		EXPECT_FALSE(glIsEnabled(GL_SCISSOR_TEST));
		std::array<GLint, 2> equations{};
		glGetIntegerv(GL_BLEND_EQUATION_RGB, &equations[0]);
		glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &equations[1]);
		EXPECT_EQ(equations, (std::array<GLint, 2>{GL_FUNC_ADD, GL_FUNC_ADD}));
		std::array<GLint, 6> stencilState{};
		glGetIntegerv(GL_STENCIL_FUNC, &stencilState[0]);
		glGetIntegerv(GL_STENCIL_REF, &stencilState[1]);
		glGetIntegerv(GL_STENCIL_VALUE_MASK, &stencilState[2]);
		glGetIntegerv(GL_STENCIL_FAIL, &stencilState[3]);
		glGetIntegerv(GL_STENCIL_PASS_DEPTH_FAIL, &stencilState[4]);
		glGetIntegerv(GL_STENCIL_PASS_DEPTH_PASS, &stencilState[5]);
		stencilState[2] &= 0xFF;
		EXPECT_EQ(stencilState, (std::array<GLint, 6>{GL_ALWAYS, 0, 0xFF, GL_KEEP, GL_KEEP, GL_KEEP}));
		std::array<GLint, 4> factors{};
		glGetIntegerv(GL_BLEND_SRC_RGB, &factors[0]);
		glGetIntegerv(GL_BLEND_DST_RGB, &factors[1]);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &factors[2]);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &factors[3]);
		EXPECT_EQ(factors, (std::array<GLint, 4>{GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA}));
		std::array<GLboolean, 4> channels{};
		glGetBooleanv(GL_COLOR_WRITEMASK, channels.data());
		EXPECT_EQ(channels, (std::array<GLboolean, 4>{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE}));
		GLint stencilWrites = 0;
		glGetIntegerv(GL_STENCIL_WRITEMASK, &stencilWrites);
		EXPECT_EQ(stencilWrites & 0xFF, 0xFF);
		GLboolean depthWrites = GL_FALSE;
		glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrites);
		EXPECT_EQ(depthWrites, GL_TRUE);
		GLint depthFunction = 0;
		glGetIntegerv(GL_DEPTH_FUNC, &depthFunction);
		EXPECT_EQ(depthFunction, GL_LESS);
		GLfloat depthClear = 0.0F;
		glGetFloatv(GL_DEPTH_CLEAR_VALUE, &depthClear);
		EXPECT_EQ(depthClear, 1.0F);
		EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

		gpu->setRenderTarget({});
		gpu->destroyRenderTarget(target);
		destroyTexture(colour);
		gpu->destroyGeometry(geometry);
		gpu->destroyBuffer(instances);
		gpu->destroyPipeline(pipeline);
	}
} // namespace cedar::backend::gl
