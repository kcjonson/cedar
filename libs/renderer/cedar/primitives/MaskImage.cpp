#include "cedar/primitives/MaskImage.h"

namespace cedar::Primitives {

	MaskPaint MaskPaint::solid(float value) {
		MaskPaint paint;
		paint.fromValue = value;
		paint.toValue = value;
		return paint;
	}

	MaskPaint MaskPaint::linearGradient(cedar::Vec2 from, cedar::Vec2 to, float fromValue, float toValue) {
		MaskPaint paint;
		paint.from = from;
		paint.to = to;
		paint.fromValue = fromValue;
		paint.toValue = toValue;
		paint.gradient = true;
		return paint;
	}

	MaskMesh::MaskMesh(const InstancedMeshHandle& mesh, const WorldCamera& camera)
		: geometry(mesh.geometry),
		  instances(mesh.instances),
		  indexCount(mesh.indexCount),
		  camera(camera) {}

	MaskImage MaskImage::rect(const cedar::Rect& bounds) {
		MaskImage image;
		image.kind = Kind::Rect;
		image.bounds = bounds;
		return image;
	}

	MaskImage MaskImage::polygon(std::span<const cedar::Vec2> points) {
		MaskImage image;
		image.kind = Kind::Polygon;
		image.points = points;
		return image;
	}

	MaskImage MaskImage::mesh(const InstancedMeshHandle& mesh, const WorldCamera& camera) {
		MaskImage image;
		image.kind = Kind::Mesh;
		image.meshGeometry = mesh.geometry;
		image.meshInstances = mesh.instances;
		image.meshIndexCount = mesh.indexCount;
		image.camera = camera;
		return image;
	}

	MaskImage MaskImage::svgMask(std::span<const MaskElement> elements) {
		MaskImage image;
		image.kind = Kind::Content;
		image.elements = elements.data();
		image.elementCount = elements.size();
		return image;
	}

} // namespace cedar::Primitives
