// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team (the arithmetic ported from tfx.glsl), God Hand: Rearmed (K)
// SPDX-License-Identifier: GPL-3.0+
//
// The new renderer's draw shader (src/kamite/render/gpu; the tech deck's claude/swap-plan.md "Step 3 part 2"): the live native
// draw's (pcsx2gs's resources/shaders/vulkan/native_draw.glsl) expression for expression, so the picture is the same to the bit,
// with its per-draw switches as uniforms instead of #defines: every pipeline exists from the start (K, Dec 10: no shader
// compilation stutter), keyed only by what the GPU fixes per pipeline (the blend, the depth test, the colour mask, whether
// depth is written by the shader: WRITE_DEPTH). SDL_GPU's resource layout: vertex uniforms set 1, fragment samplers set 2,
// fragment uniforms set 3.

#if defined(VERTEX_SHADER)

layout(set = 1, binding = 0, std140) uniform DrawVS
{
	vec2 VertexScale;
	vec2 VertexOffset;
	uint MaxDepth;
	float DepthScale;
	uint PerspColor; // colour x Q for Perspective Shading
	uint FlipY;      // 1: negate y once more (SDL_GPU's clip space is y up); 0: Vulkan, drawn with an unflipped viewport (renderer.cpp)
};

layout(location = 0) in vec2 a_st;
layout(location = 1) in uvec4 a_c;
layout(location = 2) in float a_q;
layout(location = 3) in uvec2 a_p;
layout(location = 4) in uint a_z;
layout(location = 5) in vec4 a_f;

layout(location = 0) out vec4 v_t; // s, t, fog, q
layout(location = 1) out vec4 v_c;
layout(location = 2) flat out vec4 v_cf; // the same, flat (a triangle's last vertex's): GS IIP 0

void main()
{
	uint z = min(a_z, MaxDepth);
	gl_Position = vec4(a_p, float(z), 1.0f) - vec4(0.05f, 0.05f, 0, 0);
	gl_Position.xy = gl_Position.xy * vec2(VertexScale.x, -VertexScale.y) - vec2(VertexOffset.x, -VertexOffset.y);
	gl_Position.z *= exp2(-32.0f) * DepthScale;
	gl_Position.y = -gl_Position.y;
	if (FlipY != 0u)
		gl_Position.y = -gl_Position.y; // SDL_GPU: clip space y up on every backend (its Vulkan viewport is flipped, undone on Vulkan)

	v_t.xy = a_st;
	v_t.w = a_q;
	v_c = vec4(a_c);
	if (PerspColor != 0u)
		v_c *= a_q;
	v_cf = v_c;
	v_t.z = a_f.r;
}

#endif // VERTEX_SHADER

#if defined(FRAGMENT_SHADER)

layout(set = 3, binding = 0, std140) uniform DrawPS
{
	vec4 FogColor_AREF; // rgb 0..255, a: the alpha test's reference
	vec2 STScale;
	float MaxDepthPS;
	float u_Af;     // anisotropy (0 / 1: none)
	uint u_Tfx;     // 0 MODULATE, 3 HIGHLIGHT2, 4 no texture; + 8: TCC 0 (the vertex alpha)
	uint u_Atst;    // 0 none, 1 discard what fails, 2 discard what passes
	uint u_BlendS;  // the blend's shader part: 0 none, 1 0101, 2 0201, 3 1201, 4 2101, 5 0101 As over 128, 6 1001, 7 2001,
	                // 8 1201 As over 128 (no primitive overlap)
	uint u_Flags;   // 1 IIP, 2 PERSP_COLOR, 4 ZFLOOR, 8 ZCLAMP, 16 RTA, 32 FOG, 64 LOD, 128 FST (ST is the UV's, not divided by Q)
};
#define Af u_Af
#define Tfx u_Tfx
#define Atst u_Atst
#define BlendS u_BlendS
#define Flags u_Flags

layout(location = 0) in vec4 v_t;
layout(location = 1) in vec4 v_c;
layout(location = 2) flat in vec4 v_cf;

layout(location = 0) out vec4 o_col0;

layout(set = 2, binding = 0) uniform sampler2D Texture;
layout(set = 2, binding = 1) uniform sampler2D Under; // the picture before the draw (5 and 6)

#if defined(WRITE_DEPTH)
layout(depth_less) out float gl_FragDepth;
#endif

