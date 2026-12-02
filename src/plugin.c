// Cinematic Glow / Halation / LUT (.cube) - фильтр для OBS Studio 28+
#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/platform.h>
#include <util/bmem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("cinematic-glow", "en-US")

#define MAX_LUT 100

struct cg {
	obs_source_t *ctx;
	gs_effect_t *fx;

	gs_texrender_t *src, *ga, *gb, *ha, *hb;
	gs_texture_t *lut;
	int lut_n;
	char *lut_path;

	bool glow_on, hal_on;
	float glow_thr, glow_knee, glow_radius, glow_int;
	struct vec3 glow_col;
	float hal_thr, hal_radius, hal_gain;
	struct vec3 hal_col;
	float lut_amount;
	float glow_sat, glow_add, hal_knee, hal_add, mix;

	gs_eparam_t *p_image, *p_glow, *p_halo, *p_lut, *p_dir, *p_thr, *p_knee;
	gs_eparam_t *p_ggain, *p_gtint, *p_hgain, *p_htint, *p_lsize, *p_lamt;
	gs_eparam_t *p_gsat, *p_gadd, *p_hadd, *p_mix;
};

static const char *cg_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("CinematicGlow");
}

static void hsv_to_vec3(struct vec3 *v, float h, float sat)
{
	h = (h - 360.0f * (float)((int)(h / 360.0f))) / 60.0f;
	int i = (int)h;
	float f = h - (float)i, p = 1.0f - sat, q = 1.0f - sat * f, t = 1.0f - sat * (1.0f - f);
	switch (i % 6) {
	case 0: vec3_set(v, 1, t, p); break;
	case 1: vec3_set(v, q, 1, p); break;
	case 2: vec3_set(v, p, 1, t); break;
	case 3: vec3_set(v, p, q, 1); break;
	case 4: vec3_set(v, t, p, 1); break;
	default: vec3_set(v, 1, p, q); break;
	}
}

/* ---------- .cube ---------- */

static uint16_t *load_cube(const char *path, int *size_out)
{
	FILE *fp = os_fopen(path, "r");
	if (!fp)
		return NULL;

	char line[512];
	int n = 0;
	float dmin[3] = {0, 0, 0}, dmax[3] = {1, 1, 1};
	uint16_t *data = NULL;
	size_t total = 0, idx = 0;

	while (fgets(line, sizeof(line), fp)) {
		char *p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '#' || *p == '\n' || *p == '\r' || *p == 0)
			continue;

		if (!strncmp(p, "LUT_3D_SIZE", 11)) {
			n = atoi(p + 11);
			if (n < 2 || n > MAX_LUT)
				goto fail;
			total = (size_t)n * n * n;
			data = bzalloc(total * 4 * sizeof(uint16_t));
			continue;
		}
		if (!strncmp(p, "LUT_1D_SIZE", 11)) {
			blog(LOG_WARNING, "[cinematic-glow] 1D LUT не поддерживается");
			goto fail;
		}
		if (!strncmp(p, "DOMAIN_MIN", 10)) {
			sscanf(p + 10, "%f %f %f", &dmin[0], &dmin[1], &dmin[2]);
			continue;
		}
		if (!strncmp(p, "DOMAIN_MAX", 10)) {
			sscanf(p + 10, "%f %f %f", &dmax[0], &dmax[1], &dmax[2]);
			continue;
		}
		if (isalpha((unsigned char)*p))
			continue; // TITLE и прочее

		float v[3];
		if (data && idx < total && sscanf(p, "%f %f %f", &v[0], &v[1], &v[2]) == 3) {
			// файл: r быстрее всех, затем g, затем b
			size_t r = idx % n, g = (idx / n) % n, b = idx / ((size_t)n * n);
			size_t t = g * (size_t)n * n + b * n + r; // раскладка текстуры
			for (int k = 0; k < 3; k++) {
				float range = dmax[k] - dmin[k];
				float x = range != 0.0f ? (v[k] - dmin[k]) / range : v[k];
				x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
				data[t * 4 + k] = (uint16_t)(x * 65535.0f + 0.5f);
			}
			data[t * 4 + 3] = 65535;
			idx++;
		}
	}
	fclose(fp);
	if (!data || idx != total) {
		bfree(data);
		return NULL;
	}
	*size_out = n;
	return data;
fail:
	fclose(fp);
	bfree(data);
	return NULL;
}

static void load_lut(struct cg *f, const char *path)
{
	obs_enter_graphics();
	if (f->lut) {
		gs_texture_destroy(f->lut);
		f->lut = NULL;
	}
	obs_leave_graphics();
	f->lut_n = 0;

	if (!path || !*path)
		return;

	int n = 0;
	uint16_t *data = load_cube(path, &n);
	if (!data) {
		blog(LOG_WARNING, "[cinematic-glow] не удалось загрузить LUT: %s", path);
		return;
	}
	obs_enter_graphics();
	const uint8_t *ptr = (const uint8_t *)data;
	f->lut = gs_texture_create((uint32_t)(n * n), (uint32_t)n, GS_RGBA16, 1, &ptr, 0);
	obs_leave_graphics();
	bfree(data);
	if (f->lut)
		f->lut_n = n;
}

