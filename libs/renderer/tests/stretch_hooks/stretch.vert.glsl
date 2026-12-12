// stretch.vert.glsl - the renderer tests' second vertex hook (ShaderHooks.test.cpp): it maps
// every instanced vertex in mesh space, before the instance's scale and rotation apply, by a
// matrix added to the position it was given, `across` the row that x gains and `down` the row
// that y gains. Unequal rows stretch the mesh by different amounts each way and an off-axis
// term shears it. The block starts zeroed, which moves nothing.

layout(std140) uniform StretchUniforms {
	vec2 across; // 0
	vec2 down;   // 8
} stretch;

vec2 stretch_instanceLocal(vec2 position, vec2 instancePosition) {
	return position + vec2(dot(stretch.across, position), dot(stretch.down, position));
}