vec4 vertex_colour()
{
	const vec4 c = (Flags & 1u) != 0u ? v_c : v_cf;
	if ((Flags & 2u) != 0u)
		return c / v_t.w + (1.0f / 1024.0f);
	return c;
}

vec4 sample_c_af(vec2 uv)
{
	uv = (any(isnan(uv)) || any(isinf(uv))) ? vec2(0.0f, 0.0f) : uv;
	uv = clamp(uv, -8388608.0f, 8388608.0f);

	vec2 sz = textureSize(Texture, 0);
	vec2 dX = dFdx(uv) * sz;
	vec2 dY = dFdy(uv) * sz;

	float length_x = length(dX);
	float length_y = length(dY);

	bool d_zero = length_x < 0.001f || length_y < 0.001f;
	float f = (dX.x * dY.y - dX.y * dY.x);
	bool d_par = f < 0.001f;
	bool d_per = dot(dX, dY) < 0.001f;
	bool d_inf_nan = any(isinf(dX)) || any(isinf(dY)) || any(isnan(dX)) || any(isnan(dY));

	if (!(d_zero || d_par || d_per || d_inf_nan))
	{
		float A = dX.y * dX.y + dY.y * dY.y;
		float B = -2 * (dX.x * dX.y + dY.x * dY.y);
		float C = dX.x * dX.x + dY.x * dY.x;
		float f = (dX.x * dY.y - dY.x * dX.y);
		float F = f * f;

		float p = A - C;
		float q = A + C;
		float t = sqrt(p * p + B * B);

		float signB = sign(B);
		float denom_plus  = t * (q + t);
		float denom_minus = t * (q - t);

		float sqrtA = sqrt(F * (t + p));
		float sqrtB = sqrt(F * (t - p));

		float inv_sqrt_denom_plus  = inversesqrt(denom_plus);
		float inv_sqrt_denom_minus = inversesqrt(denom_minus);

		vec2 new_dX = vec2(sqrtA * inv_sqrt_denom_plus, sqrtB * inv_sqrt_denom_plus * signB);
		vec2 new_dY = vec2(sqrtB * inv_sqrt_denom_minus * -signB, sqrtA * inv_sqrt_denom_minus);

		d_inf_nan = any(isinf(new_dX)) || any(isinf(new_dY)) || any(isnan(new_dX)) || any(isnan(new_dY));
		if (!d_inf_nan)
		{
			dX = new_dX;
			dY = new_dY;
			length_x = length(dX);
			length_y = length(dY);
		}
	}

	bool is_major_x = length_x > length_y;
	float length_major = is_major_x ? length_x : length_y;
	float length_minor = is_major_x ? length_y : length_x;

	float aniso_ratio;
	float length_lod;
	vec2 aniso_line;
	if (length_major <= 1.0f)
	{
		aniso_ratio = 1.0f;
		length_lod = length_major;
		aniso_line = vec2(0.0f, 0.0f);
	}
	else
	{
		vec2 aniso_line_dir = is_major_x ? dX : dY;

		aniso_ratio = min(length_major / length_minor, Af);
		length_lod = length_major / aniso_ratio;

		if (length_lod < 1.0f)
			aniso_ratio = max(1.0f, aniso_ratio * length_lod);

		aniso_ratio = round(aniso_ratio);

		aniso_line = aniso_line_dir * 0.5f * (1.0f / sz);
	}

	float lod = (Flags & 64u) != 0u ? log2(length_lod) : 0.0f;

	vec4 colour;
	if (aniso_ratio == 1.0f)
		colour = textureLod(Texture, uv, lod);
	else
	{
		vec4 num = vec4(0.0f, 0.0f, 0.0f, 0.0f);
		vec2 segment = (2.0f * aniso_line) / aniso_ratio;
		for (int i = 0; i < aniso_ratio; i++)
		{
			vec2 d = -aniso_line + (0.5f + i) * segment;
			vec2 uv_sample = uv + d;
			vec4 sample_colour = textureLod(Texture, uv_sample, lod);
			num += sample_colour;
		}

		colour = num / aniso_ratio;
	}
	return colour;
}

