#pragma once

// Primitive Rendering API - Unified 2D drawing interface.
//
// This API provides immediate-mode drawing functions used by:
// - Game world rendering (tiles, entities)
// - World-space UI (health bars, tooltips)
// - Custom UI components
//
// Implementation uses batching to minimize draw calls while maintaining a simple API.
// Uses C++20 designated initializers (.Args{} pattern) for clean, readable code.

#include "cedar/Handle.h"
#include "cedar/Texture.h"
#include "cedar/backend/Backend.h"
#include "cedar/font/FontRenderer.h"
#include "cedar/graphics/Color.h"
#include "cedar/graphics/PrimitiveStyles.h"
#include "cedar/graphics/Rect.h"
#include "cedar/math/Types.h"
#include "cedar/primitives/FontFamily.h"
#include "cedar/primitives/InstanceData.h"
#include "cedar/primitives/MaskImage.h"
#include "cedar/primitives/WorldCamera.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <glm/vec4.hpp>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cedar {
	struct TessellatedMesh;
}

namespace cedar { // NOLINT(readability-identifier-naming)

	// Forward declarations
	class CoordinateSystem;

	namespace Primitives { // NOLINT(readability-identifier-naming)

		// --- Initialization ---

		// Start the renderer on `backend`, which it owns from here until shutdown():
		// backend::gl::GLBackend::create() on the GL context the platform made, or a
		// backend::NullBackend for tests that run without a GPU. It draws with
		// `baseShader`, the base shader cedar_base_shader() assembled for the consumer
		// and its hooks (the generated <namespace>::source(), docs/shader-hooks.md),
		// which needs to outlive only this call. Every call before init() or after
		// shutdown() does nothing.
		void init(std::unique_ptr<backend::Backend> backend, const backend::ShaderSource& baseShader);
		void shutdown();

		// Set the coordinate system (must be called after Init)
		void setCoordinateSystem(CoordinateSystem* coordSystem);

		// Get viewport dimensions in logical pixels.
		//
		// Returns window size in logical (DPI-independent) coordinates, suitable for
		// UI layout and mouse coordinate conversion. On Retina displays, this returns
		// half the framebuffer dimensions; on standard displays, it matches getViewport().
		//
		// Use this instead of getViewport() when you need dimensions that match GLFW's
		// window coordinates (what mouse events report, what UI layout uses).
		void getLogicalViewport(int& width, int& height);

		// Set the font renderer for text rendering.
		//
		// This function stores a FontRenderer instance that Text shapes can retrieve
		// and use for rendering. The application owns the instance and its lifetime.
		//
		// Should be called during application initialization if text rendering is needed.
		// Pass nullptr to disable text rendering.
		//
		// Example:
		//   auto fontRenderer = std::make_unique<cedar::FontRenderer>();
		//   if (fontRenderer->Initialize(atlasSources, kBodyFont)) {
		//       cedar::Primitives::setFontRenderer(fontRenderer.get());
		//   }
		void setFontRenderer(FontRenderer* fontRenderer);

		// Get the current font renderer instance.
		//
		// Returns the FontRenderer previously set via SetFontRenderer(), or nullptr
		// if no font renderer has been configured. Used internally by Text shapes
		// to access font rendering capabilities.
		//
		// Returns: Pointer to FontRenderer, or nullptr if not set
		FontRenderer* getFontRenderer();

		// Set the default font atlas for text rendering.
		//
		// This configures the batch with the MSDF font atlas, and its distance range,
		// that a glyph quad without an atlas of its own samples. FontRenderer's quads
		// carry theirs, so this serves quads a caller builds by hand. Must be called
		// after init() and before rendering any text.
		//
		// Parameters:
		//   - atlas: the MSDF font atlas, from FontRenderer::getAtlasTexture()
		//   - pixelRange: Distance field pixel range (default 4.0, from atlas generation)
		void setFontAtlas(TextureHandle atlas, float pixelRange = 4.0F);

		// Set the tile atlas texture and UV rects per surface index.
		// Consumed by the engine tile pass (ChunkRenderer), not the batch renderer.
		void setTileAtlas(TextureHandle atlas, const std::vector<glm::vec4>& rects);

