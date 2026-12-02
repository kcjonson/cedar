#pragma once

// A backend that touches no GPU: it issues handles, keeps what is written into
// buffers, and records what it is asked to do, so the renderer's tests (and a
// game's) run headless and check what would have reached the GPU. Nothing is
// drawn; readPixels() reads zeros where GL would read, and a timestamp is ready, at
// 0, once it is written. Not final, so a test can override what a GPU would answer
// (timestamps that lag, or none).

#include "cedar/backend/Backend.h"
#include "cedar/backend/SlotTable.h"
#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace cedar::backend {

	class NullBackend : public Backend {
	  public:
		// One setHookUniforms() call.
		struct HookUniforms {
			uint32_t			   binding = 0;
			std::vector<std::byte> bytes;
		};

		// A rect a batched draw carried that names a fill hook: which of the draw's instances it
		// is, from 0, the hook's fill index and its params.
		struct RecordedFill {
			uint32_t				instance = 0;
			uint32_t				index = 0;
			std::array<uint32_t, 3> params{};
		};

		// One DrawCall as submitted, with the uniforms it would have read.
		struct RecordedDraw {
			DrawCall				  call;
			DrawUniforms			  uniforms;
			std::vector<HookUniforms> hookUniforms;	  // the last write at each binding point written, by binding point
			std::vector<RecordedFill> fills;		  // its hooked rects, in instance order
			int						  submission = 0; // which draw() it came in, from 0

			// What the draw read at `binding`; empty when nothing was written there.
			[[nodiscard]] std::span<const std::byte> hookBlock(uint32_t binding) const;
		};

		// A pipeline as made: its stages' text and the hook blocks it declared (their
		// names still the caller's).
		struct PipelineRecord {
			std::string					  vertex;
			std::string					  fragment;
			std::vector<HookUniformBlock> hookBlocks;
		};

		struct TextureUpdate {
			TextureHandle texture;
			int			  x = 0;
			int			  y = 0;
			int			  width = 0;
			int			  height = 0;
		};

		// One clearStencil(): the bits it zeroed, and how many draws were recorded before it.
		struct StencilClear {
			uint8_t bits = 0;
			size_t	drawsBefore = 0;
		};

		// Live objects of each kind.
		struct Counts {
			size_t textures = 0;
			size_t targets = 0;
			size_t buffers = 0;
			size_t geometries = 0;
			size_t pipelines = 0;
			size_t queries = 0;
		};

		NullBackend() = default;

		void beginFrame() override { ++frameCount; }
		void endFrame() override {}
		void setWindowSize(int width, int height) override;
		void clear(const cedar::Color& color) override { clearColors.push_back(color); }
		void clearStencil(uint8_t bits) override;
		bool hasStencil() const override;
		void clearDepth() override;
		bool hasAlphaAndDepth() const override;
		void invalidateState() override { ++invalidationCount; }

		TextureHandle createTexture(const TextureDesc& desc) override;
		void		  updateTexture(TextureHandle texture, int x, int y, int width, int height, const void* pixels) override;
		void		  destroyTexture(TextureHandle texture) override { textureTable.erase(texture); }
		bool		  hasTexture(TextureHandle texture) const override { return textureTable.find(texture) != nullptr; }

		RenderTargetHandle createRenderTarget(TextureHandle colour, bool withStencil) override;
		void			   setRenderTarget(RenderTargetHandle target) override;
		void			   readPixels(RenderTargetHandle target, std::span<uint8_t> rgba) override;
		void			   destroyRenderTarget(RenderTargetHandle target) override { targetTable.erase(target); }

		BufferHandle createBuffer(BufferUsage usage, size_t bytes, const void* data) override;
		void		 updateBuffer(BufferHandle buffer, size_t offset, size_t bytes, const void* data) override;
		void		 destroyBuffer(BufferHandle buffer) override { bufferTable.erase(buffer); }

		GeometryHandle createGeometry(const GeometryDesc& desc) override;
		void		   destroyGeometry(GeometryHandle geometry) override { geometryTable.erase(geometry); }

		PipelineHandle createPipeline(const ShaderSource& source) override;
		void		   destroyPipeline(PipelineHandle pipeline) override { pipelineTable.erase(pipeline); }

		void setUniforms(const DrawUniforms& uniforms) override;
		void setHookUniforms(uint32_t binding, std::span<const std::byte> bytes) override;
		void draw(std::span<const DrawCall> calls) override;
		void beginForeignDraws(PipelineHandle pipeline, BlendState blend) override;
		void endForeignDraws() override { ++foreignDrawEnds; }

		QueryHandle createTimestampQuery() override { return queryTable.insert(false); }
		void		writeTimestamp(QueryHandle query) override;
		bool		timestampReady(QueryHandle query) override;
		uint64_t	timestampNs(QueryHandle /*query*/) override { return 0; }
		void		destroyTimestampQuery(QueryHandle query) override { queryTable.erase(query); }

		// --- What it was asked ---

		[[nodiscard]] const std::vector<RecordedDraw>&		 draws() const { return recordedDraws; }
		[[nodiscard]] const std::vector<DrawUniforms>&		 uniformWrites() const { return uniformHistory; }
		[[nodiscard]] const std::vector<HookUniforms>&		 hookUniformWrites() const { return hookHistory; }
		[[nodiscard]] const std::vector<RenderTargetHandle>& targetsBound() const { return targetBinds; }
		[[nodiscard]] const std::vector<TextureUpdate>&		 textureUpdates() const { return updates; }
		[[nodiscard]] const std::vector<cedar::Color>&		 clears() const { return clearColors; }
		[[nodiscard]] int									 frames() const { return frameCount; }
		[[nodiscard]] int									 invalidations() const { return invalidationCount; }
		[[nodiscard]] int									 timestampsWritten() const { return timestampCount; }
		[[nodiscard]] int									 pixelReads() const { return pixelReadCount; } // readPixels() calls
		// Textures createTexture() made, destroyed since or not.
		[[nodiscard]] int texturesMade() const { return textureCount; }
		// beginForeignDraws() calls, the pipeline of the last, and endForeignDraws() calls.
		[[nodiscard]] int			 foreignDrawsBegun() const { return foreignDrawBegins; }
		[[nodiscard]] PipelineHandle foreignPipeline() const { return lastForeignPipeline; }
		[[nodiscard]] int			 foreignDrawsEnded() const { return foreignDrawEnds; }
		// clearStencil() calls on a target with a stencil buffer, in order.
		[[nodiscard]] const std::vector<StencilClear>& stencilClears() const { return stencilClearRecord; }
		// clearDepth() calls on a target with alpha and depth: how many draws were recorded before each.
		[[nodiscard]] const std::vector<size_t>& depthClears() const { return depthClearRecord; }

		// Whether the window has a stencil buffer, as a GL window made with stencil bits does; true until set.
		void setWindowStencil(bool stencil) { windowStencil = stencil; }
		// Whether the window has 8 alpha and 24 depth bits; true until set.
		void setWindowAlphaAndDepth(bool alphaAndDepth) { windowAlphaAndDepth = alphaAndDepth; }

		// The buffer's bytes as last written; empty for an invalid or stale handle.
		[[nodiscard]] std::span<const uint8_t> bufferContents(BufferHandle buffer) const;
		// What the texture was made from (pixels not kept); null for an invalid or stale handle.
		[[nodiscard]] const TextureDesc*	texture(TextureHandle texture) const { return textureTable.find(texture); }
		[[nodiscard]] const GeometryDesc*	geometry(GeometryHandle geometry) const { return geometryTable.find(geometry); }
		[[nodiscard]] const PipelineRecord* pipeline(PipelineHandle pipeline) const { return pipelineTable.find(pipeline); }
		[[nodiscard]] Counts				live() const;
		[[nodiscard]] int					windowWidth() const { return window.first; }
		[[nodiscard]] int					windowHeight() const { return window.second; }

		// Forget what it was asked (draws, uniforms, binds, updates, counters); its objects stay.
		void clearRecord();

	  private:
		struct BufferRecord {
			BufferUsage			 usage = BufferUsage::Static;
			std::vector<uint8_t> bytes;
		};

		SlotTable<TextureHandle, TextureDesc> textureTable;
		struct TargetRecord {
			TextureHandle colour;
			bool		  stencil = false;
		};

		SlotTable<RenderTargetHandle, TargetRecord> targetTable;
		SlotTable<BufferHandle, BufferRecord>		bufferTable;
		SlotTable<GeometryHandle, GeometryDesc>		geometryTable;
		SlotTable<PipelineHandle, PipelineRecord>	pipelineTable;
		SlotTable<QueryHandle, bool>				queryTable; // written yet

		// The hooked rects among a batched draw's instances.
		std::vector<RecordedFill> fillsOf(const DrawCall& call) const;

		std::vector<RecordedDraw>		recordedDraws;
		std::vector<DrawUniforms>		uniformHistory;
		std::vector<HookUniforms>		hookHistory;
		std::vector<HookUniforms>		currentHooks; // by binding point
		std::vector<RenderTargetHandle> targetBinds;
		std::vector<TextureUpdate>		updates;
		std::vector<cedar::Color>		clearColors;
		DrawUniforms					currentUniforms;
		std::pair<int, int>				window{0, 0};
		PipelineHandle					lastForeignPipeline;
		std::vector<StencilClear>		stencilClearRecord;
		std::vector<size_t>				depthClearRecord;
		RenderTargetHandle				boundTarget;
		bool							windowStencil = true;
		bool							windowAlphaAndDepth = true;
		int								frameCount = 0;
		int								invalidationCount = 0;
		int								timestampCount = 0;
		int								pixelReadCount = 0;
		int								textureCount = 0;
		int								submissionCount = 0;
		int								foreignDrawBegins = 0;
		int								foreignDrawEnds = 0;
	};

} // namespace cedar::backend
