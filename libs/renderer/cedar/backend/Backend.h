#pragma once

// The seam between the renderer and a GPU API (docs/renderer-boundary.md). The
// front end (BatchRenderer, Primitives, RenderTarget, GPUTimer) builds plain data
// and hands it here; a backend owns every GPU object behind a handle and issues
// the calls. backend/gl/ is OpenGL 3.3 core, the only GPU backend; NullBackend
// records what it is asked and touches no GPU, for headless tests.
//
// GL-free, like every header under backend/ outside backend/gl/.

#include "cedar/Handle.h"
#include "cedar/Texture.h"
#include "cedar/graphics/Color.h"
#include "cedar/math/Types.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cedar { // NOLINT(readability-identifier-naming)

	// One batched draw, a quad (VertexLayout::Batched): base.vert builds its six vertices
	// from gl_VertexID, two triangles over the corners (0, 1, 2) and (0, 2, 3). What each
	// field holds depends on `mode` (BatchRenderer.h has the table); `radii`, `border` and
	// `shape` are raw words base.vert reads as halves, rgba8 or floats by mode. Colours
	// are premultiplied. Attributes 1, 3, 4, 5 and 8 to 12 of base.vert, per instance.
	struct BatchInstance {
		cedar::Vec2 corners[4]; // NOLINT(modernize-avoid-c-arrays): TL, TR, BR, BL, screen space, the transform applied
		cedar::Vec4 geometry;	// per mode: half size and the quad's extent, a uv rect, an arc's radii, a stroke's frame
		cedar::Vec4 clip;		// (minX, minY, maxX, maxY) in logical pixels, or zero for none
		uint32_t	radii[2];	// NOLINT(modernize-avoid-c-arrays): four halves, or a stroke's centre as two floats
		uint32_t	fills[4];	// NOLINT(modernize-avoid-c-arrays): rgba8 at each corner, in corner order
		uint32_t	border = 0; // rgba8, or a stroke's corner radius as a float
		uint32_t	shape[2];	// NOLINT(modernize-avoid-c-arrays): four halves, or a stroke's half size as two floats
		uint8_t		mode = 0;
		uint8_t		slot = 0; // which of its draw's textures it samples, 0 to kTextureSlots - 1; a rect's fill hook
		uint8_t		flags = 0;
		uint8_t		roundedClip = 0; // reserved for a rounded clip's entry, 0 for none
	};
	static_assert(sizeof(BatchInstance) == 104, "BatchInstance is the 104-byte stride of the Batched layout");

	// An instanced mesh vertex (VertexLayout::InstancedMesh), attributes 0 and 2; the
	// per-instance InstanceData (primitives/InstanceData.h) supplies 6 and 7.
	struct InstancedMeshVertex {
		cedar::Vec2	 position; // Local mesh position, transformed by the instance
		cedar::Color color;	   // Vertex color, multiplied by the instance tint
	};

} // namespace cedar

namespace cedar::backend {

	// A geometry's vertex format: Batched is a BatchInstance per quad and no index
	// buffer; InstancedMesh is InstancedMeshVertex with uint16 indices, plus an
	// InstanceData per instance.
	enum class VertexLayout : uint8_t { Batched, InstancedMesh };

	// How a buffer is written after it is made. Static: never. Dynamic: in place, the
	// write ordered after every draw already submitted, which still reads the old
	// contents (drawInstanced rewrites one instance buffer between draws and relies on
	// it). Stream: whole, once per submission; a Stream write at offset 0 starts the
	// buffer over (what it held is discarded, never waited on) at the size of the write.
	enum class BufferUsage : uint8_t { Static, Dynamic, Stream };