		// Tile atlas accessors for the tile render pass
		TextureHandle				  getTileAtlasTexture();
		const std::vector<glm::vec4>& getTileAtlasRects();

		// --- Textures ---
		//
		// Every texture the renderer samples lives in its texture table, owned by a
		// Texture (Texture.h) and keyed by the TextureHandle draws carry. A freed
		// handle is stale: later calls with it do nothing, and a draw that samples it
		// draws nothing (warned once).

		// A new texture from `desc`, uploaded from desc.pixels when given; invalid,
		// with an error logged, if it could not be made.
		Texture createTexture(const TextureDesc& desc);

		// Replace a rectangle of the texture with `pixels`, in the texture's format.
		void updateTexture(TextureHandle handle, int x, int y, int width, int height, const void* pixels);

		// --- Frame Lifecycle ---

		// Clear the bound colour target to one colour, straight alpha like every colour
		// at this API; the target stores it premultiplied.
		void clear(const cedar::Color& color);

		// The backbuffer as RGBA8, bottom row first as GL reads it, at the size the
		// last setViewport() with no RenderTarget open recorded. Its colour is
		// premultiplied by its alpha, as everything the renderer draws and clears is.
		// `width` and `height` are set first; the pixels are read only when `rgba`
		// holds width * height * 4 bytes, so a call with an empty span sizes the buffer
		// for the next one. Synchronous by design: it waits for the GPU.
		void readBackbuffer(std::span<uint8_t> rgba, int& width, int& height);

		// A batch: beginFrame() clears what is pending and the clip and transform stacks,
		// endFrame() flushes. A frame may hold several (an offscreen pass inside the
		// app's frame), so the frame's statistics and GPU time start apart from them, at
		// beginFrameStats(), which the app calls once a frame.
		void beginFrame();
		void endFrame(); // Flushes all batches
		void beginFrameStats();

		// GPU code outside the renderer left depth test, culling or scissor on, or bound
		// a uniform buffer to binding point 0, which is the renderer's: set the fixed
		// state again (all three off) and rebind the renderer's uniforms before it draws.
		// Other bindings need no call; every flush makes its own, since a game's GL runs
		// between flushes.
		void invalidateState();

		// Draw-order barrier without a flush: every draw from here sorts after every
		// draw before it, whatever their keys, so two passes (a covered scene and
		// the one over it, the scenes and a debug layer) keep their key spaces apart
		// and the later pass paints on top. It costs no draw call: the batch sorts on
		// the barrier count ahead of the key. The app sets one before each stacked
		// scene and each debug layer renders.
		void sortBarrier();

		// Flush pending batched primitives now: upload them and submit their draw
		// calls. GPU work of a caller's own that must land over what was drawn so
		// far needs it; for draw order alone, sortBarrier() is enough.
		void flush();

		// Size of the bound target in pixels: the projection for batched drawing.
		// With no RenderTarget open it also refreshes the backbuffer size the renderer
		// remembers (what RenderTarget::end() restores and readBackbuffer() reports):
		// the coordinate system's framebuffer size when one is set, else width x height.
		// The platform layer calls it with the framebuffer size whenever that changes.
		void setViewport(int width, int height);

		// Get current viewport dimensions
		void getViewport(int& width, int& height);

		// --- Coordinate System Helpers ---

		// Get screen-space projection matrix (requires SetCoordinateSystem)
		cedar::Mat4 getScreenSpaceProjection();

		// Get world-space projection matrix (requires SetCoordinateSystem)
		cedar::Mat4 getWorldSpaceProjection();

		// Percentage-based layout helpers (requires SetCoordinateSystem)
		float		PercentWidth(float percent);
		float		PercentHeight(float percent);
		cedar::Vec2 PercentSize(float widthPercent, float heightPercent);
		cedar::Vec2 PercentPosition(float xPercent, float yPercent);

		// --- Drawing Functions ---
		//
		// Every draw takes a `key`, its draw order: between sortBarrier() calls a draw
		// paints over every draw with a lower key, and over the draws before it with
		// the same key. Keys are whole numbers, so a draw that must land between two
		// keys goes after the first at its key, or the caller spreads its keys.