/* ---------- настройки ---------- */

static void cg_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "glow_on", true);
	obs_data_set_default_double(s, "glow_thr", 0.60);
	obs_data_set_default_double(s, "glow_knee", 0.30);
	obs_data_set_default_double(s, "glow_radius", 40.0);
	obs_data_set_default_double(s, "glow_int", 0.70);
	obs_data_set_default_double(s, "glow_hue", 0.0);
	obs_data_set_default_double(s, "glow_tsat", 0.0);
	obs_data_set_default_double(s, "glow_sat", 1.0);
	obs_data_set_default_double(s, "glow_add", 0.0);

	obs_data_set_default_bool(s, "hal_on", true);
	obs_data_set_default_double(s, "hal_thr", 0.70);
	obs_data_set_default_double(s, "hal_radius", 60.0);
	obs_data_set_default_double(s, "hal_gain", 0.60);
	obs_data_set_default_double(s, "hal_hue", 12.0); // тёплый красно-оранжевый
	obs_data_set_default_double(s, "hal_tsat", 0.95);
	obs_data_set_default_double(s, "hal_knee", 0.15);
	obs_data_set_default_double(s, "hal_add", 0.0);
	obs_data_set_default_double(s, "mix", 1.0);

	obs_data_set_default_double(s, "lut_amount", 1.0);
}

