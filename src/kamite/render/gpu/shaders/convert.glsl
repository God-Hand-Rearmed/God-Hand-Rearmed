// PCSX2's convert.glsl passes the new renderer needs, the same arithmetic (thirdparty/pcsx2-gs/resources/shaders/vulkan/convert.glsl):
// ps_rta_decorrection (Target::UnscaleRTAlpha), ps_rta_correction (Target::Update); merge.glsl's circuit 1 (GSDeviceVK::DoMerge). A triangle over the viewport; the source read at the pixel drawn (StretchRect
// with a nearest sampler, 1:1).

#if defined(VERTEX_SHADER)

void main()
{
	gl_Position = vec4(gl_VertexIndex == 1 ? 3.0f : -1.0f, gl_VertexIndex == 2 ? 3.0f : -1.0f, 0.0f, 1.0f);
	gl_Position.y = -gl_Position.y; // SDL_GPU: clip space y up on every backend
}

#else

layout(set = 2, binding = 0) uniform sampler2D Source;
layout(location = 0) out vec4 OUTPUT;

#if defined(MERGE)
layout(set = 3, binding = 0, std140) uniform Merge
{
	ivec2 Offset;  // the source's pixel = the drawn one + Offset
	float BGAlpha; // PMODE.ALP / 255
	uint Mode;     // PMODE.MMOD
};
#endif

void main()
{
#if defined(MERGE)
	// merge.glsl ps_main0 / ps_main1 (the fixed function clamps)
	vec4 c = texelFetch(Source, ivec2(gl_FragCoord.xy) + Offset, 0);
	if (Mode == 0u)
		c.a *= 2.0f;
	else
		c.a = BGAlpha;
	OUTPUT = c;
#else
	vec4 value = texelFetch(Source, ivec2(gl_FragCoord.xy), 0);
#if defined(RTA_DECORRECTION)
	OUTPUT = vec4(value.rgb, value.a * (128.25f / 255.0f));
#elif defined(RTA_CORRECTION)
	OUTPUT = vec4(value.rgb, value.a / (128.25f / 255.0f));
#endif
#endif
}

#endif
