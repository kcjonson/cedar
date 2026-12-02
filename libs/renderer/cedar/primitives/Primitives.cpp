// Primitive Rendering API implementation.
// Provides immediate-mode 2D drawing functions with internal batching.

#include "cedar/primitives/Primitives.h"
#include "cedar/CoordinateSystem/CoordinateSystem.h"
#include "cedar/font/FontRenderer.h"
#include "cedar/primitives/BatchRenderer.h"
#include "cedar/primitives/BoundaryLoops.h"
#include "cedar/primitives/Stroke.h"
#include "cedar/resources/RenderTarget.h"
#include "cedar/vector/Tessellator.h"
#include "cedar/vector/Types.h"
#include <algorithm>
#include <array>
#include <cedar/utils/Log.h>
#include <cedar/utils/Utf8.h>
#include <cmath>
#include <cstring>
#include <glm/gtc/matrix_transform.hpp>
#include <limits>
#include <memory>
#include <stack>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Text rendering is implemented via the base shader in BatchRenderer.
// Text shapes call BatchRenderer::addTextQuad() directly to batch text with shapes.

namespace cedar::Primitives {

	// The backend init() was given and the batch drawing on it, leaked on purpose: a
	// FontRenderer, TileTextureAtlas, RenderTarget or InstancedMeshHandle held in a
	// static releases through them during static destruction, after an ordinary static
	// here may be gone (MSVC's ~unique_ptr leaves the pointer set), and no GL runs at
	// exit after the context. shutdown() empties both.
	static auto& g_backend = *new std::unique_ptr<backend::Backend>;
	static auto& g_batchRenderer = *new std::unique_ptr<BatchRenderer>;

	// The window's framebuffer size, as setViewport() last recorded it with no RenderTarget begun.
	static int g_backbufferWidth = 0;
	static int g_backbufferHeight = 0;

	// Internal state
	static CoordinateSystem*	   g_coordinateSystem = nullptr;
	static FontRenderer*		   g_fontRenderer = nullptr;
	static bool					   g_warnedNoFontRenderer = false; // drawText warns once until a font renderer is set
	static TextureHandle		   g_tileAtlasTexture;
	static std::vector<glm::vec4>  g_tileAtlasRects;
	static std::stack<cedar::Mat4> g_transformStack;
	static cedar::Mat4			   g_currentTransform = cedar::Mat4(1.0F);

	// The clip stack, each entry the intersection of every rect pushed up to it,
	// mapped to the screen when pushed, (minX, minY, maxX, maxY). One with no area is
	// the empty clip, which culls every draw; an intersection only shrinks, so every
	// push over an empty clip stays empty.
	static std::vector<cedar::Vec4> g_clipStack;
	// pushClipReset's entry: unbounded, so a clip pushed over it intersects to itself.
	static const cedar::Vec4 kNoClip(
		-std::numeric_limits<float>::infinity(),
		-std::numeric_limits<float>::infinity(),
		std::numeric_limits<float>::infinity(),
		std::numeric_limits<float>::infinity()
	);

	// A clip was pushed under a rotation or shear, and the box around it used.
	static bool g_warnedRotatedClip = false;

	// beginFrame found a clip or transform still pushed, and said so.
	static bool g_warnedUnbalancedStacks = false;

	// Tessellated polygon fills, keyed by a hash of the outline's vertex bits and
	// checked against a copy of the outline, so a hash collision is a miss, never a
	// wrong mesh. A silhouette drawn every frame (under a changing PushTransform)
	// tessellates once. Bounded by emptying the whole cache when it is full: a
	// frame's working set of silhouettes is far below the capacity, so it refills
	// in one frame, and nothing per entry needs tracking. The mesh's boundary loops,
	// which the fill's feather runs along, are found with it.
	struct PolygonCacheEntry {
		std::vector<cedar::Vec2> outline;
		cedar::TessellatedMesh	 mesh;
		BoundaryLoops			 boundary;
	};
	constexpr size_t									   kPolygonCacheCapacity = 1024;
	static std::unordered_map<uint64_t, PolygonCacheEntry> g_polygonCache;

	// The hook blocks of the base shader init() was given, by hook name.
	struct HookBlockEntry {
		std::string hook;
		uint32_t	binding = 0;
		uint32_t	size = 0;
	};
	static std::vector<HookBlockEntry> g_hookBlocks;

	// The reasons a refused mask was logged for since init(), each a string literal kept by address.
	static std::vector<const char*> g_maskRefusalsSaid;

	// --- Initialization ---

	void init(std::unique_ptr<backend::Backend> backend, const backend::ShaderSource& baseShader) {
		if (backend == nullptr) {
			LOG_ERROR(Renderer, "Primitives::init: no backend; the renderer stays off");
			return;
		}
		g_batchRenderer.reset();
		g_backend = std::move(backend);
		g_backend->setWindowSize(g_backbufferWidth, g_backbufferHeight);
		g_batchRenderer = std::make_unique<BatchRenderer>(*g_backend, baseShader);
		g_hookBlocks.clear();
		g_maskRefusalsSaid.clear();
		for (const backend::HookUniformBlock& block : baseShader.hookBlocks) {
			g_hookBlocks.push_back({.hook = block.hook != nullptr ? block.hook : "", .binding = block.binding, .size = block.size});
		}
		g_batchRenderer->setCoordinateSystem(g_coordinateSystem);

		// Initialize identity transform
		g_currentTransform = cedar::Mat4(1.0F);
	}

	void shutdown() {
		g_batchRenderer.reset();
		g_backend.reset();
		g_coordinateSystem = nullptr;
		g_polygonCache.clear();
		g_hookBlocks.clear();
	}