		// How a draw combines with what is under it. Colours are straight alpha at
		// this API; the shader premultiplies, and every mode blends premultiplied.
		//   Alpha     "over": the colour covers the destination by its alpha.
		//   Additive  the colour, times its alpha, is added to the destination, which
		//             keeps its own alpha. Glows, particles, bloom compositing.
		// Both draw in one GL blend state (additive zeroes the output alpha), so mixing
		// them never splits a draw, and the mode never changes draw order.
		enum class BlendMode : uint8_t { Alpha, Additive };

		// A rect's surface from a fill hook (docs/shader-hooks.md, "Fill hooks"): the generated
		// k<Name>Fill constant of a hook in the base shader init() was given, and the twelve bytes
		// it reads as its params.
		struct Fill {
			const backend::FillHook* hook = nullptr; // none: the style's flat fill
			std::array<uint32_t, 3>	 params{};		 // the hook's, packed as it reads them
		};

		// Arguments for DrawRect
		struct RectArgs {
			cedar::Rect				   bounds;
			cedar::RectStyle		   style;
			Fill					   fill{};
			std::span<const MaskLayer> mask;		 // CSS mask, top layer first; empty is none (docs/masks.md)
			const char*				   id = nullptr; // Optional: for inspection/debugging
			int32_t					   key = 0;
			BlendMode				   blend = BlendMode::Alpha;
		};

		// Arguments for DrawLine
		struct LineArgs {
			cedar::Vec2		 start;
			cedar::Vec2		 end;
			cedar::LineStyle style;
			const char*		 id = nullptr;
			int32_t			 key = 0;
			BlendMode		 blend = BlendMode::Alpha;
		};

		// Arguments for DrawTriangles
		struct TrianglesArgs {
			const cedar::Vec2*	vertices = nullptr; // Vertex positions (array)
			const uint16_t*		indices = nullptr;	// Triangle indices (array)
			size_t				vertexCount = 0;	// Number of vertices
			size_t				indexCount = 0;		// Number of indices (triangles * 3)
			cedar::Color		color;				// Fill color (used if colors == nullptr)
			const cedar::Color* colors = nullptr;	// Optional: per-vertex colors (array, same size as vertices)
			const char*			id = nullptr;		// Optional: for inspection/debugging
			int32_t				key = 0;
			BlendMode			blend = BlendMode::Alpha;
			bool				antiAlias = false; // Optional: feather the mesh's boundary
		};

		// Draw a rectangle with optional fill and border. With `fill.hook`, the hook gives the
		// fill's colour at each pixel from style.fill and the params, under the same corners,
		// border and clip. A hooked rect has one fill colour, so a gradient on one is logged once
		// per id and the hook drawn over style.fill; a hook the base shader doesn't have is
		// logged once per id and the rect drawn as if it named none.
		//
		// With a `mask`, the rect and its shadow show where the composited mask covers, as much as
		// it covers (docs/masks.md). The layers are read during the call. A masked rect draws only
		// into the window, or a RenderTarget made with ColourAndStencil, and under a content layer
		// only into the window or such a RenderTarget whose format has alpha (not Rgb8); elsewhere
		// it draws nothing, logged once, and so does one whose mask cedar does not evaluate.
		void drawRect(const RectArgs& args);

		// Draw a line: a rotated quad as two flat triangles, aliased, or with style.dash
		// drawPolyline's stroke of the two points, butt-ended and anti-aliased, cut by the dash.
		void drawLine(const LineArgs& args);

		// Draw triangles from a mesh (for vector graphics tessellation). Aliased unless
		// `antiAlias`: then a ring one device pixel wide runs outside the mesh's
		// boundary, each boundary vertex's colour fading to transparent across it, as
		// drawPolygon's fill has. The boundary is found per call from the indices, which
		// costs, so leave it off for large per-frame batches; a mesh whose boundary
		// doesn't close into loops, or pinches (one vertex starting two boundary edges),
		// draws aliased.
		void drawTriangles(const TrianglesArgs& args);

		// Arguments for DrawCircle
		struct CircleArgs {
			cedar::Vec2		   center;
			float			   radius;
			cedar::CircleStyle style;
			const char*		   id = nullptr;
			int32_t			   key = 0;
			BlendMode		   blend = BlendMode::Alpha;
		};

