#include "cedar/backend/gl/GLBackend.h"

#include "cedar/primitives/InstanceData.h"
#include "cedar/utils/Log.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <optional>

namespace cedar::backend::gl {

	namespace {
		struct GLFormat {
			GLenum internal;
			GLenum format;
			GLenum type;
		};

		GLFormat glFormat(TextureFormat format) {
			switch (format) {
				case TextureFormat::Rgb8:
					return {GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE};
				case TextureFormat::Rgba16F:
					return {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT};
				case TextureFormat::Rgba32F:
					return {GL_RGBA32F, GL_RGBA, GL_FLOAT};
				case TextureFormat::Rgba8:
				default:
					return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE};
			}
		}

		// Set the unpack alignment an upload in `format` needs and return the host's, to
		// put back after: three-byte pixels break GL's default four-byte row alignment at
		// widths that are not a multiple of four. Pixel store is client state, so reading
		// it costs no GPU round trip; it is the one GL state the backend reads.
		GLint setUnpackAlignment(TextureFormat format) {
			GLint host = 4;
			glGetIntegerv(GL_UNPACK_ALIGNMENT, &host);
			glPixelStorei(GL_UNPACK_ALIGNMENT, format == TextureFormat::Rgb8 ? 1 : 4);
			return host;
		}

