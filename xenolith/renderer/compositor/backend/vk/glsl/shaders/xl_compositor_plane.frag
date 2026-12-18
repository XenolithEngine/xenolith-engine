#version 450
#extension GL_ARB_separate_shader_objects : enable
#extension GL_GOOGLE_include_directive : enable

// Nearest sampling matches the software compositor.

#include "XLCompositorGlslData.h"

layout (set = 0, binding = 0) uniform sampler2D planes[16];

layout (std430, push_constant) uniform pcb {
	CompositorPlaneData data;
};

layout (location = 0) out vec4 outColor;

void main() {
	uvec2 offset = uvec2(ivec2(gl_FragCoord.xy) - ivec2(data.origin));
	ivec2 p = ivec2(data.srcOrigin + offset * data.scale.xy / data.scale.zw);

	// Constant indexes: dynamic indexing of a sampler array is an optional device feature.
	vec4 c;
	switch (data.index) {
	case 0: c = texelFetch(planes[0], p, 0); break;
	case 1: c = texelFetch(planes[1], p, 0); break;
	case 2: c = texelFetch(planes[2], p, 0); break;
	case 3: c = texelFetch(planes[3], p, 0); break;
	case 4: c = texelFetch(planes[4], p, 0); break;
	case 5: c = texelFetch(planes[5], p, 0); break;
	case 6: c = texelFetch(planes[6], p, 0); break;
	case 7: c = texelFetch(planes[7], p, 0); break;
	case 8: c = texelFetch(planes[8], p, 0); break;
	case 9: c = texelFetch(planes[9], p, 0); break;
	case 10: c = texelFetch(planes[10], p, 0); break;
	case 11: c = texelFetch(planes[11], p, 0); break;
	case 12: c = texelFetch(planes[12], p, 0); break;
	case 13: c = texelFetch(planes[13], p, 0); break;
	case 14: c = texelFetch(planes[14], p, 0); break;
	default: c = texelFetch(planes[15], p, 0); break;
	}

	if (data.opaque != 0) {
		c.a = 1.0;
	}
	outColor = c * data.alpha;
}