		// Draw a circle with optional fill and border, each one quad in drawArc's SDF mode
		// and anti-aliased like it: the fill a disk, the border a ring drawn over it at the
		// same key. Each edge ramps over a device pixel either side, so a circle a pixel or two
		// across carries more ink than its area: 1.8 times at a radius of half a device pixel,
		// 1.2 at one.
		//
		// Parameters:
		//   - center: Circle center position in current coordinate space
		//   - radius: Circle radius in pixels; zero or less draws nothing
		//   - style.fill: Fill color (set alpha to 0 to disable fill)
		//   - style.border: Optional border; `position` puts its width inside the radius,
		//     centred on it (the default) or outside it, and `cornerRadius` is unused
		//   - style.shadow: Optional shadow behind it at the same key, a rect's shadow quad
		//     with the circle's radius at every corner, so it blurs exactly as a rect's does
		//   - id: Optional debug identifier
		void drawCircle(const CircleArgs& args);

		// How an open polyline's two ends finish: flat at the end point, a half disk
		// around it, or a half square past it.
		enum class LineCap : uint8_t { Butt, Round, Square };

		// How two segments meet. Round puts a disk on the joint. Miter runs the outer
		// edges on to their meeting point for a turn of up to a right angle and rounds
		// sharper turns (a miter limit of sqrt 2, rounding where SVG bevels).
		enum class LineJoin : uint8_t { Round, Miter };

		// Arguments for DrawPolygon
		struct PolygonArgs {
			std::span<const cedar::Vec2> vertices; // One closed outline, in order; the last point joins the first
			cedar::PolygonStyle			 style;
			const char*					 id = nullptr;
			int32_t						 key = 0;
			BlendMode					 blend = BlendMode::Alpha;
		};

		// Draw a filled polygon, convex or not, self-crossing filled by the nonzero
		// rule. The outline is tessellated once per distinct vertex list and cached,
		// with its boundary, so a silhouette drawn every frame under PushTransform costs
		// one tessellation. The fill is anti-aliased by a ring one device pixel wide
		// outside its boundary, the fill colour fading to transparent across it, so it
		// covers its area plus about half a pixel along its edge. Two opaque polygons
		// that share an edge show no seam; two translucent ones show a band about a pixel
		// wide along it, denser than either, where each one's ring lies over the other's
		// fill. A fill whose boundary doesn't close into loops, as where the outline
		// touches itself at a point, is drawn aliased, and a debug log says so once.
		//
		// A border is drawPolyline's stroke, closed and mitered (strokeOutline), so its
		// pieces overlap where drawPolyline's do. Its outer edge runs its width outside the
		// outline and its inner edge a pixel inside, over the fill's edge, so no background
		// shows between them. A notch is mitered into its corner, except beside an edge
		// too short for its cut, where it is round with a flat piece into the corner. A dashed
		// border's pattern runs round its centre line, fitted to a whole number of periods; the
		// flat piece in a sharp notch stays solid.
		//
		// A shadow is drawn first, behind both at the same key: the fill's mesh again in the
		// shadow's colour, moved by its offset, its outline grown by its spread first
		// (offsetOutline, tessellated and cached as an outline of its own), and its feather ring
		// as wide as its blur, so it is solid to that outline and fades linearly to nothing
		// `blur` past it. The ring is the fill's one-pixel ring widened, so it costs what the
		// fill does; at a notch beside an edge shorter than about the blur the ring folds over
		// itself and shows a darker sliver.
		void drawPolygon(const PolygonArgs& args);

		// Arguments for DrawPolyline
		struct PolylineArgs {
			std::span<const cedar::Vec2> points;
			float						 width = 1.0F;
			cedar::Color				 color = cedar::Color::white();
			LineCap						 cap = LineCap::Butt;
			LineJoin					 join = LineJoin::Round;
			bool						 closed = false; // Join the last point back to the first, uncapped; two points stay an open segment
			std::optional<cedar::DashPattern> dash;		 // Along the line, each dash capped by its own cap
			const char*						  id = nullptr;
			int32_t							  key = 0;
			BlendMode						  blend = BlendMode::Alpha;
		};

