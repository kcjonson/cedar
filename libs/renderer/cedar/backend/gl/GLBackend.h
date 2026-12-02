#pragma once

// The OpenGL 3.3 core backend: every GL object the renderer draws with lives in
// its tables, behind the handles of backend/Backend.h. One per GL context, made on
// the calling thread's current context by create(), which also initialises GLEW;
// destroy it while that context is still current.
//
// This header is the opt-in GL path (as are the gl/ wrappers and Shader), outside
// the layering check that keeps GL off the renderer's public headers.

#include "cedar/backend/Backend.h"
#include "cedar/backend/SlotTable.h"
#include "cedar/backend/gl/GLBuffer.h"
#include "cedar/backend/gl/GLFramebuffer.h"
#include "cedar/backend/gl/GLQuery.h"
#include "cedar/backend/gl/GLRenderbuffer.h"
#include "cedar/backend/gl/GLTexture.h"
#include "cedar/backend/gl/GLVertexArray.h"
#include "cedar/backend/gl/Shader.h"
#include <GL/glew.h>
#include <cstddef>
#include <memory>
#include <vector>

namespace cedar::backend::gl {

	class GLBackend final : public Backend {
	  public:
		// Initialise GLEW on the current context and set the fixed state; null, with
		// an error logged, when GLEW cannot initialise.
		static std::unique_ptr<GLBackend> create();

		~GLBackend() override;

		GLBackend(const GLBackend&) = delete;
		GLBackend& operator=(const GLBackend&) = delete;
		GLBackend(GLBackend&&) = delete;
		GLBackend& operator=(GLBackend&&) = delete;

		void beginFrame() override;
		void endFrame() override;
		void setWindowSize(int width, int height) override;
		void clear(const cedar::Color& color) override;
		void clearStencil(uint8_t bits) override;
		bool hasStencil() const override;
		void clearDepth() override;
		bool hasAlphaAndDepth() const override;
		void invalidateState() override;

		TextureHandle createTexture(const TextureDesc& desc) override;
		void		  updateTexture(TextureHandle texture, int x, int y, int width, int height, const void* pixels) override;
		void		  destroyTexture(TextureHandle texture) override;
		bool		  hasTexture(TextureHandle texture) const override { return textures.find(texture) != nullptr; }

		RenderTargetHandle createRenderTarget(TextureHandle colour, bool withStencil) override;
		void			   setRenderTarget(RenderTargetHandle target) override;
		void			   readPixels(RenderTargetHandle target, std::span<uint8_t> rgba) override;
		void			   destroyRenderTarget(RenderTargetHandle target) override;

		BufferHandle createBuffer(BufferUsage usage, size_t bytes, const void* data) override;
		void		 updateBuffer(BufferHandle buffer, size_t offset, size_t bytes, const void* data) override;
		void		 destroyBuffer(BufferHandle buffer) override;

		GeometryHandle createGeometry(const GeometryDesc& desc) override;
		void		   destroyGeometry(GeometryHandle geometry) override;

		PipelineHandle createPipeline(const ShaderSource& source) override;
		void		   destroyPipeline(PipelineHandle pipeline) override;

		void setUniforms(const DrawUniforms& uniforms) override;
		void setHookUniforms(uint32_t binding, std::span<const std::byte> bytes) override;
		void draw(std::span<const DrawCall> calls) override;
		void beginForeignDraws(PipelineHandle pipeline, BlendState blend) override;
		void endForeignDraws() override;

		QueryHandle createTimestampQuery() override;
		void		writeTimestamp(QueryHandle query) override;
		bool		timestampReady(QueryHandle query) override;
		uint64_t	timestampNs(QueryHandle query) override;
		void		destroyTimestampQuery(QueryHandle query) override;

		// GL names, 0 for an invalid or stale handle: for a game pass binding a
		// renderer texture to its own sampler, and for the GL tests.
		[[nodiscard]] GLuint textureName(TextureHandle texture) const;
		[[nodiscard]] GLuint programName(PipelineHandle pipeline) const;
		[[nodiscard]] GLuint bufferName(BufferHandle buffer) const;