	// The GPU blend state a draw runs in. Every draw but a mask's partial coverage runs in
	// Alpha: premultiplied "over", (ONE, ONE_MINUS_SRC_ALPHA), which additive draws share by
	// writing alpha 0 (see BatchRenderer.h), so mixing the two never splits a draw. The rest
	// evaluate a partial-coverage mask in the target's alpha (docs/masks.md):
	//   Replace                     no blending: the source as is
	//   Max, Min                    the greater, or the lesser, of source and destination
	//   MultiplyDestinationAlpha    destination alpha times source alpha; colour kept
	//   OverByDestinationAlpha      colour: source times destination alpha plus destination
	//                               times one less it, the source straight, not premultiplied
	enum class BlendState : uint8_t { Alpha, Replace, Max, Min, MultiplyDestinationAlpha, OverByDestinationAlpha };

	// Which channels of the bound target's colour a draw writes.
	enum class ChannelWrites : uint8_t { All, None, Alpha, Colour };

	// A draw's use of the bound target's depth buffer, which a mask's partial coverage keeps a
	// group's greatest in (docs/masks.md). Off, the fixed state, neither tests nor writes;
	// GreaterOrEqual passes a fragment at or above the stored depth and writes it; Equal passes
	// one equal to it and writes nothing.
	enum class DepthState : uint8_t { Off, GreaterOrEqual, Equal };

	// The stencil test's function: a fragment passes when (reference & readMask) OP
	// (stored & readMask).
	enum class StencilFunction : uint8_t { Always, Equal };

	// What a fragment does to the stored stencil value, under the write mask.
	enum class StencilOperation : uint8_t { Keep, Zero, Replace, Invert };

	// A draw's use of the bound target's 8-bit stencil buffer, which the batch builds a
	// CSS mask in (docs/masks.md). Off (`test` false) is the fixed state. A fragment that
	// fails the depth test keeps the stored value; `pass` applies to the rest.
	struct StencilState {
		bool			 test = false;
		StencilFunction	 function = StencilFunction::Always;
		uint8_t			 reference = 0;
		uint8_t			 readMask = 0xFF;
		uint8_t			 writeMask = 0xFF;
		StencilOperation fail = StencilOperation::Keep;
		StencilOperation pass = StencilOperation::Keep;

		bool operator==(const StencilState&) const = default;
	};

	// A member of a hook's uniform block, as the generated header names it: its name as GL
	// names it ("Block.member" in a block with an instance name), its GLSL type, its std140
	// offset, and its size in bytes (an array's elements at their std140 stride). A C++
	// struct mirroring the block static_asserts each member's offsetof and sizeof against these.
	struct HookUniformMember {
		const char* name = nullptr;
		const char* type = nullptr;
		uint32_t	offset = 0;
		uint32_t	size = 0;
	};

	// A hook's uniform block in an assembled base shader (docs/shader-hooks.md), as the
	// header cedar_base_shader() generates names it: the hook (its file name before
	// .vert.glsl or .frag.glsl), the block's name in the GLSL, the binding point the build gave it (1
	// up; 0 is DrawUniforms'), its std140 size in bytes, padded to 16, and its members in
	// offset order.
	struct HookUniformBlock {
		const char*						   hook = nullptr;
		const char*						   block = nullptr;
		uint32_t						   binding = 0;
		uint32_t						   size = 0;
		std::span<const HookUniformMember> members;
	};

	// A fill hook in an assembled base shader (docs/shader-hooks.md, "Fill hooks"), as the
	// header cedar_base_shader() generates names it: the hook (its file name before
	// .frag.glsl) and the index the build gave it, 1 up in file-name order, which a rect
	// names it by in its instance's texture-slot byte.
	struct FillHook {
		const char* hook = nullptr;
		uint32_t	index = 0;
	};

	// A pipeline's GLSL source, one text per stage, the hooks' uniform blocks its stages
	// declare, and its fill hooks. The base shader's is the generated <namespace>::source()
	// of cedar_base_shader().
	struct ShaderSource {
		const char*						  vertex = nullptr;
		const char*						  fragment = nullptr;
		std::span<const HookUniformBlock> hookBlocks;
		std::span<const FillHook>		  fillHooks;
	};