		// Draw a stroked polyline, anti-aliased: a convex SDF piece per segment, cut
		// along each joint's bisector so neighbouring pieces share the cut and every
		// pixel belongs to one of them, round joins and caps exact. A translucent or
		// additive stroke covers each pixel once, except where the line crosses itself,
		// where a segment is too short for the cuts its sharp joints need, and at a turn
		// within about 8.6 degrees of a hairpin: there pieces overlap. Points within a
		// quarter of a device pixel of the line drawn without them are dropped first, so
		// sub-pixel noise in the input (a hand's jitter, integer mouse samples) leaves no
		// short segments behind; noise larger than that still can. A closed line keeps
		// three points or more, and an end segment turns its cap by no more than that.
		//
		// A dash pattern is measured along the line's centre, each piece carrying where it
		// lies, and cut per pixel in the shader, so a dashed line is as many quads as a
		// solid one. A dash that crosses a joint bends round it; at a joint's outer corner
		// the two pieces each measure from their own segment, so a dash's end there can sit
		// a fraction of the stroke's width off where the other piece puts it.
		void drawPolyline(const PolylineArgs& args);

		// Arguments for DrawArc. Angles are radians from +x, and a positive sweep turns
		// the way atan2(y, x) does in screen space: clockwise on screen, since y points
		// down. A negative sweep runs the other way from startAngle; a sweep of 2 pi or
		// more is the full ring. innerRadius 0 makes a pie slice or a disk.
		struct ArcArgs {
			cedar::Vec2	 center;
			float		 innerRadius = 0.0F;
			float		 outerRadius = 0.0F;
			float		 startAngle = 0.0F;
			float		 sweep = 2.0F * std::numbers::pi_v<float>;
			cedar::Color color = cedar::Color::white();
			const char*	 id = nullptr;
			int32_t		 key = 0;
			BlendMode	 blend = BlendMode::Alpha;
		};

		// Draw a ring, arc or pie: one quad, its shape a signed distance field in the
		// shader, anti-aliased like the rounded rectangle, with straight radial ends.
		void drawArc(const ArcArgs& args);

		// Arguments for DrawImage. `uvMin` maps to the top-left of `bounds` and `uvMax`
		// to the bottom-right, v counting texture rows from row 0. A texture uploaded
		// through createTexture (first row at row 0) draws upright with the defaults; a
		// RenderTarget's texture holds its bottom row at row 0, so draw it upright with
		// uvMin {0, 1} and uvMax {1, 0}.
		struct ImageArgs {
			TextureHandle texture;
			cedar::Rect	  bounds;
			cedar::Vec2	  uvMin{0.0F, 0.0F};
			cedar::Vec2	  uvMax{1.0F, 1.0F};
			cedar::Color  tint = cedar::Color::white(); // Multiplies the texel; its alpha is the opacity
			const char*	  id = nullptr;
			int32_t		  key = 0;
			BlendMode	  blend = BlendMode::Alpha;
		};

		// Draw a texture into a rectangle, sampled linearly or nearest as the texture
		// was made. Texels are taken as premultiplied alpha, which a RenderTarget's
		// output already is; upload straight-alpha pixels premultiplied. Images batch
		// with everything else; a draw call binds eight textures, and splits only for a ninth.
		void drawImage(const ImageArgs& args);