		// The binding point the DrawUniforms block reads (the hooks' blocks read theirs,
		// 1 up), and how many writes a binding point's ring holds before it is orphaned.
		static constexpr GLuint kUniformBinding = 0;
		static constexpr int	kUniformSlots = 512;

	  private:
		GLBackend();

		struct TextureSlot {
			GLTexture	  texture;
			TextureFormat format = TextureFormat::Rgba8;
		};

		struct TargetSlot {
			GLFramebuffer  framebuffer;
			GLRenderbuffer stencil; // depth 24, stencil 8, when the target has a stencil buffer
			int			   width = 0;
			int			   height = 0;
			bool		   alpha = false; // the colour carries alpha
		};

		struct BufferSlot {
			GLBuffer	buffer;
			BufferUsage usage = BufferUsage::Static;
			size_t		capacity = 0;
		};

		struct GeometrySlot {
			GLVertexArray vertexArray;
			VertexLayout  layout = VertexLayout::Batched;
			GLuint		  instances = 0;	 // Batched: the BatchInstance buffer its attributes read
			uint32_t	  firstInstance = 0; // Batched: the instance its attributes start at now
		};

		// setUniforms() and setHookUniforms() write slot after slot of one buffer per
		// binding point, and orphan it (new storage, the old kept until the draws reading
		// it finish) when it runs out. The last values written, and their slot, which a
		// repeat of them binds again.
		struct UniformRing {
			GLuint				   binding = 0;
			GLsizeiptr			   size = 0;   // bytes a write takes
			GLsizeiptr			   stride = 0; // size rounded up to GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT
			GLBuffer			   buffer;
			int					   slot = 0;
			std::vector<std::byte> last;
			GLintptr			   lastOffset = -1;
		};

		void		 applyFixedState();
		GLuint		 framebuffer(RenderTargetHandle target) const;
		UniformRing	 makeRing(GLuint binding, GLsizeiptr size) const;
		static void	 write(UniformRing& ring, const void* data);
		static void	 bind(const UniformRing& ring);
		UniformRing* hookRing(GLuint binding);
		bool		 bindHookBlocks(GLuint program, const ShaderSource& source);
		bool		 hookBlockMatches(GLuint program, GLuint index, const HookUniformBlock& hook) const;

		SlotTable<TextureHandle, TextureSlot>	  textures;
		SlotTable<RenderTargetHandle, TargetSlot> targets;
		SlotTable<BufferHandle, BufferSlot>		  buffers;
		SlotTable<GeometryHandle, GeometrySlot>	  geometries;
		SlotTable<PipelineHandle, Shader>		  pipelines;
		SlotTable<QueryHandle, GLQuery>			  queries;

		GLint					 uniformAlignment = 256;
		GLint					 timestampBits = 0;	   // GL_TIMESTAMP's counter bits; 0 where the driver has no timestamps
		UniformRing				 drawRing;			   // DrawUniforms, on kUniformBinding
		std::vector<UniformRing> hookRings;			   // one per hook block binding point, made by createPipeline()
		std::vector<GLuint>		 inactiveHookBindings; // points whose block a pipeline had inactive; writes there are dropped

		RenderTargetHandle boundTarget;
		bool			   windowStencil = false;		// the default framebuffer has 8 stencil bits
		bool			   windowAlphaAndDepth = false; // and 8 alpha and 24 depth bits
		int				   windowWidth = 0;
		int				   windowHeight = 0;
	};

	// The GL name of `texture` in the backend Primitives::init() was given, when that
	// is a GLBackend; 0 for an invalid or stale handle, or with no GLBackend there. A
	// game pass binds a renderer texture to its own sampler with it.
	GLuint name(TextureHandle texture);

} // namespace cedar::backend::gl