	// Buffers to draw from in `layout`: for Batched, `vertices` holds the BatchInstances;
	// for InstancedMesh, `vertices`, `indices` and `instances` all.
	struct GeometryDesc {
		VertexLayout layout = VertexLayout::Batched;
		BufferHandle vertices;
		BufferHandle indices;
		BufferHandle instances;
	};

	// How many textures one draw binds: base.frag's u_textures, one a texture unit.
	constexpr size_t kTextureSlots = 8;

	// One draw. Batched: `instanceCount` quads from `firstInstance`. InstancedMesh:
	// `indexCount` indices from `indexOffset` (counted in indices), triangles,
	// `instanceCount` times. `textures[i]` is bound to unit i, which u_textures[i]
	// samples; an invalid one binds nothing.
	struct DrawCall {
		PipelineHandle							 pipeline;
		GeometryHandle							 geometry;
		BlendState								 blend = BlendState::Alpha;
		StencilState							 stencil{};
		ChannelWrites							 writes = ChannelWrites::All; // None writes the stencil and depth alone
		DepthState								 depth = DepthState::Off;
		std::array<TextureHandle, kTextureSlots> textures{};
		uint32_t								 indexOffset = 0;
		uint32_t								 indexCount = 0;
		uint32_t								 firstInstance = 0;
		uint32_t								 instanceCount = 0;
	};

	// The uniform block's name in the shaders.
	constexpr const char* kDrawUniformsBlock = "DrawUniforms";

	// The per-draw uniforms: the std140 block DrawUniforms in
	// shaders/includes/uniforms.glsl, member for member, padded to 208 bytes. In this
	// order std140 puts no padding between members (mat4 on 16 bytes, vec2 on 8, scalars
	// on 4); the offsets are asserted below and against the linked program in
	// GLBackend.test.cpp. Change the two together.
	struct DrawUniforms {
		cedar::Mat4 projection{1.0F};
		cedar::Mat4 transform{1.0F};
		cedar::Vec2 cameraPosition{0.0F, 0.0F}; // world position at the viewport's centre
		cedar::Vec2 viewportSize{0.0F, 0.0F};	// logical pixels, for the world-space modes
		float		cameraZoom = 0.0F;
		float		pixelsPerMeter = 0.0F;
		float		bakedAlpha = 1.0F;	   // multiplies instanced and baked draws
		float		viewportHeight = 0.0F; // framebuffer pixels, for the clip test's y flip
		float		pixelRatio = 0.0F;	   // framebuffer pixels per logical pixel
		int32_t		instanced = 0;		   // 0 batched, 1 instanced, 2 baked world space, 3 baked and upright
		// A partial-coverage mask's value as depth: with a span, a vertex's depth is base plus
		// its colour's alpha times span; with none, every vertex is at depth 0 in clip space.
		cedar::Vec2 coverageDepth{0.0F, 0.0F}; // (base, span), window depth
		cedar::Vec2 cameraTurn{1.0F, 0.0F};	   // the turn about cameraPosition, (cos, sin)
		cedar::Vec2 cameraBend{0.0F, 0.0F};	   // the camera's second-order term, per world unit
		int32_t		straightOutput = 0;		   // 1: the fragment's colour leaves straight, not premultiplied
		float		padding[3] = {};		   // NOLINT(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays)
	};
	static_assert(offsetof(DrawUniforms, projection) == 0);
	static_assert(offsetof(DrawUniforms, transform) == 64);
	static_assert(offsetof(DrawUniforms, cameraPosition) == 128);
	static_assert(offsetof(DrawUniforms, viewportSize) == 136);
	static_assert(offsetof(DrawUniforms, cameraZoom) == 144);
	static_assert(offsetof(DrawUniforms, pixelsPerMeter) == 148);
	static_assert(offsetof(DrawUniforms, bakedAlpha) == 152);
	static_assert(offsetof(DrawUniforms, viewportHeight) == 156);
	static_assert(offsetof(DrawUniforms, pixelRatio) == 160);
	static_assert(offsetof(DrawUniforms, instanced) == 164);
	static_assert(offsetof(DrawUniforms, coverageDepth) == 168);
	static_assert(offsetof(DrawUniforms, cameraTurn) == 176);
	static_assert(offsetof(DrawUniforms, cameraBend) == 184);
	static_assert(offsetof(DrawUniforms, straightOutput) == 192);
	static_assert(sizeof(DrawUniforms) == 208);