		// Arguments for DrawText
		struct TextArgs {
			std::string	 text;
			cedar::Vec2	 position;									   // Top-left position
			float		 scale = 1.0F;								   // Text scale (1.0F = 16px base size)
			cedar::Color color = cedar::Color(1.0F, 1.0F, 1.0F, 1.0F); // RGBA
			FontFamily	 font = FontFamily::Default;				   // Atlas to render with (the game's default)
			// CSS text-shadow, with a spread: the string drawn behind itself by drawGlyphShadow, at the
			// same key. With no offset, a spread and a blur, it is a halo.
			std::optional<cedar::BoxShadow> shadow;
			// CSS text-align / vertical alignment. When boxWidth/boxHeight > 0, the
			// text is aligned within [position, position+box]; otherwise drawn at
			// position (the box-less default matches plain top-left placement).
			cedar::HorizontalAlign hAlign = cedar::HorizontalAlign::Left;
			cedar::VerticalAlign   vAlign = cedar::VerticalAlign::Top;
			float				   boxWidth = 0.0F;	 // align box width (px); 0 = no horizontal box
			float				   boxHeight = 0.0F; // align box height (px); 0 = no vertical box
			// CSS letter-spacing: extra px inserted between glyphs (not after last).
			float letterSpacing = 0.0F;
			// CSS text-transform applied to the string at draw time.
			cedar::TextTransform transform = cedar::TextTransform::None;
			const char*			 id = nullptr;
			int32_t				 key = 0;
			BlendMode			 blend = BlendMode::Alpha;
		};

		// Draw text using the font renderer, batched with shapes in key order.
		//
		// IMPORTANT: Requires SetFontRenderer() to be called during initialization.
		//
		// Parameters:
		//   - text: String to render
		//   - position: Top-left position in current coordinate space
		//   - scale: Text size scale (1.0F = 16px base font size)
		//   - color: RGBA text color
		void drawText(const TextArgs& args);

		// Batch glyph quads a caller laid out itself (FontRenderer::generateGlyphQuads
		// and friends), each in its own colour, sampling the atlas it carries at that
		// atlas's distance range, so one call can hold several families, at `key`.
		void drawGlyphs(const FontRenderer::GlyphQuad* quads, size_t count, int32_t key = 0, BlendMode blend = BlendMode::Alpha);

		// Batch the shadow of glyph quads: each moved by shadow.offset, in shadow.color, its outline
		// grown by shadow.spread px and softened over shadow.blur px either side, in the text mode
		// with the glyphs, so a shadow or halo is its glyphs' quads again and no extra pass. Draw it
		// before the glyphs at their key. The distance field ends half its atlas's distanceRange (in
		// texels) past the outline, scaled to the screen, and a spread and blur that reach further
		// are scaled down to end there: an atlas of 32 texels to the em at a range of 4 holds a halo
		// of one pixel round 16 px text, so a game that wants wider ones generates a wider range.
		void drawGlyphShadow(
			const FontRenderer::GlyphQuad* quads,
			size_t						   count,
			const cedar::BoxShadow&		   shadow,
			int32_t						   key = 0,
			BlendMode					   blend = BlendMode::Alpha
		);

		// --- World-Space Instancing ---

		// Upload a tessellated mesh once for drawInstanced(); the handle releases the
		// GPU buffers when destroyed or passed to releaseInstancedMesh().
		InstancedMeshHandle uploadInstancedMesh(const cedar::TessellatedMesh& mesh, uint32_t maxInstances = 10000);
		void				releaseInstancedMesh(InstancedMeshHandle& handle);

		// Part of an uploaded mesh's index buffer: `count` indices from `first`, both
		// counted in indices (not triangles, and not drawInstanced's instance count),
		// each a multiple of 3. The default is every index.
		struct IndexRange {
			static constexpr uint32_t kToEnd = UINT32_MAX; // every index from `first` on

			uint32_t first = 0;
			uint32_t count = kToEnd;
		};

		// Draw `count` instances of an uploaded mesh immediately (not batched), with
		// the per-instance transforms applied on the GPU under `camera` and the base
		// shader's hooks run on every vertex (setHookUniforms below). Each instance
		// draws the `indices` range of the mesh's index buffer, all of it by default.
		// An empty range draws nothing and counts no draw. A range reaching past the
		// mesh's indices, or not of whole triangles, draws nothing, logged the first
		// time.
		void drawInstanced(
			const InstancedMeshHandle& handle,
			const InstanceData*		   instances,
			uint32_t				   count,
			const WorldCamera&		   camera,
			IndexRange				   indices = {}
		);

		// Alpha multiplied into instanced and baked draws (u_bakedAlpha); 1 is opaque.
		void setBakedAlpha(float alpha);