		// Where std140 puts each member of the DrawUniforms block, which is where the
		// C++ struct has it; createPipeline() checks the linked program against it.
		struct BlockMember {
			const char* name;
			size_t		offset;
		};
		constexpr BlockMember kBlockMembers[] = {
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

		// Whether the linked program's block holds every member where kBlockMembers says, logging the first that does not.
		bool blockMatches(GLuint program) {
			for (const BlockMember& member : kBlockMembers) {
				GLuint index = GL_INVALID_INDEX;
				glGetUniformIndices(program, 1, &member.name, &index);
				GLint offset = -1;
				if (index != GL_INVALID_INDEX) {
					glGetActiveUniformsiv(program, 1, &index, GL_UNIFORM_OFFSET, &offset);
				}
				if (offset != static_cast<GLint>(member.offset)) {
					LOG_ERROR(Renderer, "createPipeline: %s is at %d in the shaders, %zu in C++", member.name, offset, member.offset);
					return false;
				}
			}
			return true;
		}

		GLenum glUsage(BufferUsage usage) {
			switch (usage) {
				case BufferUsage::Dynamic:
					return GL_DYNAMIC_DRAW;
				case BufferUsage::Stream:
					return GL_STREAM_DRAW;
				case BufferUsage::Static:
				default:
					return GL_STATIC_DRAW;
			}
		}

		void applyBlend(BlendState blend) {
			if (blend == BlendState::Replace) {
				glDisable(GL_BLEND);
				return;
			}
			glEnable(GL_BLEND);
			switch (blend) {
				case BlendState::Max:
					glBlendEquation(GL_MAX); // takes no factors
					break;
				case BlendState::Min:
					glBlendEquation(GL_MIN);
					break;
				case BlendState::MultiplyDestinationAlpha:
					glBlendEquation(GL_FUNC_ADD);
					glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_DST_ALPHA, GL_ZERO);
					break;
				case BlendState::OverByDestinationAlpha:
					glBlendEquation(GL_FUNC_ADD);
					glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_ZERO, GL_ONE);
					break;
				case BlendState::Alpha:
				case BlendState::Replace:
				default:
					glBlendEquation(GL_FUNC_ADD);
					glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
					break;
			}
		}

		void applyDepth(DepthState depth) {
			switch (depth) {
				case DepthState::GreaterOrEqual:
					glEnable(GL_DEPTH_TEST);
					glDepthFunc(GL_GEQUAL);
					glDepthMask(GL_TRUE);
					break;
				case DepthState::Equal:
					glEnable(GL_DEPTH_TEST);
					glDepthFunc(GL_EQUAL);
					glDepthMask(GL_FALSE);
					break;
				case DepthState::Off:
				default:
					glDisable(GL_DEPTH_TEST);
					glDepthFunc(GL_LESS); // GL's default, which a game's depth-tested GL may rely on
					glDepthMask(GL_TRUE);
					break;
			}
		}

		GLenum glStencilOperation(StencilOperation operation) {
			switch (operation) {
				case StencilOperation::Zero:
					return GL_ZERO;
				case StencilOperation::Replace:
					return GL_REPLACE;
				case StencilOperation::Invert:
					return GL_INVERT;
				case StencilOperation::Keep:
				default:
					return GL_KEEP;
			}
		}

		// `stencil`'s test, function and operations; off is the fixed state's (test off, every bit
		// written, and GL's default function and operations, which a game's stencil code may rely on).
		void applyStencil(const StencilState& stencil) {
			if (!stencil.test) {
				glDisable(GL_STENCIL_TEST);
				glStencilFunc(GL_ALWAYS, 0, 0xFF);
				glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
				glStencilMask(0xFF);
				return;
			}
			glEnable(GL_STENCIL_TEST);
			glStencilFunc(stencil.function == StencilFunction::Equal ? GL_EQUAL : GL_ALWAYS, stencil.reference, stencil.readMask);
			glStencilOp(glStencilOperation(stencil.fail), GL_KEEP, glStencilOperation(stencil.pass));
			glStencilMask(stencil.writeMask);
		}

		void applyChannelWrites(ChannelWrites writes) {
			const GLboolean colour = writes == ChannelWrites::All || writes == ChannelWrites::Colour ? GL_TRUE : GL_FALSE;
			const GLboolean alpha = writes == ChannelWrites::All || writes == ChannelWrites::Alpha ? GL_TRUE : GL_FALSE;
			glColorMask(colour, colour, colour, alpha);
		}

		// A float attribute of `components` at `offset` in a `stride`-byte vertex of the bound GL_ARRAY_BUFFER.
		void floatAttribute(GLuint location, GLint components, size_t stride, size_t offset, GLuint divisor = 0) {
			glEnableVertexAttribArray(location);
			glVertexAttribPointer(
				location,
				components,
				GL_FLOAT,
				GL_FALSE,
				static_cast<GLsizei>(stride),
				reinterpret_cast<const void*>(offset) // NOLINT(performance-no-int-to-ptr)
			);
			if (divisor != 0) {
				glVertexAttribDivisor(location, divisor);
			}
		}

		// An integer attribute of `components` of `type` at `offset` in a `stride`-byte record of the
		// bound GL_ARRAY_BUFFER, one per instance.
		void uintAttribute(GLuint location, GLint components, GLenum type, size_t stride, size_t offset) {
			glEnableVertexAttribArray(location);
			glVertexAttribIPointer(
				location,
				components,
				type,
				static_cast<GLsizei>(stride),
				reinterpret_cast<const void*>(offset) // NOLINT(performance-no-int-to-ptr)
			);
			glVertexAttribDivisor(location, 1);
		}

		// The Batched layout's attributes, every one per instance, reading the bound
		// GL_ARRAY_BUFFER from instance `first`: GL 3.3 has no base instance, so a draw
		// of a later run points them there.
		void batchedAttributes(uint32_t first) {
			constexpr size_t kStride = sizeof(BatchInstance);
			const size_t	 base = static_cast<size_t>(first) * kStride;
			floatAttribute(1, 4, kStride, base + offsetof(BatchInstance, corners), 1);
			floatAttribute(3, 4, kStride, base + offsetof(BatchInstance, corners) + (2 * sizeof(cedar::Vec2)), 1);
			floatAttribute(4, 4, kStride, base + offsetof(BatchInstance, geometry), 1);
			floatAttribute(5, 4, kStride, base + offsetof(BatchInstance, clip), 1);
			uintAttribute(8, 2, GL_UNSIGNED_INT, kStride, base + offsetof(BatchInstance, radii));
			uintAttribute(9, 4, GL_UNSIGNED_INT, kStride, base + offsetof(BatchInstance, fills));
			uintAttribute(10, 1, GL_UNSIGNED_INT, kStride, base + offsetof(BatchInstance, border));
			uintAttribute(11, 2, GL_UNSIGNED_INT, kStride, base + offsetof(BatchInstance, shape));
			uintAttribute(12, 4, GL_UNSIGNED_BYTE, kStride, base + offsetof(BatchInstance, mode));
		}

		// Buffers are bound for writing on GL_COPY_WRITE_BUFFER, which no vertex array
		// records: an index buffer bound to GL_ELEMENT_ARRAY_BUFFER would land in
		// whatever vertex array a game's code left bound.
		constexpr GLenum kWriteTarget = GL_COPY_WRITE_BUFFER;
	} // namespace

	std::unique_ptr<GLBackend> GLBackend::create() {
		glewExperimental = GL_TRUE;
		const GLenum error = glewInit();
		if (error != GLEW_OK) {
			LOG_ERROR(Renderer, "GLEW initialization failed: %s", reinterpret_cast<const char*>(glewGetErrorString(error)));
			return nullptr;
		}
		return std::unique_ptr<GLBackend>(new GLBackend());
	}

	GLBackend::GLBackend() {
		glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniformAlignment);
		glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &timestampBits);
		drawRing = makeRing(kUniformBinding, sizeof(DrawUniforms));
		GLint stencilBits = 0;
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_STENCIL, GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &stencilBits);
		windowStencil = stencilBits >= 8;
		if (!windowStencil) {
			LOG_WARNING(Renderer, "The window has %d stencil bits, not 8; masked draws on it draw nothing", stencilBits);
		}
		GLint alphaBits = 0;
		GLint depthBits = 0;
		glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK_LEFT, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
		glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_DEPTH, GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthBits);
		windowAlphaAndDepth = alphaBits >= 8 && depthBits >= 24;
		if (!windowAlphaAndDepth) {
			LOG_WARNING(
				Renderer,
				"The window has %d alpha and %d depth bits, not 8 and 24; draws under a partial-coverage mask on it draw nothing",
				alphaBits,
				depthBits
			);
		}
		applyFixedState();
	}

	GLBackend::~GLBackend() = default;

	// --- Frame and state ---

	void GLBackend::applyFixedState() {
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_CULL_FACE);
		glDisable(GL_SCISSOR_TEST);
		applyDepth(DepthState::Off);
		glClearDepth(1.0);
		applyStencil({});
		applyChannelWrites(ChannelWrites::All);
	}

	void GLBackend::beginFrame() {
		applyFixedState();
	}

	void GLBackend::endFrame() {}

	void GLBackend::setWindowSize(int width, int height) {
		windowWidth = width;
		windowHeight = height;
	}

	void GLBackend::clear(const cedar::Color& color) {
		glClearColor(color.r, color.g, color.b, color.a);
		glClear(GL_COLOR_BUFFER_BIT);
	}

	void GLBackend::clearStencil(uint8_t bits) {
		if (!hasStencil()) {
			return;
		}
		glStencilMask(bits); // glClear writes only the bits the write mask lets through
		glClearStencil(0);
		glClear(GL_STENCIL_BUFFER_BIT);
		glStencilMask(0xFF); // the fixed state's
	}

	bool GLBackend::hasStencil() const {
		const TargetSlot* slot = targets.find(boundTarget);
		return slot != nullptr ? slot->stencil.isValid() : windowStencil;
	}

	void GLBackend::clearDepth() {
		if (!hasAlphaAndDepth()) {
			return;
		}
		glClearDepth(0.0);
		glClear(GL_DEPTH_BUFFER_BIT); // the fixed state writes depth
		glClearDepth(1.0);			  // the fixed state's, GL's default
	}

	bool GLBackend::hasAlphaAndDepth() const {
		const TargetSlot* slot = targets.find(boundTarget);
		return slot != nullptr ? slot->stencil.isValid() && slot->alpha : windowAlphaAndDepth;
	}

	void GLBackend::invalidateState() {
		applyFixedState();
		if (drawRing.lastOffset >= 0) {
			bind(drawRing);
		}
		for (const UniformRing& ring : hookRings) {
			bind(ring); // written, zeros at least, when it was made
		}
	}

	// --- Textures ---

	TextureHandle GLBackend::createTexture(const TextureDesc& desc) {
		if (desc.width <= 0 || desc.height <= 0) {
			LOG_ERROR(Renderer, "createTexture: empty size %dx%d", desc.width, desc.height);
			return {};
		}
		const GLFormat gl = glFormat(desc.format);
		glActiveTexture(GL_TEXTURE0); // the renderer's unit; GLTexture binds the new texture on the active one
		const GLint hostAlignment = setUnpackAlignment(desc.format);
		GLTexture	texture(desc.width, desc.height, gl.internal, gl.format, gl.type, desc.pixels);
		glPixelStorei(GL_UNPACK_ALIGNMENT, hostAlignment);
		if (!texture.isValid()) { // glGenTextures issued nothing: no GL context is current
			LOG_ERROR(Renderer, "createTexture: GL issued no texture for %dx%d; is a GL context current?", desc.width, desc.height);
			return {};
		}
		if (!desc.linear) { // GLTexture's constructor set linear and left the texture bound
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		}
		GLTexture::unbind();
		const TextureHandle handle = textures.insert({.texture = std::move(texture), .format = desc.format});
		if (!handle.isValid()) {
			LOG_ERROR(Renderer, "Texture table full (%zu live textures); handle not issued", textures.size());
		}
		return handle;
	}

	void GLBackend::updateTexture(TextureHandle texture, int x, int y, int width, int height, const void* pixels) {
		TextureSlot* slot = textures.find(texture);
		if (slot == nullptr || pixels == nullptr) {
			return;
		}
		const GLTexture& gl = slot->texture;
		if (x < 0 || y < 0 || width <= 0 || height <= 0 || x + width > gl.width() || y + height > gl.height()) {
			LOG_ERROR(
				Renderer, "updateTexture: rectangle %d,%d %dx%d is outside the %dx%d texture", x, y, width, height, gl.width(), gl.height()
			);
			return;
		}
		const GLFormat format = glFormat(slot->format);
		glActiveTexture(GL_TEXTURE0);
		gl.bind();
		const GLint hostAlignment = setUnpackAlignment(slot->format);
		glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, format.format, format.type, pixels);
		glPixelStorei(GL_UNPACK_ALIGNMENT, hostAlignment);
		GLTexture::unbind();
	}

	void GLBackend::destroyTexture(TextureHandle texture) {
		textures.erase(texture);
	}

	GLuint GLBackend::textureName(TextureHandle texture) const {
		const TextureSlot* slot = textures.find(texture);
		if (slot == nullptr && texture.isValid()) {
			// A stale or foreign handle samples texture 0; say so once rather than render silently wrong.
			static bool warned = false;
			if (!warned) {
				warned = true;
				LOG_WARNING(
					Renderer,
					"Texture handle %u (slot %u, generation %u) is not in the table; using texture 0",
					texture.value,
					texture.index(),
					texture.generation()
				);
			}
		}
		return slot != nullptr ? slot->texture.handle() : 0;
	}

	GLuint name(TextureHandle texture) {
		const auto* gl = dynamic_cast<const GLBackend*>(backend::active());
		return gl != nullptr ? gl->textureName(texture) : 0;
	}

	// --- Render targets ---

	GLuint GLBackend::framebuffer(RenderTargetHandle target) const {
		const TargetSlot* slot = targets.find(target);
		return slot != nullptr ? slot->framebuffer.handle() : 0;
	}

	RenderTargetHandle GLBackend::createRenderTarget(TextureHandle colour, bool withStencil) {
		const TextureSlot* texture = textures.find(colour);
		if (texture == nullptr) {
			LOG_ERROR(Renderer, "createRenderTarget: texture %u is not in the table", colour.value);
			return {};
		}
		const int	  width = texture->texture.width();
		const int	  height = texture->texture.height();
		GLFramebuffer fbo = GLFramebuffer::create();
		fbo.bind();
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture->texture.handle(), 0);
		// Depth 24 with stencil 8 rather than stencil alone: every GL 3.3 driver can complete it.
		GLRenderbuffer stencil = withStencil ? GLRenderbuffer::create(GL_DEPTH24_STENCIL8, width, height) : GLRenderbuffer{};
		if (withStencil) {
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, stencil.handle());
		}
		const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		glBindFramebuffer(GL_FRAMEBUFFER, framebuffer(boundTarget));
		if (status != GL_FRAMEBUFFER_COMPLETE) {
			LOG_ERROR(Renderer, "RenderTarget %dx%d: framebuffer incomplete (0x%x)", width, height, status);
			return {};
		}
		return targets.insert(
			{.framebuffer = std::move(fbo),
			 .stencil = std::move(stencil),
			 .width = width,
			 .height = height,
			 .alpha = texture->format != TextureFormat::Rgb8}
		);
	}

	void GLBackend::setRenderTarget(RenderTargetHandle target) {
		const TargetSlot* slot = targets.find(target);
		boundTarget = slot != nullptr ? target : RenderTargetHandle{};
		if (slot != nullptr) {
			glBindFramebuffer(GL_FRAMEBUFFER, slot->framebuffer);
			glViewport(0, 0, slot->width, slot->height);
		} else {
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			glViewport(0, 0, windowWidth, windowHeight);
		}
	}

	void GLBackend::readPixels(RenderTargetHandle target, std::span<uint8_t> rgba) {
		const TargetSlot* slot = targets.find(target);
		if (target.isValid() && slot == nullptr) {
			return;
		}
		const int width = slot != nullptr ? slot->width : windowWidth;
		const int height = slot != nullptr ? slot->height : windowHeight;
		if (width <= 0 || height <= 0 || rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4) {
			return;
		}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, slot != nullptr ? slot->framebuffer.handle() : 0);
		glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
		glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer(boundTarget));
	}

	void GLBackend::destroyRenderTarget(RenderTargetHandle target) {
		if (targets.erase(target) && target == boundTarget) {
			boundTarget = {}; // GL binds framebuffer 0 when the bound one is deleted
		}
	}

	// --- Buffers and geometry ---

	BufferHandle GLBackend::createBuffer(BufferUsage usage, size_t bytes, const void* data) {
		GLBuffer buffer = GLBuffer::create(kWriteTarget);
		buffer.bind();
		glBufferData(kWriteTarget, static_cast<GLsizeiptr>(bytes), data, glUsage(usage));
		return buffers.insert({.buffer = std::move(buffer), .usage = usage, .capacity = bytes});
	}

	void GLBackend::updateBuffer(BufferHandle buffer, size_t offset, size_t bytes, const void* data) {
		BufferSlot* slot = buffers.find(buffer);
		if (slot == nullptr || bytes == 0 || data == nullptr) {
			return;
		}
		slot->buffer.bind();
		if (slot->usage == BufferUsage::Stream && offset == 0) {
			// New storage rather than a write over the old: a draw still reading it keeps
			// it, and nothing waits. Sized to this write, never to the largest so far, or
			// one huge flush makes every later one allocate that much. The power of two
			// keeps a batch whose size wobbles asking the driver for the same size.
			slot->capacity = std::bit_ceil(bytes);
			glBufferData(kWriteTarget, static_cast<GLsizeiptr>(slot->capacity), nullptr, GL_STREAM_DRAW);
		} else if (offset + bytes > slot->capacity) {
			LOG_ERROR(Renderer, "updateBuffer: %zu bytes at %zu overrun the %zu-byte buffer", bytes, offset, slot->capacity);
			return;
		}
		glBufferSubData(kWriteTarget, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(bytes), data);
	}

	void GLBackend::destroyBuffer(BufferHandle buffer) {
		buffers.erase(buffer);
	}

	GeometryHandle GLBackend::createGeometry(const GeometryDesc& desc) {
		const BufferSlot* vertices = buffers.find(desc.vertices);
		const BufferSlot* indices = buffers.find(desc.indices);
		const BufferSlot* instances = buffers.find(desc.instances);
		const bool		  mesh = desc.layout == VertexLayout::InstancedMesh;
		if (vertices == nullptr || (mesh && (indices == nullptr || instances == nullptr))) {
			LOG_ERROR(Renderer, "createGeometry: a buffer is missing");
			return {};
		}

		GLVertexArray vertexArray = GLVertexArray::create();
		vertexArray.bind();
		glBindBuffer(GL_ARRAY_BUFFER, vertices->buffer);
		switch (desc.layout) {
			case VertexLayout::Batched:
				// Locations 0, 2, 6 and 7 are the instanced mesh's, and stay disabled here
				batchedAttributes(0);
				break;
			case VertexLayout::InstancedMesh:
				// Locations 1, 3, 4 and 5 stay disabled and read GL's default (0, 0, 0, 1);
				// the instanced path uses only position and colour.
				floatAttribute(0, 2, sizeof(InstancedMeshVertex), offsetof(InstancedMeshVertex, position));
				floatAttribute(2, 4, sizeof(InstancedMeshVertex), offsetof(InstancedMeshVertex, color));
				// Per instance (divisor 1): (worldPosition.xy, rotation, scale), then the tint
				glBindBuffer(GL_ARRAY_BUFFER, instances->buffer);
				floatAttribute(6, 4, sizeof(InstanceData), 0, 1);
				floatAttribute(7, 4, sizeof(InstanceData), offsetof(InstanceData, colorTint), 1);
				break;
		}
		if (mesh) {
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices->buffer);
		}
		GLVertexArray::unbind();
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		return geometries.insert(
			{.vertexArray = std::move(vertexArray), .layout = desc.layout, .instances = mesh ? 0U : vertices->buffer.handle()}
		);
	}

	void GLBackend::destroyGeometry(GeometryHandle geometry) {
		geometries.erase(geometry);
	}

	// --- Pipelines and drawing ---

	PipelineHandle GLBackend::createPipeline(const ShaderSource& source) {
		Shader shader;
		if (source.vertex == nullptr || source.fragment == nullptr || !shader.loadFromSource(source.vertex, source.fragment)) {
			LOG_ERROR(Renderer, "createPipeline: the program did not build");
			return {};
		}
		const GLuint program = shader.getProgram();
		const GLuint block = glGetUniformBlockIndex(program, kDrawUniformsBlock);
		if (block == GL_INVALID_INDEX) {
			LOG_ERROR(Renderer, "createPipeline: the program declares no %s block", kDrawUniformsBlock);
			return {};
		}
		// The block's size between its last member's end and the struct's padded size, and
		// every member where the struct has it: a shader reordered within the block would
		// otherwise link and draw garbage, wherever no GL test runs.
		GLint blockSize = 0;
		glGetActiveUniformBlockiv(program, block, GL_UNIFORM_BLOCK_DATA_SIZE, &blockSize);
		constexpr size_t kBlockEnd = offsetof(DrawUniforms, straightOutput) + sizeof(int32_t);
		if (blockSize < static_cast<GLint>(kBlockEnd) || static_cast<size_t>(blockSize) > sizeof(DrawUniforms)) {
			LOG_ERROR(
				Renderer, "createPipeline: %s is %d bytes in the shaders, %zu in C++", kDrawUniformsBlock, blockSize, sizeof(DrawUniforms)
			);
			return {};
		}
		if (!blockMatches(program) || !bindHookBlocks(program, source)) {
			return {};
		}
		glUniformBlockBinding(program, block, kUniformBinding);
		shader.use();
		constexpr std::array<GLint, kTextureSlots> kUnits = {0, 1, 2, 3, 4, 5, 6, 7};
		glUniform1iv(glGetUniformLocation(program, "u_textures"), static_cast<GLsizei>(kUnits.size()), kUnits.data());
		shader.unbind();
		return pipelines.insert(std::move(shader));
	}

	void GLBackend::destroyPipeline(PipelineHandle pipeline) {
		pipelines.erase(pipeline);
	}

	GLuint GLBackend::programName(PipelineHandle pipeline) const {
		const Shader* shader = pipelines.find(pipeline);
		return shader != nullptr ? shader->getProgram() : 0;
	}

	GLuint GLBackend::bufferName(BufferHandle buffer) const {
		const BufferSlot* slot = buffers.find(buffer);
		return slot != nullptr ? slot->buffer.handle() : 0;
	}

	GLBackend::UniformRing GLBackend::makeRing(GLuint binding, GLsizeiptr size) const {
		UniformRing ring{
			.binding = binding,
			.size = size,
			.stride = ((size + uniformAlignment - 1) / uniformAlignment) * uniformAlignment,
			.buffer = GLBuffer::create(GL_UNIFORM_BUFFER),
			.last = std::vector<std::byte>(static_cast<size_t>(size)),
		};
		glBindBuffer(GL_UNIFORM_BUFFER, ring.buffer);
		glBufferData(GL_UNIFORM_BUFFER, ring.stride * kUniformSlots, nullptr, GL_STREAM_DRAW);
		return ring;
	}

	void GLBackend::write(UniformRing& ring, const void* data) {
		// A repeat of the last values (every instanced draw of a pass shares its camera)
		// binds their slot again: a write into a buffer the GPU is drawing from costs GPU
		// time, about 2.5 us each on NVIDIA.
		if (ring.lastOffset >= 0 && std::memcmp(ring.last.data(), data, ring.last.size()) == 0) {
			bind(ring);
			return;
		}
		glBindBuffer(GL_UNIFORM_BUFFER, ring.buffer);
		if (ring.slot == kUniformSlots) {
			// Every slot may still be read by a draw in flight: fresh storage rather than a wait.
			glBufferData(GL_UNIFORM_BUFFER, ring.stride * kUniformSlots, nullptr, GL_STREAM_DRAW);
			ring.slot = 0;
		}
		ring.lastOffset = ring.stride * ring.slot;
		++ring.slot;
		glBufferSubData(GL_UNIFORM_BUFFER, ring.lastOffset, ring.size, data);
		std::memcpy(ring.last.data(), data, ring.last.size());
		bind(ring);
	}

	void GLBackend::bind(const UniformRing& ring) {
		glBindBufferRange(GL_UNIFORM_BUFFER, ring.binding, ring.buffer, ring.lastOffset, ring.size);
	}

	GLBackend::UniformRing* GLBackend::hookRing(GLuint binding) {
		const auto found =
			std::find_if(hookRings.begin(), hookRings.end(), [binding](const UniformRing& ring) { return ring.binding == binding; });
		return found != hookRings.end() ? &*found : nullptr;
	}

	bool GLBackend::hookBlockMatches(GLuint program, GLuint index, const HookUniformBlock& hook) const {
		// The size the build generated is the driver's, padded to 16 as std140 pads the block,
		// and each member sits where the build says; a member the driver reports inactive has
		// no offset to check.
		const char* hookName = hook.hook != nullptr ? hook.hook : "?";
		GLint		size = 0;
		glGetActiveUniformBlockiv(program, index, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
		const GLint		   padded = (size + 15) / 16 * 16;
		const UniformRing* ring = nullptr;
		for (const UniformRing& existing : hookRings) {
			ring = existing.binding == hook.binding ? &existing : ring;
		}
		if (padded != static_cast<GLint>(hook.size) || (ring != nullptr && ring->size != static_cast<GLsizeiptr>(hook.size))) {
			LOG_ERROR(Renderer, "createPipeline: hook %s's block is %d bytes in the program, %u in C++", hookName, padded, hook.size);
			return false;
		}
		for (const HookUniformMember& member : hook.members) {
			GLuint memberIndex = GL_INVALID_INDEX;
			glGetUniformIndices(program, 1, &member.name, &memberIndex);
			if (memberIndex == GL_INVALID_INDEX) {
				continue;
			}
			GLint offset = -1;
			glGetActiveUniformsiv(program, 1, &memberIndex, GL_UNIFORM_OFFSET, &offset);
			if (offset != static_cast<GLint>(member.offset)) {
				LOG_ERROR(
					Renderer,
					"createPipeline: hook %s's %s is at %d in the program, %u in C++",
					hookName,
					member.name,
					offset,
					member.offset
				);
				return false;
			}
		}
		return true;
	}

	bool GLBackend::bindHookBlocks(GLuint program, const ShaderSource& source) {
		// Every block checked before any is bound or any ring made, so a pipeline that fails
		// leaves nothing behind. A point's ring is made, zeroed, the first time a pipeline
		// declares it. A block the driver has inactive (its only reads folded away, where
		// glslang kept them) is skipped rather than failing every draw.
		struct Active {
			const HookUniformBlock* hook;
			GLuint					index;
		};
		std::vector<Active> active;
		for (const HookUniformBlock& hook : source.hookBlocks) {
			const char* hookName = hook.hook != nullptr ? hook.hook : "?";
			if (hook.binding == kUniformBinding || hook.block == nullptr) {
				LOG_ERROR(Renderer, "createPipeline: hook %s's block has no name or claims binding point 0", hookName);
				return false;
			}
			const GLuint index = glGetUniformBlockIndex(program, hook.block);
			if (index == GL_INVALID_INDEX) {
				LOG_WARNING(
					Renderer,
					"createPipeline: hook %s's block %s is inactive in the linked program; writes to it are ignored",
					hookName,
					hook.block
				);
				if (std::find(inactiveHookBindings.begin(), inactiveHookBindings.end(), hook.binding) == inactiveHookBindings.end()) {
					inactiveHookBindings.push_back(hook.binding);
				}
				continue;
			}
			if (!hookBlockMatches(program, index, hook)) {
				return false;
			}
			active.push_back({.hook = &hook, .index = index});
		}
		for (const Active& block : active) {
			glUniformBlockBinding(program, block.index, block.hook->binding);
			if (hookRing(block.hook->binding) == nullptr) {
				hookRings.push_back(makeRing(block.hook->binding, block.hook->size));
				const std::vector<std::byte> zeros(block.hook->size);
				write(hookRings.back(), zeros.data());
			}
		}
		return true;
	}

	void GLBackend::setUniforms(const DrawUniforms& uniforms) {
		write(drawRing, &uniforms);
	}

	void GLBackend::setHookUniforms(uint32_t binding, std::span<const std::byte> bytes) {
		UniformRing* ring = hookRing(binding);
		if (ring == nullptr && std::find(inactiveHookBindings.begin(), inactiveHookBindings.end(), binding) != inactiveHookBindings.end()) {
			return; // the block is inactive; createPipeline() said so once
		}
		if (ring == nullptr || static_cast<GLsizeiptr>(bytes.size()) != ring->size) {
			LOG_ERROR(
				Renderer, "setHookUniforms: %zu bytes for binding point %u, which no pipeline declares that size for", bytes.size(), binding
			);
			return;
		}
		write(*ring, bytes.data());
	}

	void GLBackend::draw(std::span<const DrawCall> calls) {
		// Nothing is assumed bound on entry: a game's GL may have run since the last
		// submission. Within this one, a binding changes only where the calls differ.
		GLuint									 program = 0;
		GLuint									 vertexArray = 0;
		std::optional<BlendState>				 blend;
		StencilState							 stencil{};					  // off is the fixed state, in force on entry
		ChannelWrites							 writes = ChannelWrites::All; // so are every channel's writes
		DepthState								 depth = DepthState::Off;	  // and no depth test
		bool									 equationChanged = false;	  // a draw blended with other than add
		bool									 functionChanged = false;	  // or with other factors than Alpha's
		std::array<TextureHandle, kTextureSlots> bound{};					  // what this submission left on each unit
		for (const DrawCall& call : calls) {
			const Shader* pipeline = pipelines.find(call.pipeline);
			GeometrySlot* geometry = geometries.find(call.geometry);
			if (pipeline == nullptr || geometry == nullptr) {
				continue;
			}
			const bool batched = geometry->layout == VertexLayout::Batched;
			if (batched ? call.instanceCount == 0 : call.indexCount == 0) {
				continue;
			}
			if (pipeline->getProgram() != program) {
				program = pipeline->getProgram();
				glUseProgram(program);
			}
			if (geometry->vertexArray.handle() != vertexArray) {
				vertexArray = geometry->vertexArray.handle();
				glBindVertexArray(vertexArray);
			}
			if (blend != call.blend) {
				applyBlend(call.blend);
				blend = call.blend;
				equationChanged = equationChanged || call.blend == BlendState::Max || call.blend == BlendState::Min;
				functionChanged = functionChanged || call.blend == BlendState::MultiplyDestinationAlpha ||
								  call.blend == BlendState::OverByDestinationAlpha;
			}
			if (stencil != call.stencil) {
				applyStencil(call.stencil);
				stencil = call.stencil;
			}
			if (writes != call.writes) {
				applyChannelWrites(call.writes);
				writes = call.writes;
			}
			if (depth != call.depth) {
				applyDepth(call.depth);
				depth = call.depth;
			}
			for (size_t unit = 0; unit < kTextureSlots; ++unit) {
				if (call.textures[unit].isValid() && call.textures[unit] != bound[unit]) {
					glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
					glBindTexture(GL_TEXTURE_2D, textureName(call.textures[unit]));
					bound[unit] = call.textures[unit];
				}
			}
			if (batched) {
				if (geometry->firstInstance != call.firstInstance) {
					glBindBuffer(GL_ARRAY_BUFFER, geometry->instances);
					batchedAttributes(call.firstInstance);
					glBindBuffer(GL_ARRAY_BUFFER, 0);
					geometry->firstInstance = call.firstInstance;
				}
				glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(call.instanceCount));
				continue;
			}
			const uintptr_t offset = static_cast<uintptr_t>(call.indexOffset) * sizeof(uint16_t);
			const auto*		indices = reinterpret_cast<const void*>(offset); // NOLINT(performance-no-int-to-ptr)
			if (call.instanceCount > 0) {
				glDrawElementsInstanced(
					GL_TRIANGLES,
					static_cast<GLsizei>(call.indexCount),
					GL_UNSIGNED_SHORT,
					indices,
					static_cast<GLsizei>(call.instanceCount)
				);
			} else {
				glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(call.indexCount), GL_UNSIGNED_SHORT, indices);
			}
		}

		// What the batch has always left behind: no vertex array (a game's index-buffer
		// bind would otherwise land in ours), no texture on a unit it bound, unit 0
		// active, blending off with the add equation, and the fixed stencil, depth and
		// channel-write state.
		if (stencil != StencilState{}) {
			applyStencil({});
		}
		if (writes != ChannelWrites::All) {
			applyChannelWrites(ChannelWrites::All);
		}
		if (depth != DepthState::Off) {
			applyDepth(DepthState::Off);
		}
		if (equationChanged) {
			glBlendEquation(GL_FUNC_ADD);
		}
		if (functionChanged) {
			glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		}
		if (vertexArray != 0) {
			GLVertexArray::unbind();
		}
		bool anyBound = false;
		for (size_t unit = 0; unit < kTextureSlots; ++unit) {
			if (bound[unit].isValid()) {
				glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
				GLTexture::unbind();
				anyBound = true;
			}
		}
		if (anyBound) {
			glActiveTexture(GL_TEXTURE0);
		}
		if (blend.has_value()) {
			glDisable(GL_BLEND);
		}
	}

	void GLBackend::beginForeignDraws(PipelineHandle pipeline, BlendState blend) {
		applyBlend(blend);
		// No pipeline binds no program, so the caller's draws draw nothing rather than
		// run under whatever program a game's pass left bound.
		const Shader* shader = pipelines.find(pipeline);
		glUseProgram(shader != nullptr ? shader->getProgram() : 0);
	}

	void GLBackend::endForeignDraws() {
		GLVertexArray::unbind();
		glDisable(GL_BLEND);
	}

	// --- Timestamp queries ---

	// glQueryCounter is core in 3.3, but a driver may count GL_TIMESTAMP with no bits (some of macOS's);
	// there every query is refused, so a GPU timer reports none rather than zeros.
	QueryHandle GLBackend::createTimestampQuery() {
		if (timestampBits == 0) {
			static bool warned = false;
			if (!warned) {
				warned = true;
				LOG_WARNING(Renderer, "createTimestampQuery: GL_TIMESTAMP has no counter bits on this driver; no GPU timing");
			}
			return {};
		}
		return queries.insert(GLQuery::create());
	}

	void GLBackend::writeTimestamp(QueryHandle query) {
		if (const GLQuery* gl = queries.find(query); gl != nullptr) {
			gl->recordTimestamp();
		}
	}

	bool GLBackend::timestampReady(QueryHandle query) {
		const GLQuery* gl = queries.find(query);
		return gl != nullptr && gl->isResultAvailable();
	}

	uint64_t GLBackend::timestampNs(QueryHandle query) {
		const GLQuery* gl = queries.find(query);
		return gl != nullptr ? gl->getResult() : 0;
	}

	void GLBackend::destroyTimestampQuery(QueryHandle query) {
		queries.erase(query);
	}

} // namespace cedar::backend::gl