	// One per GPU context. Every handle it returns is invalid when the object could
	// not be made (logged), and every call taking a stale or invalid handle does
	// nothing.
	//
	// State: depth test, culling, scissor and stencil test are off and every colour
	// channel, stencil bit and the depth buffer are written, with the stencil function and
	// operations, depth function and depth clear value at GL's defaults (always, keep, less,
	// 1), fixed state set at creation,
	// beginFrame() and invalidateState(). A draw's stencil state, depth state and channel
	// writes are set by draw(), which puts the fixed state back, and the blend equation to
	// add with Alpha's factors, before it returns, so none outlives its submission;
	// clearDepth() puts the clear value back too.
	// Bindings (pipeline, geometry, texture, blend) are made by each draw() and assumed
	// to survive nothing outside it, because a game's own GPU code runs between the renderer's submissions. The
	// one exception is the uniforms: setUniforms() binds them to uniform binding point
	// 0 and setHookUniforms() the hooks' blocks to points 1 up, which are the
	// renderer's, and draws read them there, so a game's GL that binds a uniform buffer
	// to one of those points calls invalidateState() before the renderer draws.
	class Backend {
	  public:
		Backend() = default;
		virtual ~Backend() = default;

		Backend(const Backend&) = delete;
		Backend& operator=(const Backend&) = delete;
		Backend(Backend&&) = delete;
		Backend& operator=(Backend&&) = delete;

		// --- Frame and state ---

		virtual void beginFrame() = 0;
		virtual void endFrame() = 0;

		// The window's framebuffer size in pixels: the viewport setRenderTarget({})
		// restores and the size readPixels({}) reads.
		virtual void setWindowSize(int width, int height) = 0;

		// Clear the bound target's colour to `color` exactly (the caller premultiplies).
		virtual void clear(const cedar::Color& color) = 0;

		// Zero the stencil bits in `bits` across the bound target, leaving the others; nothing
		// on a target with no stencil buffer.
		virtual void clearStencil(uint8_t bits) = 0;

		// Whether the bound target has an 8-bit stencil buffer: the window when it was made
		// with one, a render target when it was made with ColourAndStencil.
		[[nodiscard]] virtual bool hasStencil() const = 0;

		// Set the depth buffer to 0 across the bound target; nothing on a target with none.
		virtual void clearDepth() = 0;

		// Whether the bound target has 8 bits of alpha and 24 of depth, which a mask's partial
		// coverage is evaluated in: the window when it was made with them, a render target when
		// its colour carries alpha and it was made with ColourAndStencil.
		[[nodiscard]] virtual bool hasAlphaAndDepth() const = 0;

		// GPU code outside the renderer changed the fixed state or a uniform binding point
		// the renderer's blocks read; set both again.
		virtual void invalidateState() = 0;

		// --- Textures ---

		virtual TextureHandle createTexture(const TextureDesc& desc) = 0;
		// Replace the rectangle with `pixels` in the texture's format; a rectangle
		// outside the texture is refused.
		virtual void updateTexture(TextureHandle texture, int x, int y, int width, int height, const void* pixels) = 0;
		virtual void destroyTexture(TextureHandle texture) = 0;
		// Whether `texture` is in the table: false for an invalid or stale handle.
		[[nodiscard]] virtual bool hasTexture(TextureHandle texture) const = 0;

		// --- Render targets ---

