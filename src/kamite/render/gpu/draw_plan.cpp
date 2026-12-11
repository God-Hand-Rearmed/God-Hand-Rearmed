// The swap's step 3, part 2: a draw of the frame list made into a plan (draw_plan.h). The order and the arithmetic are the
// live native draw's (compat/NativeRender.cpp Derive, compat/NativeRenderVK.cpp Draw), which itself is PCSX2's GSRendererHW's
// for these paths: proven equal to the GS's pictures (rung5-map.md). Each step names its original.
#include "kamite/render/gpu/draw_plan.h"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace kamite::gpu
{
	namespace
	{
		using ListVertex = ps2x::gs::frame::Vertex;

		// ---- the GS's vertex queue (GSState::VertexKick for strips and fans, as compat/NativeRenderVK.cpp KickOne) ----
		struct StripQueue
		{
			u32 head = 0, tail = 0, next = 0, xy_tail = 0;
			s32 ring[4][2] = {};
			s32 xyhead[2] = {};
		};

		struct Queue
		{
			std::vector<Vtx> buf; // [0, tail): what FlushPrim's buffer holds
			std::vector<u16> idx; // the kept triangles
			u32 next = 0, tail = 0;
		};

		Vtx ToVtx(const ListVertex& r)
		{
			Vtx v;
			u32 q = r.q;
			if (q == 0)
				q = 0x00800000u; // the GS's handler: Q 0 is FLT_MIN
			v.s = std::bit_cast<float>(r.s);
			v.t = std::bit_cast<float>(r.t);
			v.rgba = r.rgba;
			v.q = std::bit_cast<float>(q);
			v.xy = static_cast<u32>(r.x) | static_cast<u32>(r.y) << 16;
			v.z = r.z & 0x00FFFFFFu;
			v.uv = r.uv;
			v.fog = r.fog;
			return v;
		}

		void KickOne(StripQueue& q, Vtx* buf, std::vector<u16>& idx, const Vtx& v, bool adc, s32 x, s32 y, const s32 cull[4],
			bool nativeres, bool fan)
		{
			buf[q.tail] = v;
			q.ring[q.xy_tail & 3][0] = x;
			q.ring[q.xy_tail & 3][1] = y;
			if (fan && q.tail == q.head)
			{
				q.xyhead[0] = x;
				q.xyhead[1] = y;
			}
			q.tail++;
			q.xy_tail++;
			if (q.tail - q.head < 3)
				return;
			bool skip = adc;
			if (!skip)
			{
				const s32* v0 = q.ring[(q.xy_tail - 1) & 3];
				const s32* v1 = q.ring[(q.xy_tail - 2) & 3];
				const s32* v2 = fan ? q.xyhead : q.ring[(q.xy_tail - 3) & 3];
				s32 b[4] = {std::min({v0[0], v1[0], v2[0]}), std::min({v0[1], v1[1], v2[1]}), std::max({v0[0], v1[0], v2[0]}),
					std::max({v0[1], v1[1], v2[1]})};
				if (nativeres)
				{
					b[0] = (b[0] + 0xF) & ~0xF;
					b[1] = (b[1] + 0xF) & ~0xF;
					b[2] = ((b[2] - 1) & ~0xF) + 1;
					b[3] = ((b[3] - 1) & ~0xF) + 1;
				}
				else
				{
					if ((b[2] & 0xF) == 0)
						b[2] -= 1;
					if ((b[3] & 0xF) == 0)
						b[3] -= 1;
				}
				const s32 ex[4] = {b[0], b[1], b[2] + 1, b[3] + 1};
				const s32 in[4] = {std::max(ex[0], cull[0]), std::max(ex[1], cull[1]), std::min(ex[2], cull[2]), std::min(ex[3], cull[3])};
				bool test = !(in[0] < in[2] && in[1] < in[3]);
				test |= !(b[0] < b[2] && b[1] < b[3]);
				const auto eq = [](const s32* a, const s32* c) { return a[0] == c[0] && a[1] == c[1]; };
				test |= eq(v0, v1) || eq(v1, v2) || eq(v0, v2);
				skip = test;
			}
			if (skip)
			{
				if (!fan)
					q.head++;
				return;
			}
			if (fan)
			{
				idx.push_back(static_cast<u16>(q.head));
				idx.push_back(static_cast<u16>(q.tail - 2));
				idx.push_back(static_cast<u16>(q.tail - 1));
				q.next = q.tail;
				return;
			}
			if (q.next < q.head)
			{
				buf[q.next + 0] = buf[q.head + 0];
				buf[q.next + 1] = buf[q.head + 1];
				buf[q.next + 2] = buf[q.head + 2];
				q.head = q.next;
				q.tail = q.next + 3;
			}
			idx.push_back(static_cast<u16>(q.head + 0));
			idx.push_back(static_cast<u16>(q.head + 1));
			idx.push_back(static_cast<u16>(q.head + 2));
			q.head++;
			q.next = q.head + 2;
		}

		// The draw's queue from its kicks: each PRIM write restarts it as GSState::ApplyPRIM does (no indices yet: from 0;
		// else after the last kept vertex). False: a kick the strip / fan queue doesn't take (lists, lines, points).
		bool BuildQueue(const ListVertex* k, u32 n, s32 xo, s32 yo, const s32 cull[4], bool nativeres, Queue& out)
		{
			out.buf.assign(static_cast<size_t>(n) + 3u, Vtx{});
			out.idx.clear();
			StripQueue q;
			bool fan = false;
			for (u32 i = 0; i < n; i++)
			{
				const u8 flags = k[i].pad[0];
				const u32 type = (flags >> ps2x::gs::frame::kKickTypeShift) & 7u;
				if (type != 4u && type != 5u)
					return false;
				if (i == 0 || (flags & ps2x::gs::frame::kKickRestart))
				{
					if (out.idx.empty())
						q.next = 0;
					q.head = q.tail = q.next;
					fan = type == 5u;
				}
				const Vtx v = ToVtx(k[i]);
				KickOne(q, out.buf.data(), out.idx, v, (flags & ps2x::gs::frame::kKickAdc) != 0, static_cast<s32>(k[i].x) - xo,
					static_cast<s32>(k[i].y) - yo, cull, nativeres, fan);
			}
			out.next = q.next;
			out.tail = q.tail;
			out.buf.resize(q.tail);
			return true;
		}

		// GSVertexTrace::CorrectDepthTrace (triangles): over the drawn vertices, [0, next) (the GS's KamiteTraceVertices)
		bool ZBitsConst(const std::vector<Vtx>& buf, u32 tail)
		{
			if (tail == 0)
				return true;
			const u32 z0 = buf[0].z;
			u32 z = z0;
			for (u32 i = 0; i < tail; i++)
				z = (z0 & 1) ? (z & buf[i].z) : (z | buf[i].z);
			return z == z0;
		}

		// ---- the vertex trace (GSVertexTrace::Update with FindMinMax for triangles) ----
		struct Trace
		{
			float pmin[4], pmax[4]; // x, y (pixels, XYOFFSET removed), z, fog
			float tmin[4], tmax[4]; // s / q * width, t / q * height, q, q
			int cmin[4], cmax[4];
			struct
			{
				u32 rgba = 0; // 4 bits a channel (0xFFFF: all equal)
				bool x = false, y = false, z = false, f = false, s = false, t = false, q = false;
			} eq;
			bool linear = false;     // m_filter.opt_linear
			bool real_linear = false;
			struct
			{
				int min = 0, max = 255, depth_min = 0, depth_max = 255;
				bool valid = false;
			} alpha;
		};

		void FindMinMax(const std::vector<Vtx>& buf, const std::vector<u16>& idx, Prim prim, Tex0 tex0, u64 xyoffset, Trace& t)
		{
			const bool iip = prim.IIP(), tme = prim.TME(), fst = tme && prim.FST();
			const bool color = !(prim.TME() && tex0.TFX() == TFX_DECAL && tex0.TCC());
			float tmin[4] = {FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX}, tmax[4] = {-FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX};
			u8 cmin[4] = {255, 255, 255, 255}, cmax[4] = {0, 0, 0, 0};
			u32 pmin[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}, pmax[4] = {0, 0, 0, 0};
			for (size_t i = 0; i < idx.size(); i++)
			{
				const Vtx& v = buf[idx[i]];
				const bool provoking = (i % 3) == 2; // a flat triangle's colour is its last vertex's
				if (color && (iip || provoking))
					for (int c = 0; c < 4; c++)
					{
						const u8 b = static_cast<u8>(v.rgba >> (8 * c));
						cmin[c] = std::min(cmin[c], b);
						cmax[c] = std::max(cmax[c], b);
					}
				if (tme)
				{
					float st[4];
					if (!fst)
					{
						st[0] = v.s / v.q;
						st[1] = v.t / v.q;
						st[2] = v.q;
						st[3] = v.q;
					}
					else
					{
						st[0] = st[2] = static_cast<float>(v.uv & 0xFFFFu);
						st[1] = st[3] = static_cast<float>(v.uv >> 16);
					}
					for (int c = 0; c < 4; c++)
					{
						if (st[c] != st[c])
							continue; // NaN: not taken
						tmin[c] = std::min(tmin[c], st[c]);
						tmax[c] = std::max(tmax[c], st[c]);
					}
				}
				const u32 p[4] = {v.xy & 0xFFFFu, v.xy >> 16, v.z, v.fog};
				for (int c = 0; c < 4; c++)
				{
					pmin[c] = std::min(pmin[c], p[c]);
					pmax[c] = std::max(pmax[c], p[c]);
				}
			}
			const float ox = static_cast<float>(static_cast<u32>(xyoffset)), oy = static_cast<float>(static_cast<u32>(xyoffset >> 32));
			t.pmin[0] = (static_cast<float>(static_cast<s32>(pmin[0])) - ox) * (1.0f / 16);
			t.pmin[1] = (static_cast<float>(static_cast<s32>(pmin[1])) - oy) * (1.0f / 16);
			t.pmax[0] = (static_cast<float>(static_cast<s32>(pmax[0])) - ox) * (1.0f / 16);
			t.pmax[1] = (static_cast<float>(static_cast<s32>(pmax[1])) - oy) * (1.0f / 16);
			t.pmin[2] = static_cast<float>(pmin[2]);
			t.pmax[2] = static_cast<float>(pmax[2]);
			t.pmin[3] = static_cast<float>(static_cast<s32>(pmin[3]));
			t.pmax[3] = static_cast<float>(static_cast<s32>(pmax[3]));
			if (tme)
			{
				const float s[4] = {fst ? 1.0f / 16 : static_cast<float>(1 << tex0.TW()), fst ? 1.0f / 16 : static_cast<float>(1 << tex0.TH()),
					1.0f, 1.0f};
				for (int c = 0; c < 4; c++)
				{
					t.tmin[c] = tmin[c] * s[c];
					t.tmax[c] = tmax[c] * s[c];
				}
			}
			else
				for (int c = 0; c < 4; c++)
					t.tmin[c] = t.tmax[c] = 0.0f;
			for (int c = 0; c < 4; c++)
			{
				t.cmin[c] = color ? cmin[c] : 0;
				t.cmax[c] = color ? cmax[c] : 0;
			}
		}

		void TraceUpdate(const Queue& q, Prim prim, Tex0 tex0, Tex1 tex1, Test test, u64 xyoffset, int texture_filtering, Trace& t)
		{
			FindMinMax(q.buf, q.idx, prim, tex0, xyoffset, t);
			t.eq.rgba = 0;
			for (int c = 0; c < 4; c++)
				if (t.cmin[c] == t.cmax[c])
					t.eq.rgba |= 0xFu << (4 * c);
			t.eq.x = t.pmin[0] == t.pmax[0];
			t.eq.y = t.pmin[1] == t.pmax[1];
			t.eq.z = t.pmin[2] == t.pmax[2];
			t.eq.f = t.pmin[3] == t.pmax[3];
			t.eq.s = t.tmin[0] == t.tmax[0];
			t.eq.t = t.tmin[1] == t.tmax[1];
			t.eq.q = t.tmin[2] == t.tmax[2];
			t.alpha.valid = false;
			if (test.ZTE() && test.ZTST() > ZTST_ALWAYS && t.eq.z)
				t.eq.z = ZBitsConst(q.buf, q.next);
			if (prim.TME())
			{
				const bool mmag = tex1.IsMagLinear();
				bool linear = mmag;
				if (tex1.MXL() != 0)
					linear = mmag; // MXL > 0 (mipmaps) never reaches here: G_TEXTURE
				t.real_linear = linear;
				switch (texture_filtering)
				{
					case 0: t.linear = false; break;   // Nearest
					case 1: t.linear = true; break;    // Forced
					case 3: t.linear = true; break;    // Forced but sprites (triangles here)
					default: t.linear = linear; break; // PS2
				}
			}
		}

		// PCSX2's kInvalidAlphaMinMax
		constexpr int kInvalidAlphaMinMax = 500;

		// GSClut::GetAlphaMinMax32 over the palette the draw reads
		void PaletteAlpha(const u32* pal, u32 count, Tex0 tex0, Texa texa, int& amin, int& amax)
		{
			if (Psm(tex0.CPSM()).trbpp == 24 && !texa.AEM())
			{
				amin = amax = static_cast<int>(texa.TA0());
				return;
			}
			amin = 255, amax = 0;
			for (u32 i = 0; i < count; i++)
			{
				const int a = static_cast<int>(pal[i] >> 24);
				amin = std::min(amin, a);
				amax = std::max(amax, a);
			}
		}

		struct Derive
		{
			Prim prim;
			Tex0 tex0;   // the context's (ctx)
			Test test;   // ctx
			Alpha alpha; // ctx
			Frame frame; // ctx
			Texa texa;
			Trace& t;
			const Queue& q;
			// GSRendererHW's m_cached_ctx (the registers Draw changes as it goes)
			struct
			{
				Tex0 TEX0;
				Texa TEXA;
				Clamp CLAMP;
				Test TEST;
				Frame FRAME;
				Zbuf ZBUF;
				bool DepthWrite() const
				{
					if (TEST.ATE() && TEST.ATST() == ATST_NEVER && TEST.AFAIL() != AFAIL_ZB_ONLY)
						return false;
					if (TEST.ZTE() && TEST.ZTST() == ZTST_NEVER)
						return false;
					return !ZBUF.ZMSK() && TEST.ZTE();
				}
			} cc;
			const u32* pal = nullptr;
			u32 pal_count = 0;
			bool scanmsk2 = false;

			int TestBit(u64 v, u32 at) const { return static_cast<int>((v >> at) & 1u); }

			void CalcAlpha(int tex_alpha_min, int tex_alpha_max)
			{
				if (t.alpha.valid && tex_alpha_min == 0 && tex_alpha_max == 255)
					return;
				int min = tex_alpha_min, max = std::min(tex_alpha_max, 255);
				int ax = t.cmin[3], ay = 0, az = t.cmax[3], aw = 0;
				if (prim.TME() && tex0.TCC())
				{
					switch (Psm(tex0.PSM()).fmt)
					{
						case 0:
							ay = min, aw = max;
							break;
						case 1:
							ay = (tex_alpha_max < kInvalidAlphaMinMax) ? min : (texa.AEM() ? 0 : static_cast<int>(texa.TA0()));
							aw = (tex_alpha_max < kInvalidAlphaMinMax) ? max : static_cast<int>(texa.TA0());
							break;
						case 2:
							ay = (tex_alpha_max < kInvalidAlphaMinMax) ? min : (texa.AEM() ? 0 : static_cast<int>(std::min(texa.TA0(), texa.TA1())));
							aw = (tex_alpha_max < kInvalidAlphaMinMax) ? max : static_cast<int>(std::max(texa.TA0(), texa.TA1()));
							break;
						case 3:
							if (tex_alpha_max < kInvalidAlphaMinMax)
								ay = min, aw = max;
							else
							{
								int amin = 0, amax = 0;
								if (pal)
									PaletteAlpha(pal, pal_count, tex0, texa, amin, amax);
								ay = amin, aw = amax;
							}
							break;
						default:
							break;
					}
					switch (tex0.TFX())
					{
						case TFX_MODULATE:
							ax = std::min((ax * ay) >> 7, 0xff);
							az = std::min((az * aw) >> 7, 0xff);
							break;
						case TFX_DECAL:
							ax = ay, az = aw;
							break;
						case TFX_HIGHLIGHT:
							ax = std::min(ax + ay, 0xff);
							az = std::min(az + aw, 0xff);
							break;
						case TFX_HIGHLIGHT2:
							ax = ay, az = aw;
							break;
						default:
							break;
					}
				}
				min = ax;
				max = az;
				t.alpha.min = min;
				t.alpha.max = max;
				t.alpha.depth_min = min;
				t.alpha.depth_max = max;
				t.alpha.valid = true;
			}
			auto& Alpha_()
			{
				if (!t.alpha.valid)
					CalcAlpha(0, kInvalidAlphaMinMax);
				return t.alpha;
			}
			void CorrectATEAlpha(u32 atst, int aref)
			{
				auto& am = Alpha_();
				int amin = am.min, amax = am.max;
				switch (atst)
				{
					case ATST_LESS:
						amin = std::min(amin, std::max(aref - 1, amin));
						amax = std::min(amax, std::max(aref - 1, amin));
						break;
					case ATST_LEQUAL:
						amin = std::min(amin, std::max(aref, amin));
						amax = std::min(amax, std::max(aref, amin));
						break;
					case ATST_EQUAL:
						amax = aref;
						amin = aref;
						break;
					case ATST_GEQUAL:
						amax = std::max(amax, std::min(aref, amax));
						amin = std::max(amin, std::min(aref, amax));
						break;
					case ATST_GREATER:
						amax = std::max(amax, std::min(aref + 1, amax));
						amin = std::max(amin, std::min(aref + 1, amax));
						break;
					default:
						break;
				}
				t.alpha.min = amin;
				t.alpha.max = amax;
			}
			// GSState::TryAlphaTest (on the context's TEST / FRAME)
			bool TryAlpha(u32& fm, u32& zm)
			{
				if (test.ATST() == ATST_ALWAYS)
					return true;
				const u32 framemask = Psm(frame.PSM()).fmsk;
				const u32 framemaskalpha = framemask & 0xFF000000u;
				const u32 fail_type = test.GetAFAIL(frame.PSM());
				switch (fail_type)
				{
					case AFAIL_KEEP: break;
					case AFAIL_FB_ONLY:
						if (zm == 0xFFFFFFFFu)
							return true;
						break;
					case AFAIL_ZB_ONLY:
						if ((fm & framemask) == framemask)
							return true;
						break;
					case AFAIL_RGB_ONLY:
						if (zm == 0xFFFFFFFFu && (fm & framemaskalpha) == framemaskalpha)
							return true;
						break;
					default: break;
				}
				enum { UNKNOWN, ALL_PASS, ALL_FAIL } result, depth_result;
				if (test.ATST() == ATST_NEVER)
				{
					result = ALL_FAIL;
					depth_result = ALL_FAIL;
				}
				else
				{
					auto& am = Alpha_();
					const int aref = static_cast<int>(test.AREF());
					const auto get = [&](int amin, int amax) {
						switch (test.ATST())
						{
							case ATST_NEVER: return ALL_FAIL;
							case ATST_ALWAYS: return ALL_PASS;
							case ATST_LESS: return amax < aref ? ALL_PASS : amin >= aref ? ALL_FAIL : UNKNOWN;
							case ATST_LEQUAL: return amax <= aref ? ALL_PASS : amin > aref ? ALL_FAIL : UNKNOWN;
							case ATST_EQUAL: return (amin == aref && amax == aref) ? ALL_PASS : (amin > aref || amax < aref) ? ALL_FAIL : UNKNOWN;
							case ATST_GEQUAL: return amin >= aref ? ALL_PASS : amax < aref ? ALL_FAIL : UNKNOWN;
							case ATST_GREATER: return amin > aref ? ALL_PASS : amax <= aref ? ALL_FAIL : UNKNOWN;
							case ATST_NOTEQUAL: return (amin == aref && amax == aref) ? ALL_FAIL : (amin > aref || amax < aref) ? ALL_PASS : UNKNOWN;
							default: return UNKNOWN;
						}
					};
					result = get(am.min, am.max);
					depth_result = (result != UNKNOWN) ? result : get(am.depth_min, am.depth_max);
				}
				const u32 fail_fm = (result == ALL_FAIL) ? 0xffffffffu : 0x0u;
				const u32 fail_zm = (depth_result == ALL_FAIL) ? 0xffffffffu : 0x0u;
				switch (fail_type)
				{
					case AFAIL_KEEP: fm |= fail_fm; zm |= fail_zm; break;
					case AFAIL_FB_ONLY: zm |= fail_zm; break;
					case AFAIL_ZB_ONLY: fm |= fail_fm; break;
					case AFAIL_RGB_ONLY: fm |= (fail_fm & 0xff000000u); zm |= fail_zm; break;
					default: break;
				}
				return result != UNKNOWN;
			}
			bool NeedsBlending() const
			{
				const u32 temp_fbmask = (Psm(cc.FRAME.PSM()).bpp == 16) ? 0x00F8F8F8u : 0x00FFFFFFu;
				return prim.ABE() && !((cc.FRAME.FBMSK() & temp_fbmask) == temp_fbmask);
			}
			bool IsRTWritten()
			{
				const Test T = cc.TEST;
				if (T.ATE() && T.ATST() == ATST_NEVER && T.AFAIL() == AFAIL_ZB_ONLY)
					return false;
				const u32 written_bits = (~cc.FRAME.FBMSK() & Psm(cc.FRAME.PSM()).fmsk);
				const Alpha A = alpha;
				return ((written_bits & 0xFF000000u) != 0) ||
					   (((written_bits & 0x00FFFFFFu) != 0) &&
						   (!prim.ABE() || A.D() != 1 ||
							   (A.A() != A.B() && (A.C() == 1 || (A.C() == 2 && A.FIX() != 0) || (A.C() == 0 && Alpha_().max != 0)))));
			}
			bool DepthAlwaysPassing() const
			{
				const u32 max_z = (0xFFFFFFFFu >> (Psm(cc.ZBUF.PSM()).fmt * 8));
				return (!cc.TEST.ZTE() || cc.TEST.ZTST() <= ZTST_ALWAYS) ||
					   (cc.TEST.ZTST() == ZTST_GEQUAL && t.eq.z && std::min(q.buf[0].z, max_z) == max_z);
			}
			bool UsingCs()
			{
				const Alpha A = alpha;
				const bool blend_zero = (A.A() == A.B() || (A.C() == 2 && A.FIX() == 0) || (A.C() == 0 && Alpha_().max == 0));
				return (NeedsBlending() && ((A.IsUsingCs() && !blend_zero) || A.D() == 0));
			}
			bool UsingAs() { return NeedsBlending() && alpha.IsUsingAs() && Alpha_().max != 0; }
			bool IsOpaque()
			{
				if (prim.AA1())
					return false;
				if (!prim.ABE())
					return true;
				const u32 fmsk = Psm(frame.PSM()).fmsk;
				if ((frame.FBMSK() & fmsk) == (fmsk & 0x00FFFFFFu))
					return true;
				int amin = 0, amax = 0xff;
				if (alpha.A() != alpha.B())
				{
					if (alpha.C() == 0)
					{
						amin = Alpha_().min;
						amax = Alpha_().max;
					}
					else if (alpha.C() == 1)
					{
						if (frame.PSM() == 0x01 || frame.PSM() == 0x31)
							amin = amax = 0x80;
					}
					else if (alpha.C() == 2)
						amin = amax = static_cast<int>(alpha.FIX());
				}
				return alpha.IsOpaque(amin, amax);
			}
			bool AnyPixelsDiscarded() const
			{
				return scanmsk2 || (cc.TEST.ATE() && cc.TEST.GetAFAIL(cc.FRAME.PSM()) != AFAIL_FB_ONLY && cc.TEST.ATST() != ATST_ALWAYS) ||
					   (cc.TEST.DATE() && cc.FRAME.PSM() != 0x01) || !DepthAlwaysPassing();
			}
			bool DiscardingDstAlpha() const
			{
				return ((!prim.ABE() || alpha.C() != 1) && ((cc.FRAME.FBMSK() & Psm(cc.FRAME.PSM()).fmsk) & 0xFF000000u) == 0) &&
					   (!cc.TEST.ATE() || !(cc.TEST.ATST() == ATST_NEVER && cc.TEST.AFAIL() == AFAIL_RGB_ONLY && cc.FRAME.PSM() == 0));
			}
		};

		// pcsx2gs::TrianglesAreQuads (PCSX2's GSState.cpp VerticesAreQuads<false> with AreTrianglesQuad<0, 0>): two triangles
		// making any quad, or more in pairs of axis-aligned quads that line up edge to edge
		struct TriOrder
		{
			u32 a, b, c;
		};
		constexpr u8 kTriCmpLut[16] = {0 | (0 << 2), 2 | (0 << 2), 1 | (5 << 2), 2 | (0 << 2), 2 | (1 << 2), 2 | (0 << 2), 0 | (4 << 2),
			0 | (4 << 2), 1 | (3 << 2), 0 | (2 << 2), 1 | (3 << 2), 0 | (2 << 2), 2 | (1 << 2), 0 | (2 << 2), 0 | (4 << 2), 0 | (2 << 2)};
		constexpr u8 kTriOrderBC[6][2] = {{1, 2}, {2, 1}, {0, 2}, {2, 0}, {0, 1}, {1, 0}};
		TriOrder FinalOrder(u8 value)
		{
			const u32 order = static_cast<u32>(value) >> 2;
			return {order >> 1, kTriOrderBC[order][0], kTriOrderBC[order][1]};
		}
		bool TrianglesRight(const Vtx* v, const u16* i0, const u16* i1, TriOrder& t0, TriOrder& t1)
		{
			const auto X = [&](const u16* i, int k) { return v[i[k]].X(); };
			const auto Y = [&](const u16* i, int k) { return v[i[k]].Y(); };
			const auto cmp = [&](const u16* i) {
				return (X(i, 0) == X(i, 1) ? 1 : 0) | (Y(i, 0) == Y(i, 1) ? 2 : 0) | (X(i, 0) == X(i, 2) ? 4 : 0) | (Y(i, 0) == Y(i, 2) ? 8 : 0);
			};
			const int cmp0 = cmp(i0), cmp1 = cmp(i1);
			const int cmp2 = (X(i0, 1) == X(i0, 2) ? 1 : 0) | (Y(i0, 1) == Y(i0, 2) ? 2 : 0) | (X(i1, 1) == X(i1, 2) ? 4 : 0) |
							 (Y(i1, 1) == Y(i1, 2) ? 8 : 0);
			if (!cmp0 || !cmp1)
				return false;
			const u8 c0 = kTriCmpLut[cmp0], c1 = kTriCmpLut[cmp1];
			const int required = (c0 & 3) | ((c1 & 3) << 2);
			if ((cmp2 & required) != required)
				return false;
			t0 = FinalOrder(c0);
			t1 = FinalOrder(c1);
			return true;
		}
		bool TrianglesQuad(const Vtx* v, const u16* i0, const u16* i1, TriOrder& t0, TriOrder& t1)
		{
			if (!TrianglesRight(v, i0, i1, t0, t1))
				return false;
			return v[i0[t0.a]].xy == v[i1[t1.c]].xy && v[i0[t0.c]].xy == v[i1[t1.a]].xy;
		}
		bool TrianglesQuadNonAA(const Vtx* vin, const u16* i0, const u16* i1)
		{
			const u32 v0[3] = {vin[i0[0]].xy, vin[i0[1]].xy, vin[i0[2]].xy};
			const u32 v1[3] = {vin[i1[0]].xy, vin[i1[1]].xy, vin[i1[2]].xy};
			for (int i = 0; i < 3; i++)
				for (int j = 0; j < 3; j++)
				{
					const u32 a0 = v0[i], a1 = v0[(i + 1) % 3], b0 = v1[j], b1 = v1[(j + 1) % 3];
					const bool same = a0 == b0 && a1 == b1, reversed = a0 == b1 && a1 == b0;
					if ((same && !(a0 == b1) && !(a1 == b0)) || (reversed && !(a0 == b0) && !(a1 == b1)))
					{
						const int xs0 = static_cast<int>(v0[i] & 0xFFFF), ys0 = static_cast<int>(v0[i] >> 16);
						const int xs1 = static_cast<int>(v0[(i + 1) % 3] & 0xFFFF), ys1 = static_cast<int>(v0[(i + 1) % 3] >> 16);
						const int xn0 = static_cast<int>(v0[(i + 2) % 3] & 0xFFFF), yn0 = static_cast<int>(v0[(i + 2) % 3] >> 16);
						const int xn1 = static_cast<int>(v1[(j + 2) % 3] & 0xFFFF), yn1 = static_cast<int>(v1[(j + 2) % 3] >> 16);
						const int dxs = xs1 - xs0, dys = ys1 - ys0;
						const int cross0 = (xn0 - xs0) * dys - (yn0 - ys0) * dxs;
						const int cross1 = (xn1 - xs0) * dys - (yn1 - ys0) * dxs;
						return (cross0 < 0) != (cross1 < 0);
					}
				}
			return false;
		}
		bool TrianglesAreQuads(const std::vector<Vtx>& buf, const std::vector<u16>& idx)
		{
			const size_t count = idx.size();
			if (count % 6 != 0)
				return false;
			if (count == 6)
				return TrianglesQuadNonAA(buf.data(), &idx[0], &idx[3]);
			int prev[4] = {};
			for (size_t i = 0; i < count; i += 6)
			{
				TriOrder t0, t1;
				if (!TrianglesQuad(buf.data(), &idx[i], &idx[i + 3], t0, t1))
					return false;
				const Vtx& c0 = buf[idx[i + t0.b]];
				const Vtx& c1 = buf[idx[i + 3 + t1.b]];
				const int bbox[4] = {std::min<int>(c0.X(), c1.X()), std::min<int>(c0.Y(), c1.Y()), std::max<int>(c0.X(), c1.X()),
					std::max<int>(c0.Y(), c1.Y())};
				if (i > 0)
				{
					const bool valign = bbox[0] == prev[0] && bbox[2] == prev[2];
					const bool halign = bbox[1] == prev[1] && bbox[3] == prev[3];
					const int vadj = (bbox[1] == prev[3] ? 1 : 0) | (bbox[3] == prev[1] ? 2 : 0);
					const int hadj = (bbox[0] == prev[2] ? 1 : 0) | (bbox[2] == prev[0] ? 2 : 0);
					const bool adjacent = (halign && (hadj == 1 || hadj == 2)) || (valign && (vadj == 1 || vadj == 2));
					if (!adjacent)
						return false;
				}
				std::memcpy(prev, bbox, sizeof(prev));
			}
			return true;
		}

		// GSState::PrimitiveOverlap for triangles without AA1: 3 vertices, or two triangles making a quad, cannot overlap
		bool NoOverlap(const Queue& k)
		{
			if (k.next < 4)
				return true;
			if (k.idx.size() != 6)
				return false;
			const auto xy = [&k](u16 i) { return k.buf[i].xy; };
			const u32 v0[3] = {xy(k.idx[0]), xy(k.idx[1]), xy(k.idx[2])};
			const u32 v1[3] = {xy(k.idx[3]), xy(k.idx[4]), xy(k.idx[5])};
			for (int i = 0; i < 3; i++)
				for (int j = 0; j < 3; j++)
				{
					const u32 a0 = v0[i], a1 = v0[(i + 1) % 3], b0 = v1[j], b1 = v1[(j + 1) % 3];
					if ((a0 == b0 && a1 == b1) || (a0 == b1 && a1 == b0))
					{
						const int xs0 = static_cast<int>(v0[(i + 0) % 3] & 0xFFFF), ys0 = static_cast<int>(v0[(i + 0) % 3] >> 16);
						const int xs1 = static_cast<int>(v0[(i + 1) % 3] & 0xFFFF), ys1 = static_cast<int>(v0[(i + 1) % 3] >> 16);
						const int xn0 = static_cast<int>(v0[(i + 2) % 3] & 0xFFFF), yn0 = static_cast<int>(v0[(i + 2) % 3] >> 16);
						const int xn1 = static_cast<int>(v1[(j + 2) % 3] & 0xFFFF), yn1 = static_cast<int>(v1[(j + 2) % 3] >> 16);
						const int dxs = xs1 - xs0, dys = ys1 - ys0;
						const int cross0 = (xn0 - xs0) * dys - (yn0 - ys0) * dxs;
						const int cross1 = (xn1 - xs0) * dys - (yn1 - ys0) * dxs;
						return (cross0 < 0) != (cross1 < 0);
					}
				}
			return false;
		}

		// ---- Precise Depth (the port's own, in its PCSX2 GSRendererHW.cpp: PlanPreciseDepth / ApplyPreciseDepthPlan) ----
		struct DepthLine
		{
			double a = 0.0, b = 0.0;
			bool valid = false;
			double n = 0.0, sq = 0.0, sz = 0.0, sqq = 0.0, sqz = 0.0;
			u32 idle = 0;
		};
		struct PreciseState
		{
			DepthLine lines[4];
			u32 frame = 0xFFFFFFFFu;
			u32 order_tris = 0;
		};
		PreciseState g_pd;

		bool FitLine(double n, double sq, double sz, double sqq, double sqz, double& a, double& b)
		{
			const double mq = sq / n, mz = sz / n;
			const double var = sqq / n - mq * mq;
			if (!(var > 0.0))
				return false;
			b = (sqz / n - mq * mz) / var;
			a = mz - b * mq;
			return b > 0.0;
		}
		void PreciseNewFrame(u32 frame)
		{
			if (frame == g_pd.frame)
				return;
			g_pd.frame = frame;
			g_pd.order_tris = 0;
			for (DepthLine& line : g_pd.lines)
			{
				double a, b;
				if (line.n >= 32.0 && FitLine(line.n, line.sq, line.sz, line.sqq, line.sqz, a, b))
				{
					line.a = a;
					line.b = b;
					line.valid = true;
					line.idle = 0;
				}
				else if (++line.idle > 30)
					line.valid = false;
				line.n = line.sq = line.sz = line.sqq = line.sqz = 0.0;
			}
		}
		enum PlanKind : u8 { PD_NONE, PD_STEP_UP, PD_INTEGER_TIE, PD_LINE, PD_LINE_TIES };
		struct PdPlan
		{
			PlanKind kind = PD_NONE;
			u8 outcome = 1;
			bool tie = false;
			double a = 0.0, b = 0.0;
			u32 step_limit = 0xFFFFu;
			u32 order_first = 0;
		};
		PdPlan PlanPrecise(u32 frame, bool applies, const Vtx* verts, u32 n, u32 nindices, bool tie, bool pass_then_fail_in,
			u32 max_depth)
		{
			PdPlan plan;
			PreciseNewFrame(frame);
			plan.outcome = 1; // KM_DEPTH_NA
			if (!applies)
				return plan;
			plan.tie = tie;
			const auto integer_tie = [&](u8 reason) {
				plan.outcome = reason;
				plan.kind = plan.tie ? PD_INTEGER_TIE : PD_NONE;
				return plan;
			};
			const bool pass_then_fail = pass_then_fail_in && !plan.tie;
			const u32 triangles = nindices / 3;
			// in.nindices <= in.max_vertex_count: the GS's vertex buffer holds far more than 384 (128 triangles)
			const bool order_ties = pass_then_fail && triangles > 1 && triangles <= 128;
			if (pass_then_fail && !order_ties)
			{
				plan.outcome = 5;
				plan.kind = PD_STEP_UP;
				plan.step_limit = std::min<u32>(max_depth, 0xFFFFu);
				return plan;
			}
			double sq = 0.0, sz = 0.0, sqq = 0.0, sqz = 0.0;
			u32 zlo = 0xFFFFFFFFu, zhi = 0;
			for (u32 i = 0; i < n; i++)
			{
				const Vtx& v = verts[i];
				const float qv = v.q;
				if (v.z > 0xFFFFu || !(qv > 0.0f) || !std::isfinite(qv))
					return integer_tie(3);
				sq += qv;
				sz += v.z;
				sqq += static_cast<double>(qv) * qv;
				sqz += static_cast<double>(qv) * v.z;
				zlo = std::min(zlo, v.z);
				zhi = std::max(zhi, v.z);
			}
			const auto fits = [verts, n](double a, double b) {
				for (u32 i = 0; i < n; i++)
					if (std::abs(static_cast<double>(verts[i].z) - (a + b * verts[i].q)) > 1.0)
						return false;
				return true;
			};
			double own_a = 0.0, own_b = 0.0;
			const bool own = zhi - zlo >= 64 && FitLine(n, sq, sz, sqq, sqz, own_a, own_b) && fits(own_a, own_b);
			DepthLine* line = nullptr;
			for (DepthLine& candidate : g_pd.lines)
				if (candidate.valid && fits(candidate.a, candidate.b))
				{
					line = &candidate;
					break;
				}
			if (!line && own)
			{
				for (DepthLine& candidate : g_pd.lines)
					if (!candidate.valid)
					{
						line = &candidate;
						break;
					}
				if (!line)
					line = &g_pd.lines[3];
				*line = DepthLine{};
				line->a = own_a;
				line->b = own_b;
				line->valid = true;
			}
			else if (!line)
				return integer_tie(4);
			if (own)
			{
				line->n += n;
				line->sq += sq;
				line->sz += sz;
				line->sqq += sqq;
				line->sqz += sqz;
			}
			line->idle = 0;
			plan.a = line->a;
			plan.b = line->b;
			plan.outcome = order_ties ? 7 : 6;
			plan.kind = order_ties ? PD_LINE_TIES : PD_LINE;
			if (order_ties)
			{
				plan.order_first = g_pd.order_tris;
				g_pd.order_tris += nindices / 3u;
			}
			return plan;
		}
		void ApplyPrecise(const PdPlan& plan, std::vector<Vtx>& verts, u32 n, std::vector<u16>& idx)
		{
			switch (plan.kind)
			{
				case PD_NONE:
					return;
				case PD_STEP_UP:
					for (u32 i = 0; i < n; i++)
						verts[i].z = std::min<u32>(verts[i].z + 1u, plan.step_limit);
					return;
				case PD_INTEGER_TIE:
					for (u32 i = 0; i < n; i++)
						verts[i].z = static_cast<u32>(std::min<u64>(static_cast<u64>(verts[i].z) * 256u + 256u, 0xFFFFFFFFull));
					return;
				case PD_LINE:
				case PD_LINE_TIES:
				{
					const double top = plan.tie ? 256.0 : 0.0;
					for (u32 i = 0; i < n; i++)
					{
						const double z = (plan.a + plan.b * verts[i].q) * 256.0 + top;
						verts[i].z = static_cast<u32>(std::clamp(z + 0.5, 0.0, 16777215.0));
					}
					if (plan.kind == PD_LINE)
						return;
					const std::vector<Vtx> shared(verts.begin(), verts.begin() + n);
					const std::vector<u16> order(idx);
					verts.resize(order.size());
					idx.resize(order.size());
					for (size_t i = 0; i < order.size(); i++)
					{
						Vtx v = shared[order[i] < n ? order[i] : 0];
						const u32 lift = std::min<u32>(32u + 2u * (plan.order_first + static_cast<u32>(i / 3u)), 224u);
						v.z = std::min<u32>(v.z + lift, 16777215u);
						verts[i] = v;
						idx[i] = static_cast<u16>(i);
					}
					return;
				}
			}
		}

		enum AlphaResult : u8 { R_UNKNOWN, R_ALL_PASS, R_ALL_FAIL };
		AlphaResult AlphaRange(u32 atst, int aref, int amin, int amax)
		{
			switch (atst)
			{
				case ATST_NEVER: return R_ALL_FAIL;
				case ATST_ALWAYS: return R_ALL_PASS;
				case ATST_GEQUAL: return amin >= aref ? R_ALL_PASS : (amax < aref ? R_ALL_FAIL : R_UNKNOWN);
				case ATST_GREATER: return amin > aref ? R_ALL_PASS : (amax <= aref ? R_ALL_FAIL : R_UNKNOWN);
				default: return R_UNKNOWN;
			}
		}

		// GSVector4i(GSVector4) truncates; round<NearestInt> rounds half to even (cvtps)
		int RoundNear(float f) { return static_cast<int>(std::nearbyint(f)); }
	} // namespace

	Planner::Planner()
	{
		m_bookPage = {0x70u * 32u, 0xF8u * 32u, 0u, 0xFFFFFFFFu};
	}

	TargetBook& Planner::Book(u32 tbp0, bool depth)
	{
		if (depth)
			return m_books[1];
		if (tbp0 == m_bookPage[0])
			return m_books[0];
		if (tbp0 == m_bookPage[2])
			return m_books[2];
		m_bookPage[3] = tbp0;
		return m_books[3];
	}

	void Planner::VSync(bool merged)
	{
		++m_frame;
		if (merged)
			++m_sn;
	}

	void Planner::PreciseTouch()
	{
		if (m_set.precise_depth)
			PreciseNewFrame(m_frame);
	}

	void Planner::ScreenDrawn(u32 page, bool depth)
	{
		TargetBook& b = Book(page * 32u, depth);
		b.last_draw = m_sn;
	}

	Gap Planner::Make(const ps2x::gs::frame::State& st, const ps2x::gs::frame::Vertex* kicks, u32 nkicks, u8 programs,
		TexQuery texq, void* user, Plan& plan)
	{
		const auto gap = [this](Gap g) {
			++m_gaps[g];
			return g;
		};
		plan = Plan{};
		const Prim prim{st.prim};
		const Frame frame{st.frame};
		const Zbuf zbuf{st.zbuf}; // the context's, also where depth isn't written (the list carries it: the frame check's)
		const Test test{st.test};
		const Alpha alpha{st.alpha};
		const Tex0 tex0{st.tex0};
		const Tex1 tex1{st.tex1};
		const Clamp clamp{st.clamp};
		const Scissor sc{st.scissor};
		const Texa texa{st.texa};
		const bool hud = programs == (1u << 6);

		// ---- the GS's queue, its culling, the vertex trace (FlushPrim) ----
		const bool nativeres = m_set.scale == 1.0f;
		const s32 xo = static_cast<s32>(static_cast<u32>(st.xyoffset) & 0xFFFFu), yo = static_cast<s32>((st.xyoffset >> 32) & 0xFFFFu);
		const s32 cull[4] = {static_cast<s32>(sc.X0() << 4) - 8, static_cast<s32>(sc.Y0() << 4) - 8, static_cast<s32>(sc.X1() << 4) + 8,
			static_cast<s32>(sc.Y1() << 4) + 8};
		Queue q;
		if (!BuildQueue(kicks, nkicks, xo, yo, cull, nativeres, q))
			return gap(G_PRIM);
		if (q.idx.empty())
			return gap(G_NOTHING); // the GS's queue kept nothing: FlushPrim draws (and counts) nothing
		++m_sn; // IncDraw
		if (test.ZTE() && test.ZTST() == ZTST_NEVER) // FlushPrim skips the draw
			return gap(G_NOTHING);
		Trace t{};
		TraceUpdate(q, prim, tex0, tex1, test, st.xyoffset, m_set.texture_filtering, t);
		// FlushPrim's texel rounding of flat-depth STQ draws (the trace's lower texture bound moves with it)
		if (prim.TME() && t.eq.z && !prim.FST())
		{
			const auto mask = [](int exp, int max_exp) { return static_cast<u32>((1 << std::min(9 + (max_exp - exp), 23)) - 1); };
			for (size_t i = q.idx.size(); i-- > 0;)
			{
				Vtx& v = q.buf[q.idx[i]];
				u32 S = std::bit_cast<u32>(v.s), T = std::bit_cast<u32>(v.t), Q = std::bit_cast<u32>(v.q);
				const int expS = (S >> 23) & 0xff, expT = (T >> 23) & 0xff, expQ = (Q >> 23) & 0xff;
				S &= ~mask(expS, std::max(expS, expQ));
				T &= ~mask(expT, std::max(expT, expQ));
				Q &= ~0xffu;
				v.s = std::bit_cast<float>(S);
				v.t = std::bit_cast<float>(T);
				v.q = std::bit_cast<float>(Q);
				t.tmin[0] = std::min(t.tmin[0], (v.s / v.q) * static_cast<float>(1 << tex0.TW()));
				t.tmin[1] = std::min(t.tmin[1], (v.t / v.q) * static_cast<float>(1 << tex0.TH()));
			}
		}

		// ---- Draw's entry (compat/NativeRender.cpp Derive) ----
		Derive d{prim, tex0, test, alpha, frame, texa, t, q};
		d.cc.TEX0 = tex0, d.cc.TEXA = texa, d.cc.CLAMP = clamp, d.cc.TEST = test, d.cc.FRAME = frame, d.cc.ZBUF = zbuf;
		d.scanmsk2 = (st.scanmsk & 2u) != 0;
		if ((prim.TME() ? prim.FST() : frame.FBP() == zbuf.ZBP()) || prim.AA1())
			return gap(G_PRIM);
		if (Psm(frame.PSM()).bpp == 16)
			return gap(G_STATE);
		u32 fm = frame.FBMSK();
		u32 zm = (zbuf.ZMSK() || !test.ZTE() || (test.ATE() && test.ATST() == ATST_NEVER && test.AFAIL() != AFAIL_ZB_ONLY)) ? 0xffffffffu : 0u;
		const u32 fm_mask = Psm(frame.PSM()).fmsk;
		TexInfo src{};
		u32 pal[256];
		if (prim.TME())
		{
			src = texq(user, st.tex0, st.texa, st.clamp);
			if (src.pal && src.pal_count <= 256)
			{
				std::memcpy(pal, src.pal, src.pal_count * 4u);
				d.pal = pal;
				d.pal_count = src.pal_count;
			}
		}
		// TryAlphaTest on the vertex / palette range
		{
			Test tt = d.cc.TEST;
			if (tt.ATE() && d.TryAlpha(fm, zm))
				tt.v &= ~1ull;
			d.cc.TEST = tt;
		}
		const int ate_amin = d.Alpha_().min, ate_amax = d.Alpha_().max;
		d.cc.FRAME.v = (d.cc.FRAME.v & 0xFFFFFFFFull) | static_cast<u64>(fm) << 32;
		d.cc.ZBUF.v = (d.cc.ZBUF.v & ~(1ull << 32)) | (zm != 0 ? (1ull << 32) : 0ull);
		bool no_rt = (!d.cc.TEST.DATE() && !d.IsRTWritten());
		const bool all_depth_tests_pass = d.DepthAlwaysPassing();
		bool no_ds = (zm != 0 && all_depth_tests_pass) || (no_rt && zm != 0);
		if (no_ds || all_depth_tests_pass)
			d.cc.TEST.v = (d.cc.TEST.v & ~(3ull << 17)) | (static_cast<u64>(ZTST_ALWAYS) << 17);
		if (no_rt && no_ds)
			return gap(G_NOTHING);
		int mr[4];
		{
			const float bx0 = t.pmin[0] + 0.4f, by0 = t.pmin[1] + 0.4f, bx1 = t.pmax[0] + 0.4f, by1 = t.pmax[1] + 0.4f;
			mr[0] = RoundNear(bx0), mr[1] = RoundNear(by0), mr[2] = RoundNear(bx1), mr[3] = RoundNear(by1);
			if (mr[0] == mr[2])
				mr[2] += 1;
			if (mr[1] == mr[3])
				mr[3] += 1;
			const int sin[4] = {static_cast<int>(sc.X0()), static_cast<int>(sc.Y0()), static_cast<int>(sc.X1()) + 1, static_cast<int>(sc.Y1()) + 1};
			mr[0] = std::max(mr[0], sin[0]), mr[1] = std::max(mr[1], sin[1]), mr[2] = std::min(mr[2], sin[2]), mr[3] = std::min(mr[3], sin[3]);
			if (mr[0] >= mr[2] || mr[1] >= mr[3])
				return gap(G_NOTHING);
		}
		const bool process_texture = prim.TME() && !(d.NeedsBlending() && alpha.IsBlack() && !d.cc.TEX0.TCC()) &&
									 !(no_rt && (!d.cc.TEST.ATE() || d.cc.TEST.ATST() <= ATST_ALWAYS));
		const bool full_cover = mr[0] == 0 && mr[1] == 0 && TrianglesAreQuads(q.buf, q.idx);
		bool have_src = process_texture;
		int ate2_amin = 0, ate2_amax = 255;
		bool ate2_valid = false;
		if (have_src)
		{
			if (tex1.MXL() > 0 && tex1.MMIN() >= 2 && tex1.MMIN() <= 5)
				return gap(G_TEXTURE);
			if (clamp.WMS() == CLAMP_REGION_REPEAT || clamp.WMT() == CLAMP_REGION_REPEAT)
				return gap(G_TEXTURE);
			const PsmInfo tp = Psm(d.cc.TEX0.PSM());
			const bool need_aem_color = tp.trbpp <= 24 && tp.pal == 0 && ((d.NeedsBlending() && alpha.C() == 0) || d.DiscardingDstAlpha()) &&
										d.cc.TEXA.AEM();
			u32 color_mask = 0;
			for (int c = 0; c < 4; c++)
				if (t.cmax[c] > 0)
					color_mask |= 0xFu << (4 * c);
			const bool texture_function_color = d.cc.TEX0.TFX() == TFX_DECAL || (color_mask & 0xFFF) || (d.cc.TEX0.TFX() > TFX_DECAL && (color_mask & 0xF000));
			const bool texture_function_alpha = d.cc.TEX0.TFX() != TFX_MODULATE || (color_mask & 0xF000);
			const bool color_used = ((texture_function_color && (!prim.ABE() || (d.NeedsBlending() && d.UsingCs())) &&
										 ((d.cc.FRAME.FBMSK() & (fm_mask & 0x00FFFFFFu)) != (fm_mask & 0x00FFFFFFu))) ||
									 need_aem_color);
			const bool alpha_used = (tex0.TCC() && texture_function_alpha) &&
									((d.NeedsBlending() && d.UsingAs()) || (d.cc.TEST.ATE() && d.cc.TEST.ATST() > ATST_ALWAYS) ||
										(d.cc.FRAME.FBMSK() & (fm_mask & 0xFF000000u)) != (fm_mask & 0xFF000000u));
			const u32 chmask = tp.chmask;
			const bool req_color = (chmask & 0x7) && color_used;
			const bool req_alpha = (chmask == 0x8 && (color_used || alpha_used)) || ((chmask & 0x8) && alpha_used);
			if (!req_color && !req_alpha)
				have_src = false;
			else
			{
				if (tp.depth)
					return gap(G_TEXTURE);
				if (!src.known)
					return gap(G_TEXTURE);
				d.CalcAlpha(src.alpha_min, src.alpha_max);
				ate2_valid = d.cc.TEST.ATE();
				ate2_amin = d.Alpha_().min;
				ate2_amax = d.Alpha_().max;
				u32 new_fm = frame.FBMSK();
				u32 new_zm = (d.cc.ZBUF.ZMSK() || !d.cc.TEST.ZTE() || (d.cc.TEST.ATE() && d.cc.TEST.ATST() == ATST_NEVER && d.cc.TEST.AFAIL() != AFAIL_ZB_ONLY)) ? 0xffffffffu : 0u;
				if (d.cc.TEST.ATE() && d.TryAlpha(new_fm, new_zm))
				{
					d.cc.TEST.v &= ~1ull;
					d.cc.FRAME.v = (d.cc.FRAME.v & 0xFFFFFFFFull) | static_cast<u64>(new_fm) << 32;
					d.cc.ZBUF.v = (d.cc.ZBUF.v & ~(1ull << 32)) | (new_zm != 0 ? (1ull << 32) : 0ull);
					fm = new_fm;
					zm = new_zm;
					no_rt = no_rt || (!d.cc.TEST.DATE() && !d.IsRTWritten());
					no_ds = no_ds || (zm != 0 && all_depth_tests_pass) || (no_rt && zm != 0);
				}
				else
				{
					no_rt = no_rt || (!d.cc.TEST.DATE() && !d.IsRTWritten());
					no_ds = no_ds || (no_rt && zm != 0);
				}
				if (no_rt && no_ds)
					return gap(G_NOTHING);
			}
		}

		// ---- the targets (three fixed ones: the picture, the depth, the shown picture) ----
		// no_ds (GSRendererHW::Draw): no depth target is looked up or made; EmulateZbuffer: ZTST_ALWAYS, no write, no floor / clamp;
		// ApplyPreciseDepth: off (m_conf.ds null)
		TargetBook no_ds_book{};
		TargetBook& ds = no_ds ? no_ds_book : Book(zbuf.Block(), true);
		if (!no_ds && Psm(zbuf.PSM()).fmt != 2)
			return gap(G_DEPTH);
		const int tw_unscaled = static_cast<int>(std::max<u32>(frame.FBW(), 1u) * 64u);
		if (!no_ds && !ds.exists)
			Made(ds, tw_unscaled, 448);
		TargetBook* rtp = nullptr;
		if (!no_rt)
		{
			rtp = &Book(frame.Block(), false);
			if (!rtp->exists)
				Made(*rtp, tw_unscaled, 448);
			mr[2] = std::min(mr[2], rtp->uw), mr[3] = std::min(mr[3], rtp->uh);
		}
		if (d.cc.TEST.DATE())
			return gap(G_STATE);
		const bool alpha_masked = !no_rt && d.cc.FRAME.FBMSK() == 0xFF000000u && frame.FBMSK() == 0xFF000000u && d.cc.FRAME.PSM() == 0;
		if (!no_rt && d.cc.FRAME.FBMSK() != 0 && !alpha_masked)
			return gap(G_FRAME);
		{
			const u32 afail_type = d.cc.TEST.GetAFAIL(d.cc.FRAME.PSM());
			if (d.cc.TEST.ATE() && ((afail_type != AFAIL_FB_ONLY && afail_type != AFAIL_RGB_ONLY) || !d.NeedsBlending() || !d.UsingAs()))
				d.CorrectATEAlpha(d.cc.TEST.ATST(), static_cast<int>(d.cc.TEST.AREF()));
		}
		TargetBook dummy{};
		TargetBook& rt = rtp ? *rtp : dummy;
		// GSRendererHW::Draw before DrawPrims: the target's valid rectangle takes the draw's (UpdateValidity: the draw's rectangle
		// when it has none, else their union unless the frame is masked)
		if (!no_rt && (fm & fm_mask) != fm_mask)
		{
			const bool frame_masked = ((d.cc.FRAME.FBMSK() & fm_mask) == fm_mask) ||
									  (d.cc.TEST.ATE() && d.cc.TEST.ATST() == ATST_NEVER && !(d.cc.TEST.AFAIL() & AFAIL_FB_ONLY));
			if (rt.valid[0] == 0 && rt.valid[1] == 0 && rt.valid[2] == 0 && rt.valid[3] == 0)
				std::memcpy(rt.valid, mr, sizeof(mr));
			else if (!frame_masked)
			{
				rt.valid[0] = std::min(rt.valid[0], mr[0]), rt.valid[1] = std::min(rt.valid[1], mr[1]);
				rt.valid[2] = std::max(rt.valid[2], mr[2]), rt.valid[3] = std::max(rt.valid[3], mr[3]);
			}
		}
		// CalculateAlphaRange
		const auto valid_eq_inside = [&](const TargetBook& b) {
			// rt.valid ∩ m_r == rt.valid
			const int v[4] = {b.valid[0], b.valid[1], b.valid[2], b.valid[3]};
			const int i0 = std::max(v[0], mr[0]), i1 = std::max(v[1], mr[1]), i2 = std::min(v[2], mr[2]), i3 = std::min(v[3], mr[3]);
			return i0 == v[0] && i1 == v[1] && i2 == v[2] && i3 == v[3];
		};
		int rt_new_alpha_min = rt.alpha_min, rt_new_alpha_max = rt.alpha_max;
		const bool overwritten = !no_rt && full_cover && valid_eq_inside(rt) && !d.AnyPixelsDiscarded();
		if (!no_rt)
		{
			const int fba_value = static_cast<int>(st.fba & 1u) * 128;
			const int s_alpha_max = d.Alpha_().max | fba_value;
			const int s_alpha_min = d.Alpha_().min | fba_value;
			const u32 alpha_mask = (Psm(frame.PSM()).fmsk & 0xFF000000u) >> 24;
			const u32 fb_mask = alpha_masked ? 0xFFu : 0u;
			if ((fb_mask & alpha_mask) == 0)
			{
				rt_new_alpha_max = overwritten ? s_alpha_max : std::max(s_alpha_max, rt_new_alpha_max);
				rt_new_alpha_min = overwritten ? s_alpha_min : std::min(s_alpha_min, rt_new_alpha_min);
			}
			if ((fb_mask & alpha_mask) != alpha_mask)
			{
				if (overwritten && (fb_mask & alpha_mask) == 0)
					rt.alpha_range = s_alpha_max != s_alpha_min;
				else
					rt.alpha_range |= (s_alpha_max & ~static_cast<int>(fb_mask)) != (s_alpha_min & ~static_cast<int>(fb_mask));
			}
		}
		// DetermineAlphaScaling
		bool can_scale_rt_alpha = false, new_scale_rt_alpha = false, unscale = false;
		int unscale_valid[4] = {};
		if (!no_rt)
		{
			const bool needs_ad = alpha.C() == 1 && rt.alpha_min != rt.alpha_max && rt.alpha_max > 128;
			can_scale_rt_alpha = !needs_ad && rt_new_alpha_max <= 128;
			if (!alpha_masked && rt_new_alpha_max > 128)
			{
				can_scale_rt_alpha = false;
				if (rt.last_draw == m_sn)
					rt.rt_alpha_scale = false;
				else
				{
					// Target::UnscaleRTAlpha: converts only a target with alpha in it (m_alpha_max > 0), over its valid rectangle
					unscale = rt.rt_alpha_scale && rt.alpha_max > 0;
					std::memcpy(unscale_valid, rt.valid, sizeof(unscale_valid));
					rt.rt_alpha_scale = false;
				}
			}
			new_scale_rt_alpha = rt.rt_alpha_scale;
		}
		// EmulateTextureSampler
		u8 sampler = 0;
		u32 sw_aniso = 0;
		bool automatic_lod = false, gen_mips = false;
		float st_scale[2] = {0.0f, 0.0f};
		const bool flat_hud = hud;
		if (have_src)
		{
			const int unscaled_w = src.w, unscaled_h = src.h;
			const auto effective = [](u32 c, bool has_region) -> u32 { return (c >= CLAMP_REGION_CLAMP && has_region) ? (c ^ 3u) : c; };
			const auto redundant = [](u32 c, u32 cmin, u32 cmax, u32 tsize) {
				const u32 textent = (1u << tsize) - 1u;
				if (c == CLAMP_REGION_CLAMP)
					return (cmin == 0 && cmax >= textent);
				if (c == CLAMP_REGION_REPEAT)
					return (cmax == 0 && cmin == textent);
				return false;
			};
			// our textures carry no source region in these cases (the census: no region clamp / repeat)
			const bool has_x = false, has_y = false;
			const u32 wms = effective(clamp.WMS(), has_x || redundant(clamp.WMS(), clamp.MINU(), clamp.MAXU(), tex0.TW()));
			const u32 wmt = effective(clamp.WMT(), has_y || redundant(clamp.WMT(), clamp.MINV(), clamp.MAXV(), tex0.TH()));
			if ((wms | wmt) & 2u)
				return gap(G_TEXTURE);
			const bool need_mipmap = false;
			const bool can_trilinear = true; // the palette is expanded on the CPU
			const bool hw_mipmap = true;
			bool bilinear = t.linear;
			const int crunchy = m_set.crunchy;
			const bool crunch = crunchy != 0 && (crunchy >= 2 || !hud);
			if (crunch)
				bilinear = false;
			int trilinear = 0;
			bool trilinear_auto = false;
			switch (m_set.trilinear)
			{
				case 2: // Forced
					bilinear = !crunch;
					if (can_trilinear)
					{
						trilinear = 5; // Linear_Mipmap_Linear
						trilinear_auto = !need_mipmap || !hw_mipmap;
					}
					break;
				default:
					break;
			}
			if (crunch && trilinear >= 4)
				trilinear -= 4 - 2;
			st_scale[0] = static_cast<float>(1 << tex0.TW()) / static_cast<float>(unscaled_w);
			st_scale[1] = static_cast<float>(1 << tex0.TH()) / static_cast<float>(unscaled_h);
			const bool trilinear_manual = false;
			if (trilinear_auto)
			{
				automatic_lod = true;
				gen_mips = true;
			}
			const bool tau = (wms == CLAMP_REPEAT) && !(flat_hud && t.tmin[0] >= 0.0f && t.tmax[0] <= static_cast<float>(1 << tex0.TW()));
			const bool tav = (wmt == CLAMP_REPEAT) && !(flat_hud && t.tmin[1] >= 0.0f && t.tmax[1] <= static_cast<float>(1 << tex0.TH()));
			const bool biln = bilinear;
			const bool anisotropic = !trilinear_manual; // triangles
			sw_aniso = anisotropic ? static_cast<u32>(m_set.anisotropy) : 0u;
			const u32 triln = static_cast<u32>(trilinear);
			if (anisotropic && !trilinear_manual)
				automatic_lod = true;
			const bool lodclamp = !(trilinear_manual || trilinear_auto);
			sampler = static_cast<u8>((tau ? 1u : 0u) | (tav ? 2u : 0u) | (biln ? 4u : 0u) | (triln << 3) | (lodclamp ? 0x40u : 0u));
		}
		// EmulateBlending's alpha scaling
		if (!no_rt)
		{
			if (!d.IsOpaque() || alpha.IsBlack())
			{
				if (alpha.C() == 1)
					return gap(G_BLEND_AD);
			}
			else if (can_scale_rt_alpha && !new_scale_rt_alpha && !alpha_masked)
				new_scale_rt_alpha = overwritten || rt.last_draw >= m_sn;
			rt.alpha_max = rt_new_alpha_max;
			rt.alpha_min = rt_new_alpha_min;
			rt.rt_alpha_scale = new_scale_rt_alpha;
		}
		// DetermineVSConfig (Special half-pixel offset: the unscaled form at 1x, the scaled one above it, mod_xy 0)
		const TargetBook& rt_or_ds = no_rt ? ds : rt;
		const float rtscale = m_set.scale;
		const int rtsize_x = static_cast<int>(std::ceil(static_cast<float>(rt_or_ds.uw) * rtscale));
		const int rtsize_y = static_cast<int>(std::ceil(static_cast<float>(rt_or_ds.uh) * rtscale));
		float vsx, vsy, vox, voy;
		{
			float vs[2], vo[2];
			VsTransform(rtscale, rt_or_ds.uw, rt_or_ds.uh, xo, yo, vs, vo);
			vsx = vs[0], vsy = vs[1], vox = vo[0], voy = vo[1];
		}
		int scissor[4] = {static_cast<int>(rtscale * static_cast<float>(sc.X0())), static_cast<int>(rtscale * static_cast<float>(sc.Y0())),
			static_cast<int>(rtscale * static_cast<float>(sc.X1() + 1)), static_cast<int>(rtscale * static_cast<float>(sc.Y1() + 1))};
		scissor[0] = std::max(scissor[0], 0), scissor[1] = std::max(scissor[1], 0);
		scissor[2] = std::min(scissor[2], rtsize_x), scissor[3] = std::min(scissor[3], rtsize_y);
		const bool rta_correction = !no_rt && new_scale_rt_alpha;
		const int alpha_min = d.Alpha_().min, alpha_max = d.Alpha_().max;
		// after the draw: the last draw
		if (!no_rt)
			rt.last_draw = m_sn;
		if (!no_ds)
			ds.last_draw = m_sn;

		// ---- the native draw (compat/NativeRenderVK.cpp Draw, live) ----
		const bool no_tex = !have_src;
		if (prim.TME() ? false : false)
			return gap(G_PRIM);
		if (st.pabe & 1u || st.dthe & 1u || !(st.colclamp & 1u) || (st.fba & 1u))
			return gap(G_STATE);
		const bool keep_alpha = !no_rt && frame.FBMSK() == 0xFF000000u;
		if (!no_rt && (frame.PSM() != 0 || (frame.FBMSK() != 0 && !keep_alpha)))
			return gap(G_FRAME);
		if (!no_ds && (Psm(zbuf.PSM()).fmt != 2 || !test.ZTE() || test.ZTST() == ZTST_NEVER))
			return gap(G_DEPTH);
		if (!no_tex && tex0.TFX() != TFX_MODULATE && tex0.TFX() != TFX_HIGHLIGHT2)
			return gap(G_TFX);
		const bool over = alpha_max > 128 && !no_rt && prim.ABE() && alpha.A() == 0 && alpha.B() == 1 && alpha.C() == 0 && alpha.D() == 1;
		// 1201 with As over 128 (EmulateBlending, BLEND_HW1): no primitive overlap: the barrier's sw blend; else the plain HW1
		// blend (its factor As clamped at 1 as the GS's dual-source one)
		const bool mul_over = alpha_max > 128 && !no_rt && prim.ABE() && alpha.A() == 1 && alpha.B() == 2 && alpha.C() == 0 && alpha.D() == 1;
		if (alpha_max > 128 && !over && !mul_over && !(alpha.A() != 0 && alpha.B() == 0) &&
			!(prim.ABE() && alpha.A() == 0 && alpha.B() == 2 && alpha.C() == 0 && alpha.D() == 1))
			return gap(G_ALPHA_OVER);
		Blend blend = B_NONE;
		if (prim.ABE() && !no_rt)
		{
			const Alpha& a = alpha;
			if (a.A() == 0 && a.B() == 1 && a.C() == 0 && a.D() == 1)
				blend = over ? B_OVER : (alpha_min == 128 && alpha_max == 128) ? B_NONE : B_MIX;
			else if (a.A() == 0 && a.B() == 2 && a.C() == 0 && a.D() == 1)
				blend = B_ADD;
			else if (a.A() == 1 && a.B() == 2 && a.C() == 0 && a.D() == 1)
				blend = mul_over && NoOverlap(q) ? B_MULO : B_MUL;
			else if (a.A() == 2 && a.B() == 1 && a.C() == 0 && a.D() == 1)
				blend = B_DARK;
			else if (a.A() == 1 && a.B() == 0 && a.C() == 0 && a.D() == 1)
				blend = B_BACK;
			else if (a.A() == 2 && a.B() == 0 && a.C() == 0 && a.D() == 1)
				blend = B_SUB;
			else
				return gap(G_BLEND);
		}
		// the GS's alpha test simplifications (TryAlphaTest, EmulateAlphaTest) on the context's TEST
		const u32 afail = test.GetAFAIL(frame.PSM());
		if (test.ATE() && test.ATST() != ATST_ALWAYS && test.ATST() != ATST_NEVER && test.ATST() != ATST_GEQUAL && test.ATST() != ATST_GREATER)
			return gap(G_ALPHA_TEST);
		if (test.ATE() && afail != AFAIL_KEEP && afail != AFAIL_FB_ONLY && !no_rt)
			return gap(G_ALPHA_TEST);
		bool zmask = zbuf.ZMSK() || !test.ZTE() || (test.ATE() && test.ATST() == ATST_NEVER && test.AFAIL() != AFAIL_ZB_ONLY);
		bool fm_all = false;
		bool ate = test.ATE();
		if (ate)
		{
			bool known = test.ATST() == ATST_ALWAYS;
			if (!known && afail == AFAIL_FB_ONLY && zmask)
				known = true;
			if (!known)
			{
				AlphaResult r = AlphaRange(test.ATST(), static_cast<int>(test.AREF()), ate_amin, ate_amax);
				if (r == R_UNKNOWN && ate2_valid)
					r = AlphaRange(test.ATST(), static_cast<int>(test.AREF()), ate2_amin, ate2_amax);
				if (r == R_ALL_FAIL)
				{
					zmask = true;
					if (afail == AFAIL_KEEP)
						fm_all = true;
				}
				known = r != R_UNKNOWN;
			}
			ate = !known;
		}
		if (fm_all && zmask)
			return gap(G_NOTHING);
		if (fm_all)
			return gap(G_ALPHA_TEST);
		const bool depth_write = !no_ds && !(ate && test.ATST() == ATST_NEVER && test.AFAIL() != AFAIL_ZB_ONLY) && !zmask && test.ZTE();
		const bool depth_read = !no_ds && test.ZTE() && (test.ZTST() == ZTST_GEQUAL || test.ZTST() == ZTST_GREATER);

		// the draw's vertex trace for the plan (min / max over the indexed vertices; CorrectDepthTrace over the buffer)
		bool eq_z = true, eq_rgba = true;
		float qmin = FLT_MAX, qmax = -FLT_MAX;
		u32 zmax = 0;
		{
			const Vtx& f = q.buf[q.idx[0]];
			for (const u16 i : q.idx)
			{
				const Vtx& v = q.buf[i];
				eq_z &= v.z == f.z;
				eq_rgba &= v.rgba == f.rgba;
				qmin = std::min(qmin, v.q);
				qmax = std::max(qmax, v.q);
				zmax = std::max(zmax, v.z);
			}
			if (eq_z && test.ZTE() && test.ZTST() > ZTST_ALWAYS)
				eq_z = ZBitsConst(q.buf, q.next);
		}
		if (!prim.IIP() && !eq_rgba)
			for (size_t i = 0; i + 2 < q.idx.size(); i += 3)
			{
				const u32 c = q.buf[q.idx[i]].rgba;
				if (q.buf[q.idx[i + 1]].rgba != c || q.buf[q.idx[i + 2]].rgba != c)
					return gap(G_FLAT);
			}
		std::vector<Vtx>& verts = plan.verts;
		std::vector<u16>& idx = plan.idx;
		verts.assign(q.buf.begin(), q.buf.begin() + q.next);
		idx = q.idx;
		if (eq_z)
		{
			// FlushPrim's texel rounding on the draw's own copy (as the live draw does: its trace ran before)
			std::vector<u8> done(verts.size(), 0);
			const auto mask = [](int exp, int max_exp) { return (1u << std::min(9 + (max_exp - exp), 23)) - 1; };
			for (size_t n = idx.size(); n-- > 0;)
			{
				Vtx& v = verts[idx[n]];
				if (done[idx[n]])
					continue;
				done[idx[n]] = 1;
				u32 S = std::bit_cast<u32>(v.s), T = std::bit_cast<u32>(v.t), Q = std::bit_cast<u32>(v.q);
				const int expS = (S >> 23) & 0xff, expT = (T >> 23) & 0xff, expQ = (Q >> 23) & 0xff;
				S &= ~mask(expS, std::max(expS, expQ));
				T &= ~mask(expT, std::max(expT, expQ));
				Q &= ~0xffu;
				v.s = std::bit_cast<float>(S);
				v.t = std::bit_cast<float>(T);
				v.q = std::bit_cast<float>(Q);
			}
		}
		// the alpha test's mode
		enum { A_NONE, A_KEEP, A_SIMPLE_FB_ONLY, A_PASS_THEN_FAIL } mode = A_NONE;
		if (ate)
		{
			u32 atst = test.ATST();
			u32 af = afail;
			if (no_rt)
			{
				if (af == AFAIL_RGB_ONLY)
					af = AFAIL_FB_ONLY;
				if (!depth_write)
					atst = ATST_NEVER;
				if ((af == AFAIL_FB_ONLY && !depth_write) || af == AFAIL_ZB_ONLY)
					atst = ATST_ALWAYS;
				if (af == AFAIL_FB_ONLY)
					af = AFAIL_KEEP;
			}
			if (af == AFAIL_FB_ONLY && !depth_write)
				atst = ATST_ALWAYS;
			if (atst == ATST_ALWAYS)
				mode = A_NONE;
			else if (atst == ATST_NEVER)
				return gap(G_ALPHA_TEST);
			else if (af == AFAIL_KEEP)
				mode = A_KEEP;
			else
			{
				const bool independent_z = (test.ZTST() == ZTST_GEQUAL && eq_z) || test.ZTST() == ZTST_ALWAYS || !depth_write || NoOverlap(q);
				mode = independent_z ? A_SIMPLE_FB_ONLY : A_PASS_THEN_FAIL;
			}
		}
		// depth: the clamp and the floor
		const bool flat_z = eq_z;
		const bool large_z = zmax > 0xFFFFu;
		u32 max_depth = 0xFFFFFFFFu;
		bool zclamp = false;
		bool zfloor = !flat_z && (depth_write || (depth_read && test.ZTST() == ZTST_GREATER));
		if (depth_write && large_z)
		{
			if (flat_z)
				max_depth = 0xFFFFu;
			else
				zclamp = true;
		}
		float depth_scale = 1.0f;
		if (m_set.precise_depth)
		{
			const bool applies = depth_read && q.next >= 3;
			const bool tie = !depth_write && test.ZTST() == ZTST_GEQUAL;
			// (the live draw passes persp true: every draw it plans is a perspective-textured strip or fan, or reads no depth)
			const PdPlan pd = PlanPrecise(m_frame, applies, verts.data(), q.next, static_cast<u32>(idx.size()), tie,
				mode == A_PASS_THEN_FAIL, max_depth);
			ApplyPrecise(pd, verts, q.next, idx);
			++m_precise[std::min<u32>(pd.kind, 7u)];
			if (pd.kind != PD_NONE && pd.kind != PD_STEP_UP)
			{
				depth_scale = 1.0f / 256.0f;
				if (max_depth != 0xFFFFFFFFu)
					max_depth = max_depth * 256u + 255u;
				zfloor = false;
			}
		}
		// Perspective Shading
		const bool iip = prim.IIP() && !eq_rgba;
		const bool persp = m_set.perspective_shading && iip && qmin > 0.0f && std::isfinite(qmax);

		// ---- the passes ----
		Pass base;
		base.blend = blend;
		base.color = true;
		base.blend_const = (blend == B_MIX || blend == B_DARK) && !rta_correction && !keep_alpha;
		plan.npass = 1;
		plan.pass[0] = base;
		plan.pass[0].zwe = depth_write;
		switch (mode)
		{
			case A_KEEP:
				plan.pass[0].atst = 1;
				break;
			case A_PASS_THEN_FAIL:
				plan.pass[0].atst = 1;
				plan.pass[1] = base;
				plan.pass[1].atst = 2;
				plan.pass[1].zwe = false;
				plan.npass = 2;
				break;
			case A_SIMPLE_FB_ONLY:
				plan.pass[0].zwe = false;
				if (depth_write)
				{
					plan.pass[1] = base;
					plan.pass[1].atst = 1;
					plan.pass[1].zwe = true;
					plan.pass[1].color = false;
					plan.pass[1].blend = B_NONE;
					plan.pass[1].blend_const = false;
					plan.npass = 2;
				}
				break;
			default:
				break;
		}
		if (no_rt)
			for (u32 i = 0; i < plan.npass; i++)
			{
				plan.pass[i].color = false;
				plan.pass[i].blend = B_NONE;
				plan.pass[i].blend_const = false;
			}
		++m_passes[mode == A_NONE ? 0 : plan.npass];

		// the draw's rectangle in render-target pixels (its vertices through the transform), for the read of B_OVER / B_BACK
		const int rtw = rtsize_x, rth = rtsize_y;
		float bx0 = FLT_MAX, by0 = FLT_MAX, bx1 = -FLT_MAX, by1 = -FLT_MAX;
		for (const u16 i : q.idx)
		{
			const Vtx& v = q.buf[i];
			const float nx = (static_cast<float>(v.X()) - 0.05f) * vsx - vox;
			const float ny = (static_cast<float>(v.Y()) - 0.05f) * vsy - voy;
			const float px = (nx + 1.0f) * 0.5f * static_cast<float>(rtw);
			const float py = (ny + 1.0f) * 0.5f * static_cast<float>(rth);
			bx0 = std::min(bx0, px), by0 = std::min(by0, py), bx1 = std::max(bx1, px), by1 = std::max(by1, py);
		}
		int rect[4] = {static_cast<int>(std::floor(bx0)) - 1, static_cast<int>(std::floor(by0)) - 1, static_cast<int>(std::ceil(bx1)) + 1,
			static_cast<int>(std::ceil(by1)) + 1};
		// the GS's draw area (the trace's box, a pixel each way, scaled: GSVector4i truncates), joined (runion as is)
		{
			const float dbox[4] = {(t.pmin[0] - 1.0f) * rtscale, (t.pmin[1] - 1.0f) * rtscale, (t.pmax[0] + 1.0f) * rtscale, (t.pmax[1] + 1.0f) * rtscale};
			int da[4] = {static_cast<int>(dbox[0]), static_cast<int>(dbox[1]), static_cast<int>(dbox[2]), static_cast<int>(dbox[3])};
			da[0] = std::max(da[0], 0), da[1] = std::max(da[1], 0), da[2] = std::min(da[2], rtw), da[3] = std::min(da[3], rth);
			da[0] = std::max(da[0], scissor[0]), da[1] = std::max(da[1], scissor[1]);
			da[2] = std::min(da[2], scissor[2]), da[3] = std::min(da[3], scissor[3]);
			rect[0] = std::min(rect[0], da[0]), rect[1] = std::min(rect[1], da[1]);
			rect[2] = std::max(rect[2], da[2]), rect[3] = std::max(rect[3], da[3]);
		}
		rect[0] = std::max({rect[0], scissor[0], 0}), rect[1] = std::max({rect[1], scissor[1], 0});
		rect[2] = std::min({rect[2], scissor[2], rtw}), rect[3] = std::min({rect[3], scissor[3], rth});
		if (rect[0] >= rect[2] || rect[1] >= rect[3])
			return gap(G_NOTHING);

		plan.vertex_scale[0] = vsx, plan.vertex_scale[1] = vsy;
		plan.vertex_offset[0] = vox, plan.vertex_offset[1] = voy;
		plan.max_depth = max_depth;
		plan.depth_scale = depth_scale;
		plan.st_scale[0] = st_scale[0], plan.st_scale[1] = st_scale[1];
		const u32 fogcol = static_cast<u32>(st.fogcol);
		plan.fog_aref[0] = static_cast<float>(fogcol & 0xFFu);
		plan.fog_aref[1] = static_cast<float>((fogcol >> 8) & 0xFFu);
		plan.fog_aref[2] = static_cast<float>((fogcol >> 16) & 0xFFu);
		constexpr float small_val = 0x100p-23f;
		plan.fog_aref[3] = test.ATST() == ATST_GREATER ? static_cast<float>(test.AREF()) - small_val + 1.0f : static_cast<float>(test.AREF()) - small_val;
		plan.max_depth_ps = static_cast<float>(0xFFFFu) * 0x1p-32f;
		plan.iip = iip;
		plan.persp = persp;
		plan.zfloor = zfloor;
		plan.zclamp = zclamp;
		plan.rta = rta_correction;
		plan.fog = prim.FGE();
		plan.af = sw_aniso > 1 ? std::min<u32>(sw_aniso, 31) : 0;
		plan.lod = automatic_lod;
		plan.tfx = no_tex ? 4 : static_cast<u8>((tex0.TFX() == TFX_HIGHLIGHT2 ? 3 : 0) | (tex0.TCC() ? 0 : 8)); // 8: TCC 0
		plan.ztst = no_ds ? ZTST_ALWAYS : test.ZTST();
		plan.no_ds = no_ds;
		plan.keep_alpha = keep_alpha;
		plan.no_rt = no_rt;
		plan.textured = !no_tex;
		plan.tex0 = st.tex0, plan.texa = st.texa, plan.clamp = st.clamp;
		plan.sampler = sampler;
		plan.gen_mips = gen_mips;
		plan.rt = TargetRef{frame.Block(), frame.FBW(), frame.PSM()};
		plan.ds = TargetRef{zbuf.Block(), frame.FBW(), zbuf.PSM()};
		plan.rt_w = rtw, plan.rt_h = rth;
		std::memcpy(plan.scissor, scissor, sizeof(scissor));
		if (blend == B_OVER || blend == B_BACK || blend == B_MULO)
			std::memcpy(plan.read, rect, sizeof(rect));
		plan.unscale_rt = unscale && !no_rt;
		std::memcpy(plan.unscale_valid, unscale_valid, sizeof(unscale_valid));
		(void)prim.Type();
		return gap(G_NONE);
	}

	void VsTransform(float scale, int uw, int uh, s32 ofx, s32 ofy, float vs[2], float vo[2])
	{
		const int rtsize_x = static_cast<int>(std::ceil(static_cast<float>(uw) * scale));
		const int rtsize_y = static_cast<int>(std::ceil(static_cast<float>(uh) * scale));
		const float ox = static_cast<float>(static_cast<int>(ofx)), oy = static_cast<float>(static_cast<int>(ofy));
		float sx, sy, ox2, oy2;
		if (scale > 1.0f)
		{
			sx = 2.0f * scale / static_cast<float>(rtsize_x << 4);
			sy = 2.0f * scale / static_cast<float>(rtsize_y << 4);
			ox2 = -1.0f / static_cast<float>(rtsize_x);
			oy2 = -1.0f / static_cast<float>(rtsize_y);
		}
		else
		{
			sx = 2.0f / static_cast<float>(uw << 4);
			sy = 2.0f / static_cast<float>(uh << 4);
			ox2 = -1.0f / static_cast<float>(uw);
			oy2 = -1.0f / static_cast<float>(uh);
		}
		vs[0] = sx, vs[1] = sy;
		vo[0] = ox * sx + ox2 + 1, vo[1] = oy * sy + oy2 + 1;
	}

	std::string Planner::Report() const
	{
		std::string out = "gpu draws (step 3):";
		char line[96];
		for (u32 g = 0; g < G_COUNT; g++)
			if (m_gaps[g])
			{
				std::snprintf(line, sizeof(line), " %s %llu,", kGapNames[g], static_cast<unsigned long long>(m_gaps[g]));
				out += line;
			}
		std::snprintf(line, sizeof(line), " passes: no alpha test %llu, one %llu, two %llu", static_cast<unsigned long long>(m_passes[0]),
			static_cast<unsigned long long>(m_passes[1]), static_cast<unsigned long long>(m_passes[2]));
		out += line;
		std::snprintf(line, sizeof(line), "; precise depth none %llu, step %llu, tie %llu, line %llu, ties %llu\n",
			static_cast<unsigned long long>(m_precise[0]), static_cast<unsigned long long>(m_precise[1]),
			static_cast<unsigned long long>(m_precise[2]), static_cast<unsigned long long>(m_precise[3]),
			static_cast<unsigned long long>(m_precise[4]));
		out += line;
		return out;
	}
} // namespace kamite::gpu