		// Fill a hook's uniform block (docs/shader-hooks.md) for the draws issued from here
		// on, a vertex hook's instanced draws or a fill hook's rects; a draw already issued
		// keeps the values it was given, so a fill hook's block flushes the batch first when a
		// pending rect names that hook. `bytes` is the block's std140 contents, the block's
		// size exactly: a C++ struct laid out like the GLSL, through std::as_bytes. `block` is
		// the constant the generated header has for it, `hook` the hook's name (its file name
		// before .vert.glsl or .frag.glsl). A block the base shader init() was given does not
		// have, or the wrong size, is logged and ignored. Every block starts zeroed, which a
		// hook takes as off.
		void setHookUniforms(const backend::HookUniformBlock& block, std::span<const std::byte> bytes);
		void setHookUniforms(std::string_view hook, std::span<const std::byte> bytes);

		// Bracket a caller's own world-space mesh draws: the base shader in its baked
		// mode with `camera` and the projection from the setViewport() size, blending
		// on and depth and culling off, as the batch itself draws. Flush pending
		// batched geometry first if draw order matters. setBakedAlpha() may be called
		// between draws; endBakedPass() restores it to 1. `vertices` says whether they stand
		// on base points of their own (WorldCamera.h).
		void beginBakedPass(const WorldCamera& camera, BakedVertices vertices = BakedVertices::Flat);
		void endBakedPass();

		// --- State Management ---

		// Clip what is drawn from here to `bounds`, in the space of the current
		// transform, intersected with the clip it is pushed in. The clip is mapped to
		// the screen once, at the push, as the bounds of its four corners: exact under
		// translation and axis-aligned scale, a box around it under a rotation or shear
		// (which under-clips, and warns once). A transform pushed after it doesn't move
		// it. The clip is half-open: a pixel survives when its centre is at or past
		// the left and top edges and before the right and bottom ones. The bounds ride
		// on each vertex and the fragment shader discards outside them, so a clip costs
		// no draw call and no GL state. A rect with no area, a negative or NaN extent,
		// or one that misses the clip it is pushed in, is the empty clip: nothing draws
		// under it, whatever is pushed over it, until it is popped. Instanced and baked
		// draws ignore clips.
		void pushClip(const cedar::Rect& bounds);

		// A clip of none, whatever is pushed under it, until it is popped: what a ui overlay draws
		// in, escaping its opener's clips. A clip pushed over it clips again.
		void pushClipReset();

		// Pop the most recent clip, restoring the one it was pushed in, if any.
		void popClip();

		// Transform stack (for world-space rendering)
		void		PushTransform(const cedar::Mat4& transform);
		void		PopTransform();
		cedar::Mat4 getCurrentTransform();

		// --- Statistics ---

		// The frame's batches since beginFrameStats(): draw calls; instances, each batched
		// quad one and each of drawInstanced's meshes one per copy; the vertices and
		// triangles they drew (six and two a quad, a mesh's for each copy); the quad and
		// mesh instance bytes written to the backend; and the flushes that submitted
		// something with the CPU time they took (the plan, the upload and the draw calls).
		struct RenderStats {
			uint32_t drawCalls = 0;
			uint32_t vertexCount = 0;
			uint32_t triangleCount = 0;
			uint32_t instanceCount = 0;
			uint64_t uploadBytes = 0;
			uint32_t flushCount = 0;
			float	 flushMs = 0.0F;
		};

		RenderStats getStats();

		// GPU timing of the batch, off until turned on: each clear, flush, instanced draw
		// and baked pass is bracketed by a pair of timestamp queries and a frame's spans are
		// summed (GPUFrameTimer), so a frame the CPU holds up reads only what the GPU did.
		// Off, no query is written. Results come back a few frames late; turning it off
		// drops the ones still on their way.
		void setGpuTiming(bool enabled);
		bool getGpuTiming();

		// A frame is beginFrameStats() to the next.
		struct GpuFrameTime {
			float	 ms = 0.0F;		   // the latest frame whose spans have come back
			uint64_t frames = 0;	   // frames timed since init(); a new result has arrived when it moves
			uint64_t dropped = 0;	   // frames whose results weren't back in time, never timed
			bool	 supported = true; // false where the backend has no timestamps
		};

		GpuFrameTime getGpuFrameTime();

	} // namespace Primitives
} // namespace cedar