vec4 sample_color(vec2 st)
{
	vec2 uv = st * STScale;
	vec4 t;
	if (Af > 1.0f)
		t = sample_c_af(uv);
	else if ((Flags & 64u) != 0u)
		t = texture(Texture, uv);
	else
		t = textureLod(Texture, uv, 0);
	return trunc(t * 255.0f + 0.05f);
}

vec4 ps_color()
{
	vec4 C = vertex_colour();
	vec4 C_out;
	if (Tfx == 4u)
	{
		// no texture (tfx.glsl's TFX 4): the vertex colour, unclamped
		C_out = C;
	}
	else
	{
		vec2 st = (Flags & 128u) != 0u ? v_t.xy : v_t.xy / v_t.w; // FST: tfx.glsl's ti.xy (UV x TextureScale)
		vec4 T = sample_color(st);

		// tfx (tfx.glsl's): MODULATE, or HIGHLIGHT2 (the vertex alpha added to the colour, the texture's alpha); TCC 0: the
		// vertex alpha
		C_out = trunc((C * T) / 128.0f);
		if ((Tfx & 7u) == 3u)
		{
			C_out.rgb = C_out.rgb + C.a;
			C_out.a = T.a;
		}
		if ((Tfx & 8u) != 0u)
			C_out.a = C.a;
		C_out = min(C_out, 255.0f);
	}

	if ((Flags & 32u) != 0u)
		C_out.rgb = trunc(mix(FogColor_AREF.rgb, C_out.rgb, (v_t.z * 255.0f) / 256.0f));
	return C_out;
}

void main()
{
	float input_z = gl_FragCoord.z;
	if ((Flags & 4u) != 0u)
		input_z = floor(input_z * exp2(32.0f)) * exp2(-32.0f);

	vec4 C = ps_color();

	if (Atst == 1u)
	{
		if (!(C.a >= FogColor_AREF.a))
			discard;
	}
	else if (Atst == 2u)
	{
		if (C.a >= FogColor_AREF.a)
			discard;
	}

	float As = C.a / 128.0f;

	if (BlendS == 1u)
	{
		// (Cs - Cd) As + Cd: tfx.glsl's BLEND_MIX 1 (C clamped to 1), its fixed-function rest as ONE / 1 - As
		C.rgb = ((C.rgb * min(As, 1.0f)) - (124.0f / 256.0f));
		C.rgb = clamp(C.rgb, vec3(0.0f), vec3(255.0f));
	}
	else if (BlendS == 2u || BlendS == 7u)
	{
		// Cs As + Cd, Cd - Cs As: the shader's trunc(Cs As), then ONE / ONE
		C.rgb = trunc(C.rgb * As);
		C.rgb = clamp(C.rgb, vec3(0.0f), vec3(255.0f));
	}
	else if (BlendS == 3u)
	{
		// Cd As + Cd: DST_COLOR / ONE with the colour = As
		C.rgb = vec3(As * 255.0f);
	}
	else if (BlendS == 5u || BlendS == 6u)
	{
		const vec3 Cd = floor(texelFetch(Under, ivec2(gl_FragCoord.xy), 0).rgb * 255.0f + 0.5f);
		C.rgb = clamp(floor((BlendS == 5u ? C.rgb - Cd : Cd - C.rgb) * trunc(C.a) / 128.0f) + Cd, vec3(0.0f), vec3(255.0f));
	}
	else if (BlendS == 8u)
	{
		// (Cd - 0) As + Cd: tfx.glsl's SW_BLEND trunc((A - B) C + D), Cd from the copy
		const vec3 Cd = floor(texelFetch(Under, ivec2(gl_FragCoord.xy), 0).rgb * 255.0f + 0.5f);
		C.rgb = clamp(floor(Cd * trunc(C.a) / 128.0f) + Cd, vec3(0.0f), vec3(255.0f));
	}

	o_col0.rgb = C.rgb / 255.0f;
	if (BlendS == 1u || BlendS == 4u)
		o_col0.a = As; // the factor; the stored alpha comes from the blend's alpha channel
	else if ((Flags & 16u) != 0u)
		o_col0.a = C.a / 128.0f;
	else
		o_col0.a = C.a / 255.0f;

#if defined(WRITE_DEPTH)
	if ((Flags & 8u) != 0u)
		input_z = min(input_z, MaxDepthPS);
	gl_FragDepth = input_z;
#endif
}

#endif // FRAGMENT_SHADER
