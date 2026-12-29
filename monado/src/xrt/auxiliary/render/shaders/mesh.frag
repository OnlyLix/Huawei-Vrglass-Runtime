// Copyright 2017, James Sarrett.
// Copyright 2017, Bastiaan Olij.
// Copyright 2019, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
// Author: James Sarrett <jsarrett@gmail.com>
// Author: Bastiaan Olij <mux213@gmail.com>
// Author: Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
// Author: Pete Black <pete.black@collabora.com>

#version 450


layout (binding = 0) uniform sampler2D tex_sampler;

// 与 mesh.vert / render_gfx_mesh_ubo_data 的 Config 布局逐字段对应。
layout (binding = 1, std140) uniform Config
{
	vec4 vertex_rot;
	vec4 post_transform;
	vec4 pre_transform;
	mat4 transform_scanout_begin;
	mat4 transform_scanout_end;
	ivec4 hud_params;   // enabled, text_len, cell_w, cell_h
	ivec4 hud_rect;     // 未旋转（光学画面）像素坐标 x, y, w, h
	ivec4 hud_viewport; // 当前眼睛视口在帧缓冲中的像素坐标 x, y, w, h
	// 16 个 uint32（64 ASCII 字符，每 uint32 小端打包 4 字节）；用 uvec4[4] 避免 std140 标量数组按 16 字节对齐造成空洞。
	uvec4 hud_text[4];
} ubo;

layout (location = 0)  in vec2 in_ruv;
layout (location = 1)  in vec2 in_guv;
layout (location = 2)  in vec2 in_buv;
layout (location = 0) out vec4 out_color;

// 5x7 点阵字模：22 个字符，每字符 7 行，每行低 5 位有效（bit4 最左）。
// 顺序：0-9、空格、|、%、.、-、F、P、S、G、U、C、M。
const uint k_font[154] = uint[154](
    14, 17, 19, 21, 25, 17, 14, 4, 12, 4, 4, 4, 4, 14, 14, 17, 1, 2, 4, 8, 31, 30, 1, 1, 14, 1, 1, 30,
    2, 6, 10, 18, 31, 2, 2, 31, 16, 16, 30, 1, 1, 30, 14, 16, 16, 30, 17, 17, 14, 31, 1, 2, 4, 8, 8, 8,
    14, 17, 17, 14, 17, 17, 14, 14, 17, 17, 15, 1, 1, 14, 0, 0, 0, 0, 0, 0, 0, 4, 4, 4, 4, 4, 4, 4,
    25, 26, 4, 4, 8, 11, 19, 0, 0, 0, 0, 0, 6, 6, 0, 0, 0, 14, 0, 0, 0, 31, 16, 16, 30, 16, 16, 16,
    30, 17, 17, 30, 16, 16, 16, 15, 16, 16, 14, 1, 1, 30, 14, 17, 16, 23, 17, 17, 14, 17, 17, 17, 17,
    17, 17, 14, 14, 17, 16, 16, 16, 17, 14, 17, 27, 21, 21, 17, 17, 17);

int glyph_index(uint c)
{
	if (c >= 48u && c <= 57u) return int(c - 48u); // '0'..'9'
	if (c == 32u) return 10;  // 空格
	if (c == 124u) return 11; // |
	if (c == 37u) return 12;  // %
	if (c == 46u) return 13;  // .
	if (c == 45u) return 14;  // -
	if (c == 70u) return 15;  // F
	if (c == 80u) return 16;  // P
	if (c == 83u) return 17;  // S
	if (c == 71u) return 18;  // G
	if (c == 85u) return 19;  // U
	if (c == 67u) return 20;  // C
	if (c == 77u) return 21;  // M
	return 10;
}


void main()
{
	float r = texture(tex_sampler, in_ruv).x;
	float g = texture(tex_sampler, in_guv).y;
	float b = texture(tex_sampler, in_buv).z;

	vec3 colour = vec3(r, g, b);

	// 性能监控 HUD：只在 HUD 矩形内做少量位图采样并混合到最终输出。
	if (ubo.hud_params.x != 0 && ubo.hud_rect.z > 0 && ubo.hud_rect.w > 0) {
		// 眼镜左右眼视口各自旋转 ±90°（mesh.vert 对顶点乘了 vertex_rot）。
		// gl_FragCoord 是旋转后的帧缓冲像素坐标；这里按 vertex_rot 的转置（正交矩阵的逆）
		// 把片元坐标映射回旋转前的“光学画面”像素坐标，HUD 矩形和点阵字符都按该坐标绘制，
		// 这样左眼（逆时针 90°）和右眼（顺时针 90°）看到的 HUD 文字都是正立的。
		vec2 vp_origin = vec2(ubo.hud_viewport.xy);
		vec2 vp_size = vec2(ubo.hud_viewport.zw);
		vec2 ndc_rot = ((gl_FragCoord.xy - vp_origin) / vp_size) * 2.0 - 1.0;
		mat2x2 rot = {
			ubo.vertex_rot.xy,
			ubo.vertex_rot.zw,
		};
		vec2 ndc_unrot = transpose(rot) * ndc_rot;
		vec2 f_unrot = vp_origin + (ndc_unrot * 0.5 + 0.5) * vp_size;
		int hx = int(floor(f_unrot.x)) - ubo.hud_rect.x;
		int hy = int(floor(f_unrot.y)) - ubo.hud_rect.y;
		int bw = ubo.hud_rect.z;
		int bh = ubo.hud_rect.w;
		if (hx >= 0 && hx < bw && hy >= 0 && hy < bh) {
			bool border = (hx < 1 || hx >= bw - 1 || hy < 1 || hy >= bh - 1);
			vec3 c = border ? vec3(0.05, 0.55, 0.25) : vec3(0.0, 0.02, 0.01);
			float a = border ? 0.85 : 0.55;
			int cw = ubo.hud_params.z;
			int ch = ubo.hud_params.w;
			int tx = hx - 10;
			int ty = hy - 5;
			if (tx >= 0 && ty >= 0) {
				int gi = tx / cw;
				int lx = tx - gi * cw;
				int ly = ty - (ty / ch) * ch;
				if (gi < ubo.hud_params.y && gi < 63) {
					uint ch_word = ubo.hud_text[(gi / 4) / 4][(gi / 4) % 4];
					uint ch_code = (ch_word >> (8 * (gi % 4))) & 0xFFu;
					int fi = glyph_index(ch_code);
					int fx = lx - 1;
					int fy = ly - 2;
					if (fx >= 0 && fx < 10 && fy >= 0 && fy < 14) {
						uint row = k_font[fi * 7 + fy / 2];
						if (((row >> (4 - fx / 2)) & 1u) != 0u) {
							c = vec3(0.10, 1.0, 0.42);
							a = 1.0;
						}
					}
				}
			}
			colour = mix(colour, c, a);
		}
	}

	out_color = vec4(colour, 1.0);
}