		// A target drawing into `colour`, which stays the caller's to destroy (after the
		// target), with an 8-bit stencil buffer of its own when `stencil`.
		virtual RenderTargetHandle createRenderTarget(TextureHandle colour, bool stencil) = 0;
		// Bind `target`, {} for the window, with a viewport over all of it.
		virtual void setRenderTarget(RenderTargetHandle target) = 0;
		// The target's colour ({} the window's) as RGBA8, bottom row first, into
		// `rgba`, which holds width * height * 4 bytes or nothing is read. Synchronous
		// by design: it waits for the GPU. The bound target stays bound.
		virtual void readPixels(RenderTargetHandle target, std::span<uint8_t> rgba) = 0;
		virtual void destroyRenderTarget(RenderTargetHandle target) = 0;

		// --- Buffers and geometry ---

		// `bytes` of storage, filled from `data` when it is given.
		virtual BufferHandle createBuffer(BufferUsage usage, size_t bytes, const void* data) = 0;
		// Write `bytes` of `data` at `offset`; see BufferUsage for Stream. Any other
		// write must fit the buffer.
		virtual void updateBuffer(BufferHandle buffer, size_t offset, size_t bytes, const void* data) = 0;
		virtual void destroyBuffer(BufferHandle buffer) = 0;

		// Destroy a geometry before its buffers.
		virtual GeometryHandle createGeometry(const GeometryDesc& desc) = 0;
		virtual void		   destroyGeometry(GeometryHandle geometry) = 0;

		// --- Pipelines and drawing ---

		// The program compiled and linked from `source`'s text: its DrawUniforms block
		// bound to the buffer setUniforms() writes, each hook block to its binding point
		// (zeroed until the first setHookUniforms() there), and u_textures[i] to unit i. A hook
		// block the linked program has inactive is logged and skipped, and writes to its
		// point are ignored. Invalid, logged, when the program does not build or a block's
		// size or a member's offset is not what the C++ side has; then it makes nothing for
		// its hook blocks. The base shader is the only one.
		virtual PipelineHandle createPipeline(const ShaderSource& source) = 0;
		virtual void		   destroyPipeline(PipelineHandle pipeline) = 0;

		// The uniforms every draw reads from here on, until the next call. A draw still
		// in flight keeps the values it was given: new values take fresh storage, and a
		// repeat of the last values reuses theirs.
		virtual void setUniforms(const DrawUniforms& uniforms) = 0;

		// A hook block's contents for every draw from here on, until the next call for
		// the same binding point, as setUniforms() is for DrawUniforms: a draw already
		// submitted keeps its own. `bytes` is the block's std140 contents, its size
		// exactly; a binding point no pipeline declared, or another size, is logged and
		// ignored.
		virtual void setHookUniforms(uint32_t binding, std::span<const std::byte> bytes) = 0;

		// One submission, in order: bindings change only where consecutive calls
		// differ, and nothing bound is left behind but the pipeline and the uniforms on
		// their points (and, on GL, the generic buffer bindings its writes used).
		virtual void draw(std::span<const DrawCall> calls) = 0;

		// Bind `pipeline` in `blend` for draws the caller issues itself, from its own
		// vertex arrays, until endForeignDraws(): worldsim's baked chunk meshes under
		// the base shader (docs/renderer-boundary.md, question 2). setUniforms()
		// between those draws applies from the next one.
		virtual void beginForeignDraws(PipelineHandle pipeline, BlendState blend) = 0;
		virtual void endForeignDraws() = 0;

		// --- Timestamp queries ---

		virtual QueryHandle createTimestampQuery() = 0;
		// The GPU's clock once every command before this one has run.
		virtual void	 writeTimestamp(QueryHandle query) = 0;
		virtual bool	 timestampReady(QueryHandle query) = 0;
		virtual uint64_t timestampNs(QueryHandle query) = 0; // waits for the GPU unless timestampReady()
		virtual void	 destroyTimestampQuery(QueryHandle query) = 0;
	};

	// The backend Primitives::init() was given; null before init() and after
	// shutdown(). The renderer's own objects (RenderTarget, GPUTimer) reach it here.
	Backend* active();

} // namespace cedar::backend