static obs_properties_t *cg_props(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *p = obs_properties_create();
	obs_properties_t *g = obs_properties_create();
	obs_properties_t *h = obs_properties_create();
	obs_properties_t *l = obs_properties_create();

	obs_properties_add_bool(g, "glow_on", obs_module_text("GlowEnable"));
	obs_properties_add_float_slider(g, "glow_thr", obs_module_text("GlowThreshold"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(g, "glow_knee", obs_module_text("GlowSoftness"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(g, "glow_radius", obs_module_text("GlowRadius"), 0.0, 100.0, 1.0);
	obs_properties_add_float_slider(g, "glow_int", obs_module_text("GlowIntensity"), 0.0, 3.0, 0.01);
	obs_properties_add_float_slider(g, "glow_sat", obs_module_text("GlowSat"), 0.0, 2.0, 0.01);
	obs_properties_add_float_slider(g, "glow_hue", obs_module_text("GlowHue"), 0.0, 360.0, 1.0);
	obs_properties_add_float_slider(g, "glow_tsat", obs_module_text("GlowTintSat"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(g, "glow_add", obs_module_text("GlowAdd"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, "mix", obs_module_text("Mix"), 0.0, 1.0, 0.01);
	obs_properties_add_group(p, "g", obs_module_text("GlowGroup"), OBS_GROUP_NORMAL, g);

	obs_properties_add_bool(h, "hal_on", obs_module_text("HalEnable"));
	obs_properties_add_float_slider(h, "hal_thr", obs_module_text("HalThreshold"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(h, "hal_radius", obs_module_text("HalRadius"), 0.0, 100.0, 1.0);
	obs_properties_add_float_slider(h, "hal_gain", obs_module_text("HalGain"), 0.0, 3.0, 0.01);
	obs_properties_add_float_slider(h, "hal_knee", obs_module_text("HalSoftness"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(h, "hal_hue", obs_module_text("HalHue"), 0.0, 360.0, 1.0);
	obs_properties_add_float_slider(h, "hal_tsat", obs_module_text("HalSat"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(h, "hal_add", obs_module_text("HalAdd"), 0.0, 1.0, 0.01);
	obs_properties_add_group(p, "h", obs_module_text("HalGroup"), OBS_GROUP_NORMAL, h);

	obs_properties_add_path(l, "lut_path", obs_module_text("LutPath"), OBS_PATH_FILE,
				"Cube LUT (*.cube)", NULL);
	obs_properties_add_float_slider(l, "lut_amount", obs_module_text("LutAmount"), 0.0, 1.0, 0.01);
	obs_properties_add_group(p, "l", obs_module_text("LutGroup"), OBS_GROUP_NORMAL, l);
	return p;
}

static void cg_update(void *data, obs_data_t *s)
{
	struct cg *f = data;
	f->glow_on = obs_data_get_bool(s, "glow_on");
	f->glow_thr = (float)obs_data_get_double(s, "glow_thr");
	f->glow_knee = (float)obs_data_get_double(s, "glow_knee");
	f->glow_radius = (float)obs_data_get_double(s, "glow_radius");
	f->glow_int = (float)obs_data_get_double(s, "glow_int");
	f->glow_sat = (float)obs_data_get_double(s, "glow_sat");
	f->glow_add = (float)obs_data_get_double(s, "glow_add");
	hsv_to_vec3(&f->glow_col, (float)obs_data_get_double(s, "glow_hue"),
		    (float)obs_data_get_double(s, "glow_tsat"));

	f->hal_on = obs_data_get_bool(s, "hal_on");
	f->hal_thr = (float)obs_data_get_double(s, "hal_thr");
	f->hal_radius = (float)obs_data_get_double(s, "hal_radius");
	f->hal_gain = (float)obs_data_get_double(s, "hal_gain");
	f->hal_knee = (float)obs_data_get_double(s, "hal_knee");
	f->hal_add = (float)obs_data_get_double(s, "hal_add");
	f->mix = (float)obs_data_get_double(s, "mix");
	hsv_to_vec3(&f->hal_col, (float)obs_data_get_double(s, "hal_hue"),
		    (float)obs_data_get_double(s, "hal_tsat"));

	f->lut_amount = (float)obs_data_get_double(s, "lut_amount");

	const char *path = obs_data_get_string(s, "lut_path");
	if (!f->lut_path || strcmp(f->lut_path, path) != 0) {
		bfree(f->lut_path);
		f->lut_path = bstrdup(path);
		load_lut(f, path);
	}
}

/* ---------- жизненный цикл ---------- */

static void *cg_create(obs_data_t *settings, obs_source_t *ctx)
{
	struct cg *f = bzalloc(sizeof(*f));
	f->ctx = ctx;

	char *path = obs_module_file("cinematic.effect");
	obs_enter_graphics();
	f->fx = gs_effect_create_from_file(path, NULL);
	f->src = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->ga = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->gb = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->ha = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->hb = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (f->fx) {
		f->p_image = gs_effect_get_param_by_name(f->fx, "image");
		f->p_glow = gs_effect_get_param_by_name(f->fx, "glow_tex");
		f->p_halo = gs_effect_get_param_by_name(f->fx, "halo_tex");
		f->p_lut = gs_effect_get_param_by_name(f->fx, "lut_tex");
		f->p_dir = gs_effect_get_param_by_name(f->fx, "dir");
		f->p_thr = gs_effect_get_param_by_name(f->fx, "thr");
		f->p_knee = gs_effect_get_param_by_name(f->fx, "knee");
		f->p_ggain = gs_effect_get_param_by_name(f->fx, "glow_gain");
		f->p_gtint = gs_effect_get_param_by_name(f->fx, "glow_tint");
		f->p_hgain = gs_effect_get_param_by_name(f->fx, "halo_gain");
		f->p_htint = gs_effect_get_param_by_name(f->fx, "halo_tint");
		f->p_lsize = gs_effect_get_param_by_name(f->fx, "lut_size");
		f->p_lamt = gs_effect_get_param_by_name(f->fx, "lut_amount");
		f->p_gsat = gs_effect_get_param_by_name(f->fx, "glow_sat");
		f->p_gadd = gs_effect_get_param_by_name(f->fx, "glow_add");
		f->p_hadd = gs_effect_get_param_by_name(f->fx, "halo_add");
		f->p_mix = gs_effect_get_param_by_name(f->fx, "mix_amt");
	}
	obs_leave_graphics();
	if (!f->fx)
		blog(LOG_ERROR, "[cinematic-glow] не удалось загрузить %s", path);
	bfree(path);

	cg_update(f, settings);
	return f;
}

static void cg_destroy(void *data)
{
	struct cg *f = data;
	obs_enter_graphics();
	gs_texrender_destroy(f->src);
	gs_texrender_destroy(f->ga);
	gs_texrender_destroy(f->gb);
	gs_texrender_destroy(f->ha);
	gs_texrender_destroy(f->hb);
	if (f->lut)
		gs_texture_destroy(f->lut);
	if (f->fx)
		gs_effect_destroy(f->fx);
	obs_leave_graphics();
	bfree(f->lut_path);
	bfree(f);
}

/* ---------- рендер ---------- */

static void run_pass(struct cg *f, gs_texrender_t *dst, uint32_t w, uint32_t h, const char *tech,
		     gs_texture_t *in, float dx, float dy, float thr, float knee)
{
	gs_texrender_reset(dst);
	if (!gs_texrender_begin(dst, w, h))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);

	struct vec2 d;
	vec2_set(&d, dx, dy);
	gs_effect_set_texture(f->p_image, in);
	gs_effect_set_vec2(f->p_dir, &d);
	gs_effect_set_float(f->p_thr, thr);
	gs_effect_set_float(f->p_knee, knee);
	while (gs_effect_loop(f->fx, tech))
		gs_draw_sprite(in, 0, w, h);
	gs_texrender_end(dst);
}

// bright -> a, затем 2 итерации H+V размытия; результат в a
static void bright_and_blur(struct cg *f, gs_texrender_t *a, gs_texrender_t *b, gs_texture_t *src,
			    uint32_t w, uint32_t h, float thr, float knee, float radius)
{
	float step = radius / 25.0f; // 0..100 -> 0..4 текселя
	run_pass(f, a, w, h, "Bright", src, 0, 0, thr, knee);
	if (step < 0.01f)
		return;
	for (int i = 0; i < 2; i++) {
		run_pass(f, b, w, h, "Blur", gs_texrender_get_texture(a), step / (float)w, 0, 0, 0);
		run_pass(f, a, w, h, "Blur", gs_texrender_get_texture(b), 0, step / (float)h, 0, 0);
	}
}

static void cg_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct cg *f = data;
	obs_source_t *target = obs_filter_get_target(f->ctx);
	uint32_t w = obs_source_get_base_width(target);
	uint32_t h = obs_source_get_base_height(target);
	if (!f->fx || !w || !h) {
		obs_source_skip_video_filter(f->ctx);
		return;
	}

	bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_enable_blending(false);

	// 1. исходная картинка
	gs_texrender_reset(f->src);
	if (gs_texrender_begin(f->src, w, h)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		if (obs_source_process_filter_begin(f->ctx, GS_RGBA, OBS_NO_DIRECT_RENDERING))
			obs_source_process_filter_end(f->ctx, obs_get_base_effect(OBS_EFFECT_DEFAULT), w, h);
		gs_texrender_end(f->src);
	}
	gs_texture_t *src = gs_texrender_get_texture(f->src);
	if (!src) {
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(srgb);
		obs_source_skip_video_filter(f->ctx);
		return;
	}

	bool do_glow = f->glow_on && f->glow_int > 0.0f;
	bool do_hal = f->hal_on && f->hal_gain > 0.0f;

	// 2. Glow на 1/4, Halation на 1/8 разрешения
	if (do_glow)
		bright_and_blur(f, f->ga, f->gb, src, w / 4 > 0 ? w / 4 : 1, h / 4 > 0 ? h / 4 : 1,
				f->glow_thr, f->glow_knee, f->glow_radius);
	if (do_hal)
		bright_and_blur(f, f->ha, f->hb, src, w / 8 > 0 ? w / 8 : 1, h / 8 > 0 ? h / 8 : 1,
				f->hal_thr, f->hal_knee, f->hal_radius);

	gs_blend_state_pop();

	// 3. композит
	gs_texture_t *gt = do_glow ? gs_texrender_get_texture(f->ga) : src;
	gs_texture_t *ht = do_hal ? gs_texrender_get_texture(f->ha) : src;
	bool do_lut = f->lut && f->lut_n > 0 && f->lut_amount > 0.0f;

	gs_effect_set_texture(f->p_image, src);
	gs_effect_set_texture(f->p_glow, gt ? gt : src);
	gs_effect_set_texture(f->p_halo, ht ? ht : src);
	gs_effect_set_texture(f->p_lut, do_lut ? f->lut : src);
	gs_effect_set_float(f->p_ggain, do_glow ? f->glow_int : 0.0f);
	gs_effect_set_vec3(f->p_gtint, &f->glow_col);
	gs_effect_set_float(f->p_hgain, do_hal ? f->hal_gain : 0.0f);
	gs_effect_set_vec3(f->p_htint, &f->hal_col);
	gs_effect_set_float(f->p_gsat, f->glow_sat);
	gs_effect_set_float(f->p_gadd, f->glow_add);
	gs_effect_set_float(f->p_hadd, f->hal_add);
	gs_effect_set_float(f->p_mix, f->mix);
	gs_effect_set_float(f->p_lsize, (float)f->lut_n);
	gs_effect_set_float(f->p_lamt, do_lut ? f->lut_amount : 0.0f);

	while (gs_effect_loop(f->fx, "Composite"))
		gs_draw_sprite(src, 0, w, h);

	gs_enable_framebuffer_srgb(srgb);
}

static uint32_t cg_w(void *data)
{
	struct cg *f = data;
	return obs_source_get_base_width(obs_filter_get_target(f->ctx));
}
static uint32_t cg_h(void *data)
{
	struct cg *f = data;
	return obs_source_get_base_height(obs_filter_get_target(f->ctx));
}

static struct obs_source_info cg_info = {
	.id = "cinematic_glow_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = cg_name,
	.create = cg_create,
	.destroy = cg_destroy,
	.update = cg_update,
	.get_defaults = cg_defaults,
	.get_properties = cg_props,
	.video_render = cg_render,
	.get_width = cg_w,
	.get_height = cg_h,
};

bool obs_module_load(void)
{
	obs_register_source(&cg_info);
	return true;
}
