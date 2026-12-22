// instancing.glsl - GPU Instancing support for the base shader
//
// Provides per-instance data attributes and world-to-screen transformation
// for efficient rendering of many instances of the same mesh.

// Instance data attributes (per-instance, divisor = 1)
// Layout:
//   a_instanceData1.xy = world position
//   a_instanceData1.z  = rotation (radians)
//   a_instanceData1.w  = scale
//   a_instanceData2    = color tint (RGBA)
layout(location = 6) in vec4 a_instanceData1;
layout(location = 7) in vec4 a_instanceData2;

// The camera and viewport uniforms it reads are in the DrawUniforms block
// (uniforms.glsl), and the hook chain is in hooks.glsl; base.vert includes both first.

/// The product of two complex numbers, x + iy
vec2 complexProduct(vec2 left, vec2 right) {
    return vec2(left.x * right.x - left.y * right.y, left.x * right.y + left.y * right.x);
}

/// Transform world-space vertex to screen space: the last step of every world draw, and the
/// whole of a baked one's (u_instanced == 2 or 3), whose vertices are pre-transformed.
/// The offset from the camera as a complex number, x + iy: bent, turned, then scaled
/// (docs/world-camera.md). With no turn and no bend each step gives back what it was given.
/// @param worldPos Vertex position in world space
/// @return Screen-space position
vec2 worldToScreen(vec2 worldPos) {
    vec2 offset = worldPos - u_cameraPosition;
    vec2 square = vec2(offset.x * offset.x - offset.y * offset.y, 2.0 * offset.x * offset.y);
    vec2 bent = offset + complexProduct(u_cameraBend, square);
    vec2 turned = complexProduct(u_cameraTurn, bent);
    // Screen center is viewport center, camera position is world center
    float viewScale = u_pixelsPerMeter * u_cameraZoom;
    return turned * viewScale + u_viewportSize * 0.5;
}

/// A baked vertex that stands on a base point (u_instanced == 3): the base placed by the
/// camera, and the vertex's offset from it only scaled. Written as the vertex's own place
/// with what the bend and the turn did to the offset taken out, not as the base's place
/// plus the offset, so that with neither the difference is 0 and the vertex is where
/// worldToScreen puts it, to the bit.
/// @param worldPos Vertex position in world space
/// @param fromBase The vertex's offset from its base, in world space
/// @return Screen-space position
vec2 uprightToScreen(vec2 worldPos, vec2 fromBase) {
    vec2 offset = worldPos - u_cameraPosition;
    // offset^2 less the base's offset squared is fromBase * (2 * offset - fromBase)
    vec2 bent = fromBase + complexProduct(u_cameraBend, complexProduct(fromBase, 2.0 * offset - fromBase));
    vec2 correction = fromBase - complexProduct(u_cameraTurn, bent);
    return worldToScreen(worldPos) + correction * (u_pixelsPerMeter * u_cameraZoom);
}

/// Transform a local mesh vertex to screen space using instance data, running the
/// hook chain (docs/shader-hooks.md) in mesh space before the instance transform and in
/// world space after it, before the camera's bend and turn.
/// @param localPos Vertex position in local mesh space (usually centered around origin)
/// @return Screen-space position
vec2 instanceToScreen(vec2 localPos) {
    // Unpack instance data
    vec2 worldPos = a_instanceData1.xy;
    float rotation = a_instanceData1.z;
    float scale = a_instanceData1.w;

    vec2 lp = applyInstanceLocalHooks(localPos, worldPos);

    // Apply rotation around origin
    float cosR = cos(rotation);
    float sinR = sin(rotation);
    vec2 rotated = vec2(
        lp.x * cosR - lp.y * sinR,
        lp.x * sinR + lp.y * cosR
    );

    // Apply scale and translate to world position
    vec2 worldVertex = rotated * scale + worldPos;
    worldVertex = applyInstanceWorldHooks(worldVertex, localPos, worldPos);

    return worldToScreen(worldVertex);
}

/// Get the instance color tint
vec4 getInstanceColorTint() {
    return a_instanceData2;
}