	void setCoordinateSystem(CoordinateSystem* coordSystem) {
		g_coordinateSystem = coordSystem;
		// Also update the batch renderer with the coordinate system (even if nullptr)
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->setCoordinateSystem(g_coordinateSystem);
		}
	}

	void setFontRenderer(FontRenderer* fontRenderer) {
		g_fontRenderer = fontRenderer;
		g_warnedNoFontRenderer = false;
	}

	FontRenderer* getFontRenderer() {
		return g_fontRenderer;
	}

	void setFontAtlas(TextureHandle atlas, float pixelRange) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->setFontAtlas(atlas, pixelRange);
		}
	}

	void setTileAtlas(TextureHandle atlas, const std::vector<glm::vec4>& rects) {
		g_tileAtlasTexture = atlas;
		g_tileAtlasRects = rects;
	}

	TextureHandle getTileAtlasTexture() {
		return g_tileAtlasTexture;
	}

	const std::vector<glm::vec4>& getTileAtlasRects() {
		return g_tileAtlasRects;
	}

	// --- Textures ---

	Texture createTexture(const TextureDesc& desc) {
		if (g_backend == nullptr) {
			LOG_ERROR(Renderer, "createTexture: the renderer is not initialized");
			return {};
		}
		return Texture(g_backend->createTexture(desc));
	}

	void updateTexture(TextureHandle handle, int x, int y, int width, int height, const void* pixels) {
		if (g_backend != nullptr) {
			g_backend->updateTexture(handle, x, y, width, height, pixels);
		}
	}

	// --- Frame Lifecycle ---

	void clear(const cedar::Color& color) {
		// Targets hold premultiplied colour, as everything drawn into them is.
		if (g_backend != nullptr) {
			if (g_batchRenderer != nullptr) {
				g_batchRenderer->beginGpuSpan();
			}
			g_backend->clear({color.r * color.a, color.g * color.a, color.b * color.a, color.a});
			if (g_batchRenderer != nullptr) {
				g_batchRenderer->endGpuSpan();
			}
		}
	}

	void readBackbuffer(std::span<uint8_t> rgba, int& width, int& height) {
		width = g_backbufferWidth;
		height = g_backbufferHeight;
		if (rgba.empty() || width <= 0 || height <= 0 || g_backend == nullptr) {
			return;
		}
		const size_t needed = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
		if (rgba.size() < needed) {
			LOG_ERROR(Renderer, "readBackbuffer: %zu bytes given, %zu needed for %dx%d", rgba.size(), needed, width, height);
			return;
		}
		g_backend->readPixels({}, rgba);
	}

	void invalidateState() {
		if (g_backend != nullptr) {
			g_backend->invalidateState();
		}
	}

	void beginFrame() {
		// A frame starts with no clip and no transform. One still pushed is a push whose pop never
		// ran, as when a render threw between them and the app logged it and went on; left, it would
		// clip or move every frame after.
		if (!g_clipStack.empty() || !g_transformStack.empty()) {
			if (!g_warnedUnbalancedStacks) {
				g_warnedUnbalancedStacks = true;
				LOG_WARNING(
					Renderer,
					"beginFrame: %zu clips and %zu transforms were still pushed, a push without its pop; dropped (warned once)",
					g_clipStack.size(),
					g_transformStack.size()
				);
			}
			g_clipStack.clear();
			g_transformStack = {};
			g_currentTransform = cedar::Mat4(1.0F);
		}
		if (g_backend != nullptr) {
			g_backend->beginFrame();
		}
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->beginFrame();
			g_batchRenderer->setTransform(g_currentTransform);
		}
	}

	void endFrame() {
		// Flush all batched geometry (shapes + text) in a single draw call
		// The base shader handles both SDF shapes and MSDF text
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->endFrame();
		}
		if (g_backend != nullptr) {
			g_backend->endFrame();
		}
	}

	void beginFrameStats() {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->beginFrameStats();
		}
	}

	void sortBarrier() {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->sortBarrier();
		}
	}

	void flush() {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->flush();
		}
	}

	void setViewport(int width, int height) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->setViewport(width, height);
		}
		// A RenderTarget's size is its own; only the backbuffer's is learned here. With
		// a coordinate system the window's framebuffer size is the backbuffer, whatever
		// size a world pass sets the projection to (worldsim's baked pass uses the logical size).
		if (!RenderTarget::anyBegun()) {
			if (g_coordinateSystem != nullptr) {
				const Viewport& window = g_coordinateSystem->viewport();
				g_backbufferWidth = window.framebufferWidth;
				g_backbufferHeight = window.framebufferHeight;
			} else {
				g_backbufferWidth = width;
				g_backbufferHeight = height;
			}
			if (g_backend != nullptr) {
				g_backend->setWindowSize(g_backbufferWidth, g_backbufferHeight);
			}
		}
	}

	void getViewport(int& width, int& height) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->getViewport(width, height);
		} else {
			width = 800;
			height = 600;
		}
	}

	void getLogicalViewport(int& width, int& height) {
		if (g_coordinateSystem != nullptr) {
			glm::vec2 windowSize = g_coordinateSystem->getWindowSize();
			width = static_cast<int>(windowSize.x);
			height = static_cast<int>(windowSize.y);
		} else if (g_batchRenderer != nullptr) {
			// Fallback to physical viewport if no coordinate system
			g_batchRenderer->getViewport(width, height);
		} else {
			width = 800;
			height = 600;
		}
	}

	// --- Coordinate System Helpers ---

	cedar::Mat4 getScreenSpaceProjection() {
		if (g_coordinateSystem != nullptr) {
			return g_coordinateSystem->CreateScreenSpaceProjection();
		}
		// Fallback to default projection
		return glm::ortho(0.0F, 800.0F, 600.0F, 0.0F, -1.0F, 1.0F);
	}

	cedar::Mat4 getWorldSpaceProjection() {
		if (g_coordinateSystem != nullptr) {
			return g_coordinateSystem->CreateWorldSpaceProjection();
		}
		// Fallback to default projection
		return glm::ortho(-400.0F, 400.0F, -300.0F, 300.0F, -1.0F, 1.0F);
	}

	float PercentWidth(float percent) {
		if (g_coordinateSystem != nullptr) {
			return g_coordinateSystem->PercentWidth(percent);
		}
		return 800.0F * (percent / 100.0F);
	}

	float PercentHeight(float percent) {
		if (g_coordinateSystem != nullptr) {
			return g_coordinateSystem->PercentHeight(percent);
		}
		return 600.0F * (percent / 100.0F);
	}

	cedar::Vec2 PercentSize(float widthPercent, float heightPercent) {
		if (g_coordinateSystem != nullptr) {
			return g_coordinateSystem->PercentSize(widthPercent, heightPercent);
		}
		return cedar::Vec2(800.0F * (widthPercent / 100.0F), 600.0F * (heightPercent / 100.0F));
	}

	cedar::Vec2 PercentPosition(float xPercent, float yPercent) {
		if (g_coordinateSystem != nullptr) {
			return g_coordinateSystem->PercentPosition(xPercent, yPercent);
		}
		return cedar::Vec2(800.0F * (xPercent / 100.0F), 600.0F * (yPercent / 100.0F));
	}

	// --- Drawing Functions ---

	// MaskImage's content for the batch (MaskImage.h, MaskPaint and MaskMesh name this their friend).
	struct MaskImageAccess {
		// What intern() answers for a mask cedar does not evaluate, logged once: the rect draws nothing.
		static constexpr uint32_t kRefusedMask = std::numeric_limits<uint32_t>::max();

		// The batch's index for `layers`: rects and polygons as triangles in local units, a
		// polygon tessellated by the nonzero rule as drawPolygon's fill is, a mesh as its handles,
		// and a content layer's elements flattened, each with its own mask interned first.
		static uint32_t intern(BatchRenderer& batch, std::span<const MaskLayer> layers);

		static bool isContent(const MaskImage& image);

		// Log `why`, a string literal, once between init() calls, and answer kRefusedMask.
		static uint32_t refuse(const char* why);

	  private:
		class ContentFlattener;

		static bool internOwnMasks(BatchRenderer& batch, std::span<const MaskElement> content, std::vector<uint32_t>& ownMasks);
	};

	void drawRect(const RectArgs& args) {
		if (g_batchRenderer == nullptr) {
			return;
		}

		// The corners round by the border's radius, square beside a side it leaves bare.
		const std::optional<cedar::BorderStyle>& border = args.style.border;
		const CornerRadii radii = rectCornerRadii(border.has_value() ? std::max(border->cornerRadius, 0.0F) : 0.0F, border);
		if (args.blend == BlendMode::Additive &&
			std::ranges::any_of(args.mask, [](const MaskLayer& layer) { return MaskImageAccess::isContent(layer.image); })) {
			MaskImageAccess::refuse("an additive rect under a content layer");
			return;
		}
		const uint32_t mask = MaskImageAccess::intern(*g_batchRenderer, args.mask);
		if (mask == MaskImageAccess::kRefusedMask) {
			return;
		}

		// Outer box-shadow / glow sits behind the fill (emit first).
		if (args.style.boxShadow.has_value()) {
			g_batchRenderer->addShadowQuad(args.bounds, args.style.boxShadow.value(), radii, args.key, args.blend, mask);
		}

		// Single AddQuad call handles fill, border, rounded corners, and an optional
		// gradient (per-corner vertex colors) or fill hook via the GPU.
		g_batchRenderer->addQuad(
			args.bounds, args.style.fill, border, radii, args.style.gradient, args.key, args.blend, args.fill, args.id, mask
		);
	}

	void drawLine(const LineArgs& args) {
		if (g_batchRenderer == nullptr) {
			return;
		}

		// A dashed line is cut along its length in the shader, which the stroke's SDF pieces carry.
		if (args.style.dash.has_value()) {
			const std::array<cedar::Vec2, 2> points{args.start, args.end};
			drawPolyline(
				{.points = points,
				 .width = args.style.width,
				 .color = args.style.color,
				 .dash = args.style.dash,
				 .id = args.id,
				 .key = args.key,
				 .blend = args.blend}
			);
			return;
		}

		// Draw line as thin rectangle
		cedar::Vec2 dir = args.end - args.start;
		float		length = glm::length(dir);

		if (length < 0.001F) {
			return; // Too short to draw
		}

		cedar::Vec2 normal = cedar::Vec2(-dir.y, dir.x) / length;
		cedar::Vec2 offset = normal * (args.style.width * 0.5F);

		// Rotated quad following the line direction. Emit it as two triangles, not
		// the axis-aligned bounding box of the corners: a diagonal line's AABB is a
		// large filled rectangle, which paints any non-orthogonal edge as a box.
		const cedar::Vec2 quad[4] = {
			args.start - offset, // start, left
			args.start + offset, // start, right
			args.end + offset,	 // end, right
			args.end - offset,	 // end, left
		};
		static constexpr uint16_t kQuadIndices[6] = {0, 1, 2, 0, 2, 3};
		g_batchRenderer->addTriangles(
			{.vertices = quad, .indices = kQuadIndices, .color = args.style.color, .key = args.key, .blend = args.blend}
		);
	}

	void drawTriangles(const TrianglesArgs& args) {
		if (g_batchRenderer == nullptr) {
			return;
		}

		static thread_local BoundaryLoops boundary;
		const bool						  feathered =
			args.antiAlias && findBoundaryLoops({args.vertices, args.vertexCount}, {args.indices, args.indexCount}, boundary);
		g_batchRenderer->addTriangles(
			{.vertices = {args.vertices, args.vertexCount},
			 .indices = {args.indices, args.indexCount},
			 .color = args.color,
			 .colors = args.colors,
			 .key = args.key,
			 .blend = args.blend,
			 .feather = feathered ? &boundary : nullptr}
		);
	}

	void drawCircle(const CircleArgs& args) {
		if (g_batchRenderer == nullptr || !(args.radius > 0.0F)) {
			return;
		}

		// A disk is a rounded box whose radius is its half size, so its shadow is a rect's.
		if (args.style.shadow.has_value()) {
			const cedar::Rect box{args.center.x - args.radius, args.center.y - args.radius, args.radius * 2.0F, args.radius * 2.0F};
			g_batchRenderer->addShadowQuad(
				box, *args.style.shadow, {args.radius, args.radius, args.radius, args.radius}, args.key, args.blend
			);
		}

		if (args.style.fill.a > 0.0F) {
			g_batchRenderer->addArc(
				{.center = args.center,
				 .outerRadius = args.radius,
				 .color = args.style.fill,
				 .id = args.id,
				 .key = args.key,
				 .blend = args.blend}
			);
		}

		if (args.style.border.has_value()) {
			const cedar::BorderStyle& border = args.style.border.value();
			float					  outerRadius = args.radius + (border.width * 0.5F);
			switch (border.position) {
				case cedar::BorderPosition::Inside:
					outerRadius = args.radius;
					break;
				case cedar::BorderPosition::Center:
					break;
				case cedar::BorderPosition::Outside:
					outerRadius = args.radius + border.width;
					break;
			}
			// An inner radius below zero makes the ring a disk; addArc clamps it.
			g_batchRenderer->addArc(
				{.center = args.center,
				 .innerRadius = outerRadius - border.width,
				 .outerRadius = outerRadius,
				 .color = border.color,
				 .id = args.id,
				 .key = args.key,
				 .blend = args.blend}
			);
		}
	}

	namespace {

		// FNV-1a over the outline's coordinate bits.
		uint64_t hashOutline(std::span<const cedar::Vec2> outline) {
			uint64_t hash = 14695981039346656037ULL;
			for (const cedar::Vec2& point : outline) {
				for (const float coordinate : {point.x, point.y}) {
					uint32_t bits = 0;
					std::memcpy(&bits, &coordinate, sizeof(bits));
					for (int byte = 0; byte < 4; ++byte) {
						hash ^= (bits >> (byte * 8)) & 0xFFU;
						hash *= 1099511628211ULL;
					}
				}
			}
			return hash;
		}

		// The cached fill for `outline`, tessellating it on a miss, its repeated points
		// dropped first so no zero-area triangle stands between neighbours. An outline the
		// tessellator rejects caches an empty mesh, so it is reported once; a mesh whose
		// boundary doesn't chain into loops (an outline touching itself) caches none, said
		// once, and its fill stays aliased.
		const PolygonCacheEntry& polygonFill(std::span<const cedar::Vec2> outline) {
			const uint64_t hash = hashOutline(outline);
			const auto	   found = g_polygonCache.find(hash);
			if (found != g_polygonCache.end() && std::ranges::equal(found->second.outline, outline)) {
				return found->second;
			}
			if (g_polygonCache.size() >= kPolygonCacheCapacity) {
				g_polygonCache.clear();
			}
			PolygonCacheEntry entry;
			entry.outline.assign(outline.begin(), outline.end());
			static thread_local std::vector<cedar::Vec2> distinct;
			distinctPoints(outline, true, distinct);
			cedar::Tessellator tessellator;
			if (!tessellator.Tessellate(cedar::VectorPath(distinct), entry.mesh)) {
				LOG_WARNING(Renderer, "drawPolygon: could not tessellate a %zu-point outline", outline.size());
				entry.mesh.clear();
			}
			if (!findBoundaryLoops(entry.mesh.vertices, entry.mesh.indices, entry.boundary) && !entry.mesh.indices.empty()) {
				LOG_DEBUG(
					Renderer,
					"drawPolygon: a %zu-point outline's fill has no closed boundary, as where it touches itself, so it is drawn aliased",
					outline.size()
				);
			}
			return g_polygonCache.insert_or_assign(hash, std::move(entry)).first->second;
		}

	} // namespace

	// A content layer's elements flattened in paint order (docs/masks.md): triangles with a value
	// at each point, into the vectors given. Holds what it reads only during intern().
	class MaskImageAccess::ContentFlattener {
	  public:
		ContentFlattener(
			std::vector<cedar::Vec2>&		  triangles,
			std::vector<float>&				  values,
			std::vector<MaskElementGeometry>& elements,
			std::vector<size_t>&			  triangleStarts,
			std::span<const uint32_t>		  ownMasks
		)
			: triangles(triangles),
			  values(values),
			  elements(elements),
			  triangleStarts(triangleStarts),
			  ownMasks(ownMasks) {}

		// False, with why in `refusal`, for content cedar does not evaluate.
		bool flatten(std::span<const MaskElement> content) { return walk(content, 0, Primitives::MixBlendMode::Normal); }

		const char* refusal = nullptr;

	  private:
		struct Point {
			cedar::Vec2 position;
			float		at;
		};

		bool walk(std::span<const MaskElement> content, uint32_t group, Primitives::MixBlendMode groupBlend) {
			for (const MaskElement& element : content) {
				if (!element.children.empty()) {
					if (!element.points.empty() || element.mesh.geometry.isValid()) {
						refusal = "an element has both children and its own points or mesh";
						return false;
					}
					if (!element.mask.empty()) {
						refusal = "a group carries a mask of its own; give its elements the mask instead";
						return false;
					}
					const MaskPaint& paint = element.paint;
					if (paint.gradient || paint.fromValue != 0.0F || paint.toValue != 0.0F) {
						refusal = "a group carries a paint; give its elements the paint instead";
						return false;
					}
					if (element.blend == Primitives::MixBlendMode::Normal) {
						if (!walk(element.children, group, groupBlend)) {
							return false;
						}
						continue;
					}
					if (group != 0) {
						refusal = "an isolated group inside another";
						return false;
					}
					++groupCount;
					groupElements = 0;
					if (!walk(element.children, groupCount, element.blend)) {
						return false;
					}
					continue;
				}
				if (!element.points.empty() && element.mesh.geometry.isValid()) {
					refusal = "an element has both points and a mesh";
					return false;
				}
				if (group != 0 && groupElements > 0 && element.blend != Primitives::MixBlendMode::Lighten) {
					refusal = "an isolated group's elements after its first are combined by other than lighten";
					return false;
				}
				if (group != 0) {
					++groupElements;
				}
				add(element, group, groupBlend);
			}
			return true;
		}

		void add(const MaskElement& element, uint32_t group, Primitives::MixBlendMode groupBlend) {
			const uint32_t		ownMask = ownMasks[elementOrdinal++];
			MaskElementGeometry geometry{
				.camera = element.mesh.camera,
				.mask = ownMask,
				.blend = element.blend,
				.group = group,
				.groupBlend = groupBlend,
			};
			triangleStarts.push_back(triangles.size());
			if (element.mesh.geometry.isValid()) {
				geometry.meshGeometry = element.mesh.geometry;
				geometry.meshInstances = element.mesh.instances;
				geometry.meshIndexCount = element.mesh.indexCount;
			} else if (element.points.size() >= 3) {
				const cedar::TessellatedMesh& fill = polygonFill(element.points).mesh;
				for (size_t index = 0; index + 2 < fill.indices.size(); index += 3) {
					addTriangle(
						{fill.vertices[fill.indices[index]],
						 fill.vertices[fill.indices[index + 1]],
						 fill.vertices[fill.indices[index + 2]]},
						element.paint
					);
				}
			}
			elements.push_back(geometry);
		}

		// A triangle filled by `paint`. A gradient's value is linear in position except where it
		// is padded past an end, so a triangle crossing an end is cut there into convex pieces,
		// each linear, fanned into triangles.
		void addTriangle(const std::array<cedar::Vec2, 3>& corners, const MaskPaint& paint) {
			if (!paint.gradient) {
				for (const cedar::Vec2& corner : corners) {
					triangles.push_back(corner);
					values.push_back(paint.toValue);
				}
				return;
			}
			const cedar::Vec2 along = paint.to - paint.from;
			const float		  lengthSquared = glm::dot(along, along);
			const auto		  position = [&](cedar::Vec2 point) {
				   // SVG paints a gradient whose ends meet in its last stop's colour.
				   return lengthSquared > 0.0F ? glm::dot(point - paint.from, along) / lengthSquared : 1.0F;
			};
			const auto value = [&](float at) {
				return paint.fromValue + ((paint.toValue - paint.fromValue) * std::clamp(at, 0.0F, 1.0F));
			};
			const std::array<std::pair<float, float>, 3> bands = {
				{{std::numeric_limits<float>::lowest(), 0.0F}, {0.0F, 1.0F}, {1.0F, std::numeric_limits<float>::max()}}
			};
			for (const auto& [low, high] : bands) {
				std::vector<Point>& piece = clipped;
				piece = {{corners[0], position(corners[0])}, {corners[1], position(corners[1])}, {corners[2], position(corners[2])}};
				for (const auto& [bound, keepAbove] : {std::pair{low, true}, std::pair{high, false}}) {
					if (bound == std::numeric_limits<float>::lowest() || bound == std::numeric_limits<float>::max()) {
						continue;
					}
					scratch.clear();
					for (size_t index = 0; index < piece.size(); ++index) {
						const Point& current = piece[index];
						const Point& next = piece[(index + 1) % piece.size()];
						const bool	 currentIn = keepAbove ? current.at >= bound : current.at <= bound;
						const bool	 nextIn = keepAbove ? next.at >= bound : next.at <= bound;
						if (currentIn) {
							scratch.push_back(current);
						}
						if (currentIn != nextIn) {
							const float share = (bound - current.at) / (next.at - current.at);
							scratch.push_back({current.position + ((next.position - current.position) * share), bound});
						}
					}
					piece.swap(scratch);
				}
				for (size_t index = 1; index + 1 < piece.size(); ++index) {
					for (const Point& point : {piece[0], piece[index], piece[index + 1]}) {
						triangles.push_back(point.position);
						values.push_back(value(point.at));
					}
				}
			}
		}

		std::vector<cedar::Vec2>&		  triangles;
		std::vector<float>&				  values;
		std::vector<MaskElementGeometry>& elements;
		std::vector<size_t>&			  triangleStarts;
		std::span<const uint32_t>		  ownMasks;
		size_t							  elementOrdinal = 0;
		uint32_t						  groupCount = 0;
		uint32_t						  groupElements = 0;
		std::vector<Point>				  clipped;
		std::vector<Point>				  scratch;
	};

	// Every leaf element's own mask, in paint order, interned before the content so the batch's
	// table holds them; false for content cedar does not evaluate there.
	bool MaskImageAccess::internOwnMasks(BatchRenderer& batch, std::span<const MaskElement> content, std::vector<uint32_t>& ownMasks) {
		for (const MaskElement& element : content) {
			if (!element.children.empty()) {
				if (!internOwnMasks(batch, element.children, ownMasks)) {
					return false;
				}
				continue;
			}
			for (const MaskLayer& layer : element.mask) {
				if (isContent(layer.image)) {
					return false;
				}
			}
			ownMasks.push_back(intern(batch, element.mask));
		}
		return true;
	}

	bool MaskImageAccess::isContent(const MaskImage& image) {
		return image.kind == MaskImage::Kind::Content;
	}

	uint32_t MaskImageAccess::intern(BatchRenderer& batch, std::span<const MaskLayer> layers) {
		if (layers.empty()) {
			return 0;
		}
		// One content layer, on top; its elements' own masks are interned first, as masks of their own.
		size_t contentLayers = 0;
		for (size_t index = 0; index < layers.size(); ++index) {
			if (isContent(layers[index].image)) {
				++contentLayers;
				if (index != 0) {
					return refuse("a content layer under another layer");
				}
			}
		}
		if (contentLayers > 1) {
			return refuse("more than one content layer");
		}
		const MaskImage&				   top = layers.front().image;
		const std::span<const MaskElement> content =
			contentLayers == 1 ? std::span<const MaskElement>(top.elements, top.elementCount) : std::span<const MaskElement>{};
		// Filled only for a content layer: interning an element's own mask, which holds none, comes back
		// through here and leaves it alone.
		static thread_local std::vector<uint32_t> ownMasks;
		if (contentLayers == 1) {
			ownMasks.clear();
			if (!internOwnMasks(batch, content, ownMasks)) {
				return refuse("an element's own mask holds a content layer");
			}
		}

		// Every layer's triangles are copied out first, since a later polygon may empty the
		// polygon cache, then handed over as spans into the copies.
		struct Range {
			size_t vertexStart = 0;
			size_t vertexCount = 0;
			size_t indexStart = 0;
			size_t indexCount = 0;
		};
		static thread_local std::vector<cedar::Vec2>		 vertices;
		static thread_local std::vector<uint16_t>			 indices;
		static thread_local std::vector<Range>				 ranges;
		static thread_local std::vector<MaskLayerGeometry>	 geometries;
		static thread_local std::vector<cedar::Vec2>		 elementTriangles;
		static thread_local std::vector<float>				 elementValues;
		static thread_local std::vector<MaskElementGeometry> elements;
		static thread_local std::vector<size_t>				 elementTriangleStarts;
		vertices.clear();
		indices.clear();
		ranges.clear();
		geometries.clear();
		elementTriangles.clear();
		elementValues.clear();
		elements.clear();
		elementTriangleStarts.clear();
		if (contentLayers == 1) {
			ContentFlattener flattener(elementTriangles, elementValues, elements, elementTriangleStarts, ownMasks);
			if (!flattener.flatten(content)) {
				return refuse(flattener.refusal);
			}
			for (size_t index = 0; index < elements.size(); ++index) {
				const size_t start = elementTriangleStarts[index];
				const size_t end = index + 1 < elements.size() ? elementTriangleStarts[index + 1] : elementTriangles.size();
				elements[index].triangles = std::span(elementTriangles).subspan(start, end - start);
				elements[index].values = std::span(elementValues).subspan(start, end - start);
			}
		}
		for (const MaskLayer& layer : layers) {
			const MaskImage& image = layer.image;
			Range			 range{.vertexStart = vertices.size(), .indexStart = indices.size()};
			if (image.kind == MaskImage::Kind::Rect) {
				const std::array<cedar::Vec2, 4> corners = rectCorners(image.bounds);
				vertices.insert(vertices.end(), corners.begin(), corners.end());
				indices.insert(indices.end(), {0, 1, 2, 0, 2, 3});
			} else if (image.kind == MaskImage::Kind::Polygon && image.points.size() >= 3) {
				const cedar::TessellatedMesh& fill = polygonFill(image.points).mesh;
				vertices.insert(vertices.end(), fill.vertices.begin(), fill.vertices.end());
				indices.insert(indices.end(), fill.indices.begin(), fill.indices.end());
			}
			range.vertexCount = vertices.size() - range.vertexStart;
			range.indexCount = indices.size() - range.indexStart;
			ranges.push_back(range);
		}
		for (size_t index = 0; index < layers.size(); ++index) {
			const MaskImage& image = layers[index].image;
			const Range&	 range = ranges[index];
			geometries.push_back(
				{.composite = layers[index].composite,
				 .vertices = std::span(vertices).subspan(range.vertexStart, range.vertexCount),
				 .indices = std::span(indices).subspan(range.indexStart, range.indexCount),
				 .meshGeometry = image.kind == MaskImage::Kind::Mesh ? image.meshGeometry : GeometryHandle{},
				 .meshInstances = image.meshInstances,
				 .meshIndexCount = image.meshIndexCount,
				 .camera = image.camera,
				 .content = image.kind == MaskImage::Kind::Content,
				 .elements = image.kind == MaskImage::Kind::Content ? std::span<const MaskElementGeometry>(elements)
																	: std::span<const MaskElementGeometry>{}}
			);
		}
		return batch.internMask(geometries);
	}

	// Kept by address, so a refused draw each frame allocates nothing.
	uint32_t MaskImageAccess::refuse(const char* why) {
		if (std::find(g_maskRefusalsSaid.begin(), g_maskRefusalsSaid.end(), why) == g_maskRefusalsSaid.end()) {
			g_maskRefusalsSaid.push_back(why);
			LOG_ERROR(Renderer, "drawRect: a mask cedar does not evaluate (%s); the rect draws nothing (logged once)", why);
		}
		return kRefusedMask;
	}

	void drawPolygon(const PolygonArgs& args) {
		if (g_batchRenderer == nullptr || args.vertices.size() < 3) {
			return;
		}

		// The fill's shape again, grown by the spread (its own tessellation, cached by its
		// outline like the fill's), moved by the offset, its feather as wide as the blur.
		if (args.style.shadow.has_value() && args.style.shadow->color.a > 0.0F) {
			const cedar::BoxShadow&						 shadow = *args.style.shadow;
			static thread_local std::vector<cedar::Vec2> grown;
			std::span<const cedar::Vec2>				 outline = args.vertices;
			if (shadow.spread != 0.0F) {
				offsetOutline(args.vertices, shadow.spread, grown);
				outline = grown;
			}
			const PolygonCacheEntry& cast = polygonFill(outline);
			if (!cast.mesh.indices.empty()) {
				g_batchRenderer->addTriangles(
					{.vertices = cast.mesh.vertices,
					 .indices = cast.mesh.indices,
					 .color = shadow.color,
					 .key = args.key,
					 .blend = args.blend,
					 .feather = &cast.boundary,
					 .offset = shadow.offset,
					 .featherWidth = std::max(shadow.blur, 0.0F)}
				);
			}
		}

		if (args.style.fill.a > 0.0F) {
			const PolygonCacheEntry& fill = polygonFill(args.vertices);
			if (!fill.mesh.indices.empty()) {
				g_batchRenderer->addTriangles(
					{.vertices = fill.mesh.vertices,
					 .indices = fill.mesh.indices,
					 .color = args.style.fill,
					 .key = args.key,
					 .blend = args.blend,
					 .feather = &fill.boundary}
				);
			}
		}

		if (args.style.border.has_value() && args.style.border->width > 0.0F) {
			const cedar::LineStyle& border = args.style.border.value();
			// The border's inner edge runs a pixel inside the outline, so its edge ramp (a
			// pixel either side) lies over the fill, and outside the outline, where the
			// fill's feather fades, the border is whole.
			static thread_local std::vector<StrokePiece> pieces;
			const float length = strokeOutline(args.vertices, border.width, g_batchRenderer->getLocalPixel(), pieces);
			g_batchRenderer->addStroke(
				pieces,
				border.color,
				args.key,
				args.blend,
				border.dash.has_value() ? resolveDash(*border.dash, border.width, length, true) : ResolvedDash{}
			);
		}
	}

	void drawPolyline(const PolylineArgs& args) {
		if (g_batchRenderer == nullptr) {
			return;
		}
		static thread_local std::vector<StrokePiece> pieces;
		// Points within a quarter of a device pixel of the line drawn without them go, so a
		// noisy line's near-repeats don't uncut the joints either side.
		const float length = strokePolyline(args, g_batchRenderer->getLocalPixel(), 0.25F * g_batchRenderer->getLocalDevicePixel(), pieces);
		if (!pieces.empty()) {
			const ResolvedDash dash = args.dash.has_value() ? resolveDash(*args.dash, args.width, length, args.closed) : ResolvedDash{};
			g_batchRenderer->addStroke(pieces, args.color, args.key, args.blend, dash);
		}
	}

	void drawArc(const ArcArgs& args) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->addArc(args);
		}
	}

	void drawImage(const ImageArgs& args) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->addImageQuad(args);
		}
	}

	void drawText(const TextArgs& args) {
		if (g_fontRenderer == nullptr || g_batchRenderer == nullptr) {
			if (!g_warnedNoFontRenderer) {
				g_warnedNoFontRenderer = true;
				LOG_WARNING(
					Engine,
					"drawText called but renderer not initialized (font=%p, batch=%p); no text until it is",
					static_cast<void*>(g_fontRenderer),
					static_cast<void*>(g_batchRenderer.get())
				);
			}
			return;
		}

		// CSS text-transform: fold the case once up front so measure and emit agree.
		const std::string effective = args.transform == cedar::TextTransform::Uppercase ? cedar::UTF8::uppercase(args.text) : args.text;

		// CSS text-align within the optional [position, position+box] rect. With no
		// box, or Left/Top alignment, the origin stays at position (plain top-left)
		// and we skip the measure entirely (it's the common case, keep it cheap).
		cedar::Vec2 origin = args.position;
		const bool	needsHAlign = args.boxWidth > 0.0F && args.hAlign != cedar::HorizontalAlign::Left;
		const bool	needsVAlign = args.boxHeight > 0.0F && args.vAlign != cedar::VerticalAlign::Top;
		if (needsHAlign || needsVAlign) {
			const glm::vec2 m = g_fontRenderer->MeasureText(effective, args.scale, args.font, args.letterSpacing);
			if (needsHAlign) {
				origin.x += (args.hAlign == cedar::HorizontalAlign::Center) ? (args.boxWidth - m.x) * 0.5F : (args.boxWidth - m.x);
			}
			if (needsVAlign) {
				origin.y += (args.vAlign == cedar::VerticalAlign::Middle) ? (args.boxHeight - m.y) * 0.5F : (args.boxHeight - m.y);
			}
		}

		static thread_local std::vector<FontRenderer::GlyphQuad> quads;
		quads.clear();
		const cedar::Color& color = args.color;
		g_fontRenderer->generateGlyphQuads(
			effective,
			glm::vec2(origin.x, origin.y),
			args.scale,
			glm::vec4(color.r, color.g, color.b, color.a),
			quads,
			args.font,
			args.letterSpacing
		);
		if (args.shadow.has_value()) {
			drawGlyphShadow(quads.data(), quads.size(), *args.shadow, args.key, args.blend);
		}
		drawGlyphs(quads.data(), quads.size(), args.key, args.blend);
	}

	void drawGlyphShadow(const FontRenderer::GlyphQuad* quads, size_t count, const cedar::BoxShadow& shadow, int32_t key, BlendMode blend) {
		if (g_batchRenderer == nullptr || !(shadow.color.a > 0.0F)) {
			return;
		}
		const cedar::Vec2 offset = shadow.offset;
		for (size_t i = 0; i < count; ++i) {
			const FontRenderer::GlyphQuad& quad = quads[i];
			g_batchRenderer->addTextQuad(
				cedar::Vec2(quad.position.x, quad.position.y) + offset,
				cedar::Vec2(quad.size.x, quad.size.y),
				cedar::Vec2(quad.uvMin.x, quad.uvMin.y),
				cedar::Vec2(quad.uvMax.x, quad.uvMax.y),
				shadow.color,
				cedar::Vec2(quad.runOrigin.x, quad.runOrigin.y) + offset,
				quad.atlas,
				quad.pixelRange,
				key,
				blend,
				{.spread = std::max(shadow.spread, 0.0F), .blur = std::max(shadow.blur, 0.0F)}
			);
		}
	}

	void drawGlyphs(const FontRenderer::GlyphQuad* quads, size_t count, int32_t key, BlendMode blend) {
		if (g_batchRenderer == nullptr) {
			return;
		}

		// Each glyph samples the atlas its UVs were laid out in, at that atlas's range,
		// both of which the quad carries; the batch binds up to eight atlases a draw
		// (see BatchRenderer::plan).
		for (size_t i = 0; i < count; ++i) {
			const FontRenderer::GlyphQuad& quad = quads[i];
			g_batchRenderer->addTextQuad(
				cedar::Vec2(quad.position.x, quad.position.y),
				cedar::Vec2(quad.size.x, quad.size.y),
				cedar::Vec2(quad.uvMin.x, quad.uvMin.y),
				cedar::Vec2(quad.uvMax.x, quad.uvMax.y),
				cedar::Color(quad.color.r, quad.color.g, quad.color.b, quad.color.a),
				cedar::Vec2(quad.runOrigin.x, quad.runOrigin.y),
				quad.atlas,
				quad.pixelRange,
				key,
				blend
			);
		}
	}

	// --- World-Space Instancing ---

	InstancedMeshHandle uploadInstancedMesh(const cedar::TessellatedMesh& mesh, uint32_t maxInstances) {
		if (g_batchRenderer == nullptr) {
			return {};
		}
		return g_batchRenderer->uploadInstancedMesh(mesh, maxInstances);
	}

	void releaseInstancedMesh(InstancedMeshHandle& handle) {
		BatchRenderer::releaseInstancedMesh(g_batchRenderer.get(), handle);
	}

	void drawInstanced(
		const InstancedMeshHandle& handle,
		const InstanceData*		   instances,
		uint32_t				   count,
		const WorldCamera&		   camera,
		IndexRange				   indices
	) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->drawInstanced(handle, instances, count, camera.position, camera.zoom, camera.pixelsPerMeter, indices);
		}
	}

	void setBakedAlpha(float alpha) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->setBakedAlpha(alpha);
		}
	}

	void setHookUniforms(std::string_view hook, std::span<const std::byte> bytes) {
		if (g_backend == nullptr) {
			return;
		}
		const auto entry =
			std::find_if(g_hookBlocks.begin(), g_hookBlocks.end(), [hook](const HookBlockEntry& block) { return block.hook == hook; });
		if (entry == g_hookBlocks.end() || bytes.size() != entry->size) {
			LOG_ERROR(
				Renderer,
				"setHookUniforms: the base shader has no %u-byte block for hook %.*s",
				static_cast<unsigned>(bytes.size()),
				static_cast<int>(hook.size()),
				hook.data()
			);
			return;
		}
		// Instanced draws aren't batched, so every one issued after this reads it and none
		// before. A fill hook's rects are: the pending ones that name it go first.
		if (g_batchRenderer->holdsFill(hook)) {
			g_batchRenderer->flush();
		}
		g_backend->setHookUniforms(entry->binding, bytes);
	}

	void setHookUniforms(const backend::HookUniformBlock& block, std::span<const std::byte> bytes) {
		const std::string_view hook = block.hook != nullptr ? block.hook : "";
		const auto			   entry =
			std::find_if(g_hookBlocks.begin(), g_hookBlocks.end(), [hook](const HookBlockEntry& known) { return known.hook == hook; });
		if (g_backend != nullptr && (entry == g_hookBlocks.end() || entry->binding != block.binding || entry->size != block.size)) {
			LOG_ERROR(Renderer, "setHookUniforms: hook %.*s's block is not the base shader's", static_cast<int>(hook.size()), hook.data());
			return;
		}
		setHookUniforms(hook, bytes);
	}

	void beginBakedPass(const WorldCamera& camera) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->beginBakedPass(camera);
		}
	}

	void endBakedPass() {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->endBakedPass();
		}
	}

	// --- Clip Stack ---

	void pushClip(const cedar::Rect& rect) {
		if (g_batchRenderer == nullptr) {
			return;
		}
		cedar::Vec4 bounds(0.0F, 0.0F, 0.0F, 0.0F);
		// Checked before the mapping, which a mirror would otherwise use to turn a negative extent round.
		if (rect.width >= 0.0F && rect.height >= 0.0F && !std::isnan(rect.x) && !std::isnan(rect.y)) {
			const cedar::Mat4& m = g_currentTransform;
			if (m[0][1] != 0.0F || m[1][0] != 0.0F) {
				if (!g_warnedRotatedClip) {
					g_warnedRotatedClip = true;
					LOG_WARNING(Renderer, "pushClip under a rotation or shear clips to the box around it, which shows more (warned once)");
				}
			}
			const cedar::Vec2 corners[4] = {
				{rect.x, rect.y}, {rect.x + rect.width, rect.y}, {rect.x, rect.y + rect.height}, {rect.x + rect.width, rect.y + rect.height}
			};
			const cedar::Vec4 first = m * cedar::Vec4(corners[0], 0.0F, 1.0F);
			bounds = {first.x, first.y, first.x, first.y};
			for (int i = 1; i < 4; ++i) {
				const cedar::Vec4 mapped = m * cedar::Vec4(corners[i], 0.0F, 1.0F);
				bounds = {
					std::min(bounds.x, mapped.x), std::min(bounds.y, mapped.y), std::max(bounds.z, mapped.x), std::max(bounds.w, mapped.y)
				};
			}
		}
		if (std::isnan(bounds.x) || std::isnan(bounds.y) || std::isnan(bounds.z) || std::isnan(bounds.w)) {
			// std::max and std::min would drop a NaN against the parent's bounds and keep the parent.
			bounds = cedar::Vec4(0.0F, 0.0F, 0.0F, 0.0F);
		} else if (!g_clipStack.empty()) {
			const cedar::Vec4& parent = g_clipStack.back();
			bounds = {
				std::max(parent.x, bounds.x), std::max(parent.y, bounds.y), std::min(parent.z, bounds.z), std::min(parent.w, bounds.w)
			};
		}
		g_clipStack.push_back(bounds);
		g_batchRenderer->setClipBounds(bounds);
	}

	void pushClipReset() {
		if (g_batchRenderer == nullptr) {
			return;
		}
		g_clipStack.push_back(kNoClip);
		g_batchRenderer->clearClipBounds();
	}

	void popClip() {
		if (g_clipStack.empty()) {
			return;
		}
		g_clipStack.pop_back();
		if (g_batchRenderer != nullptr) {
			if (g_clipStack.empty() || g_clipStack.back() == kNoClip) {
				g_batchRenderer->clearClipBounds();
			} else {
				g_batchRenderer->setClipBounds(g_clipStack.back());
			}
		}
	}

	// --- Transform Stack ---

	void PushTransform(const cedar::Mat4& transform) {
		g_transformStack.push(g_currentTransform);
		g_currentTransform = g_currentTransform * transform;

		// Apply to batch renderer (will be baked into vertex positions at add-time)
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->setTransform(g_currentTransform);
		}
	}

	void PopTransform() {
		if (!g_transformStack.empty()) {
			g_currentTransform = g_transformStack.top();
			g_transformStack.pop();

			// Apply to batch renderer (will be baked into vertex positions at add-time)
			if (g_batchRenderer != nullptr) {
				g_batchRenderer->setTransform(g_currentTransform);
			}
		}
	}

	cedar::Mat4 getCurrentTransform() {
		return g_currentTransform;
	}

	// --- Statistics ---

	RenderStats getStats() {
		RenderStats stats = {};

		if (g_batchRenderer != nullptr) {
			auto batchStats = g_batchRenderer->getStats();
			stats.drawCalls = batchStats.drawCalls;
			stats.vertexCount = batchStats.vertexCount;
			stats.triangleCount = batchStats.triangleCount;
			stats.instanceCount = batchStats.instanceCount;
			stats.uploadBytes = batchStats.uploadBytes;
			stats.flushCount = batchStats.flushCount;
			stats.flushMs = batchStats.flushMs;
		}

		return stats;
	}

	void setGpuTiming(bool enabled) {
		if (g_batchRenderer != nullptr) {
			g_batchRenderer->setGpuTiming(enabled);
		}
	}

	bool getGpuTiming() {
		return g_batchRenderer != nullptr && g_batchRenderer->getGpuTiming();
	}

	GpuFrameTime getGpuFrameTime() {
		if (g_batchRenderer == nullptr) {
			return {};
		}
		const GPUFrameTimer& timer = g_batchRenderer->getGpuTimer();
		return {.ms = timer.lastFrameMs(), .frames = timer.framesTimed(), .dropped = timer.framesDropped(), .supported = timer.supported()};
	}

} // namespace cedar::Primitives

namespace cedar {

	// Texture's free goes through the batch, which holds it back while a pending draw samples it.

	Texture::~Texture() {
		if (Primitives::g_batchRenderer != nullptr) {
			Primitives::g_batchRenderer->releaseTexture(texture);
		}
	}

	Texture::Texture(Texture&& other) noexcept
		: texture(std::exchange(other.texture, {})) {}

	Texture& Texture::operator=(Texture&& other) noexcept {
		if (this != &other) {
			if (Primitives::g_batchRenderer != nullptr) {
				Primitives::g_batchRenderer->releaseTexture(texture);
			}
			texture = std::exchange(other.texture, {});
		}
		return *this;
	}

} // namespace cedar

namespace cedar::backend {

	Backend* active() {
		return Primitives::g_backend.get();
	}

} // namespace cedar::backend
