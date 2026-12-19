// SPDX-License-Identifier: MIT
/*
 * Copyright © 2026 Intel Corporation
 */

/**
 * TEST: kms histogram
 * Category: Display
 * Description: Test to verify histogram features.
 * Functionality: histogram
 * Mega feature: Display
 * Test category: functionality test
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "igt.h"
#include "igt_psr.h"
#include "igt_vec.h"

#ifdef HAVE_LIBGHE
#include <ghe/ghe.h>
#endif

#ifdef HAVE_LIBDPST
#include <dpst/DisplayPcDpst.h>

#define BACKLIGHT_PATH "/sys/class/backlight"
#define DPST_MAX_AGGRESSIVENESS   3
/* DD_DPST_ARGS.AlgorithmVersion for DPST 8.0; the public header has no name for it */
#define DPST_ALGORITHM_VERSION_8_0	80
#endif

#define GLOBAL_HIST_DISABLE		0
#define GLOBAL_HIST_ENABLE		1
#define FLIP_COUNT			20

/**
 * SUBTEST: global-basic
 * Description: Test to enable histogram, flip monochrome fbs, wait for
 *		histogram event and then read the histogram data
 *
 * SUBTEST: global-color
 * Description: Test to enable histogram, flip color fbs, wait for
 *		histogram event and then read the histogram data
 *
 * SUBTEST: algo-basic
 * Description: Test to enable histogram, flip monochrome fbs, wait for
 *		histogram event and then read the histogram data and enhance pixels by
 *		multiplying by a pixel factor using algo
 *
 * SUBTEST: algo-color
 * Description: Test to enable histogram, flip color fbs, wait for histogram event
 *		and then read the histogram data and enhance pixels by multiplying
 *		by a pixel factor using algo
 *
 * SUBTEST: dpst-basic
 * Description: Test to enable histogram, flip monochrome fbs, wait for histogram
 *              event and then read the histogram data and enhance pixels by multiplying
 *              by a pixel factor using DPST algorithm with brightness adjustment
 *
 * SUBTEST: dpst-color
 * Description: Test to enable histogram, flip color fbs, wait for histogram event
 *              and then read the histogram data and enhance pixels by multiplying
 *              by a pixel factor using DPST algorithm with brightness adjustment
 *
 * SUBTEST: dpst-reference-capture
 * Description: On an eDP panel, flip from black to a 25% gray image and, at
 *              the maximum DPST aggressiveness level, capture backlight, pipe
 *              CRC, histogram and IET entry once with a neutral IET entry and
 *              once with the DPST library entry, and log them as reference
 *              values for the DPST effect on brightness
 *
 * SUBTEST: dpst-backlight-reduction
 * Description: On an eDP panel, read the brightness with the histogram
 *              disabled, then enable the histogram, flip from black to a 25%
 *              gray image and commit the DPST library entry at the maximum
 *              aggressiveness level. The backlight must drop below the
 *              disabled reference, to the percentage of it that the entry
 *              requests
 *
 * SUBTEST: dpst-disable-restore
 * Description: On an eDP panel, commit the DPST library entry for a 25% gray
 *              image and then disable the histogram without restoring the
 *              entry first. The kernel must bring the backlight back to the
 *              disabled reference, without overshooting it, and the picture
 *              back to its unenhanced pipe CRC
 *
 * SUBTEST: dpst-aggressiveness
 * Description: On an eDP panel, for each DPST aggressiveness level from 1 to
 *              the maximum, enable the histogram, flip from black to a black to
 *              white gradient and commit the DPST library entry. A higher level must
 *              request a lower backlight from the library, and the panel
 *              backlight must not rise with the level
 *
 * SUBTEST: dpst-negative-disabled
 * Description: On an eDP panel, with the histogram never enabled, commit an
 *              IET entry that boosts the pixels and halves the backlight. The
 *              commit must succeed and be ignored: backlight, pipe CRC and
 *              histogram events stay unchanged, also after the histogram is
 *              enabled later
 *
 * SUBTEST: dpst-dpms
 * Description: On an eDP panel, enable the histogram and check that a
 *              picture change raises a histogram event. After DPMS off and
 *              on, the histogram must still be enabled: the property reads
 *              back enabled and a picture change raises a histogram event
 *
 * SUBTEST: dpst-suspend
 * Description: On an eDP panel, enable the histogram and check that a
 *              picture change raises a histogram event. After suspend to
 *              memory and resume, the histogram must still be enabled: the
 *              property reads back enabled and a picture change raises a
 *              histogram event
 *
 * SUBTEST: global-psr
 * Description: On an eDP panel with PSR2 selective fetch, enable the
 *              histogram, show a static black image and wait for PSR to
 *              enter. Flipping to 25% gray from self-refresh must raise a
 *              histogram event, the histogram data must be readable, and PSR
 *              must enter again without sink errors
 *
 * SUBTEST: global-psr-idle
 * Description: On an eDP panel with PSR2 selective fetch, enable the
 *              histogram, show a static black image and wait for PSR to
 *              enter. With nothing changing on screen, no histogram event may
 *              arrive and PSR must stay in self-refresh
 *
 * SUBTEST: dpst-psr-exit-on-iet-write
 * Description: On an eDP panel with PSR2 selective fetch, enable the
 *              histogram, show a static 25% gray image and wait for PSR to
 *              enter. Then commit a multi-entry IET blob that steps from the
 *              neutral entry to the DPST library entry, one entry per frame.
 *              While the entries are written, PSR must leave self-refresh so
 *              each entry reaches the panel, and after the last entry PSR
 *              must enter again
 */

IGT_TEST_DESCRIPTION("This test will verify the display histogram.");

typedef struct data {
	int drm_fd;
	int debugfs_fd;
	igt_fb_t fb[5];
	igt_display_t display;
	struct drm_histogram_caps caps_data;

	/*
	 * eDP DPST tests. Kept here so edp_cleanup() can undo everything
	 * after the igt_dynamic block, also when the subtest failed.
	 */
	enum pipe edp_pipe;
	igt_output_t *edp_output;
	igt_backlight_context_t bl;
	int orig_brightness;		/* -1: nothing to restore */
	struct drm_iet_caps iet_caps;
	igt_pipe_crc_t *pipe_crc;
	struct igt_fb black_fb;
	struct igt_fb gray_fb;
	struct igt_fb gradient_fb;
} data_t;

typedef void (*test_t)(data_t*, enum pipe, igt_output_t*, drmModePropertyBlobRes*);

static void get_histogram_caps(data_t *data, enum pipe pipe,
			       struct drm_histogram_caps *caps_out)
{
	drmModePropertyBlobRes *caps_blob;
	struct drm_histogram_caps *caps;
	uint64_t prop_id;

	prop_id = igt_crtc_get_prop(&data->display.crtcs[pipe], IGT_CRTC_HISTOGRAM_CAPS);
	igt_assert_f(prop_id, "No histogram caps property for pipe %s", kmstest_pipe_name(pipe));

	caps_blob = drmModeGetPropertyBlob(data->drm_fd, prop_id);
	igt_assert_f(caps_blob && caps_blob->data, "Failed to get histogram caps blob");

	caps = (struct drm_histogram_caps *)caps_blob->data;

	caps_out->histogram_mode = data->caps_data.histogram_mode = caps->histogram_mode;
	caps_out->bins_count = data->caps_data.bins_count = caps->bins_count;

	drmModeFreePropertyBlob(caps_blob);
}

static void configure_and_verify_histogram(data_t *data, enum pipe pipe,
					   struct drm_histogram_caps *caps,
					   bool enable)
{
	struct drm_histogram_config *config;
	drmModePropertyBlobRes *enable_blob;
	const char *state_str;
	int expected_value;
	igt_crtc_t *crtc;
	uint64_t prop_id;

	crtc = igt_crtc_for_pipe(&data->display, pipe);
	expected_value =  enable ? GLOBAL_HIST_ENABLE : GLOBAL_HIST_DISABLE;
	state_str = enable ? "enabled" : "disabled";

	/* Create and apply configuration */
	config = calloc(1, sizeof(*config));
	igt_assert(config);

	config->hist_mode_data = 0;
	config->nr_hist_mode_data = 0;
	config->hist_mode = DRM_MODE_HISTOGRAM_HSV_MAX_RGB;
	config->enable = expected_value;

	igt_crtc_replace_prop_blob(crtc, IGT_CRTC_HISTOGRAM_ENABLE, config, sizeof(*config));
	igt_display_commit2(&data->display, COMMIT_ATOMIC);
	free(config);

	/* Verify the state */
	prop_id = igt_crtc_get_prop(&data->display.crtcs[pipe], IGT_CRTC_HISTOGRAM_ENABLE);
	enable_blob = drmModeGetPropertyBlob(data->drm_fd, prop_id);
	igt_assert_f(enable_blob && enable_blob->data, "Failed to get histogram enable blob");

	config = (struct drm_histogram_config *)enable_blob->data;
	igt_assert_f(config->enable == expected_value, "Histogram not %s", state_str);

	igt_debug("Histogram successfully %s for pipe %s\n", state_str, kmstest_pipe_name(pipe));
	drmModeFreePropertyBlob(enable_blob);
}

static void enable_and_verify_global_histogram(data_t *data, enum pipe pipe)
{
	struct drm_histogram_caps caps;

	igt_display_commit2(&data->display, COMMIT_ATOMIC);

	get_histogram_caps(data, pipe, &caps);

	igt_info("Enabling histogram: mode=%d, bins=%d\n", caps.histogram_mode, caps.bins_count);

	configure_and_verify_histogram(data, pipe, &caps, true);
}

static void disable_and_verify_global_histogram(data_t *data, igt_output_t *output, enum pipe pipe)
{

	igt_debug("Disabling histogram: mode=%d, bins=%d\n",
		  data->caps_data.histogram_mode, data->caps_data.bins_count);

	configure_and_verify_histogram(data, pipe, &data->caps_data, false);

	/* Clear primary plane */
	igt_plane_set_fb(igt_output_get_plane_type(output, DRM_PLANE_TYPE_PRIMARY), NULL);
	igt_display_commit2(&data->display, COMMIT_ATOMIC);
}

static bool is_global_histogram_enabled(data_t *data, enum pipe pipe)
{
	drmModePropertyBlobRes *histogram_enable_blob;
	struct drm_histogram_config *histogram_config;
	uint64_t prop_id;
	bool enabled;

	prop_id = igt_crtc_get_prop(&data->display.crtcs[pipe], IGT_CRTC_HISTOGRAM_ENABLE);
	if (prop_id == 0) {
		igt_debug("No histogram enable property for pipe %s\n", kmstest_pipe_name(pipe));
		return false;
	}

	histogram_enable_blob = drmModeGetPropertyBlob(data->drm_fd, prop_id);
	if (!histogram_enable_blob) {
		igt_debug("Failed to get histogram enable blob for pipe %s\n",
			  kmstest_pipe_name(pipe));
		drmModeFreePropertyBlob(histogram_enable_blob);
		return false;
	}

	histogram_config = (struct drm_histogram_config *)histogram_enable_blob->data;
	enabled = histogram_config->enable == GLOBAL_HIST_ENABLE;

	igt_debug("Pipe %s histogram enabled status: %s\n",
			kmstest_pipe_name(pipe), enabled ? "enabled" : "disabled");

	drmModeFreePropertyBlob(histogram_enable_blob);

	return enabled;
}

static void cleanup_pipe(data_t *data, enum pipe pipe, igt_output_t *output)
{
	int loop;

	if (is_global_histogram_enabled(data, pipe))
		disable_and_verify_global_histogram(data, output, pipe);
	else
		igt_debug("Histogram already disabled on pipe %s\n", kmstest_pipe_name(pipe));

	igt_output_set_crtc(output, NULL);
	igt_display_commit2(&data->display, COMMIT_ATOMIC);

	for (loop = 0; loop < 5; loop++) {
		if (data->fb[loop].fb_id)
			igt_remove_fb(data->display.drm_fd, &data->fb[loop]);
	}
}

static drmModePropertyBlobRes *get_global_histogram_data(data_t *data, enum pipe pipe)
{
	uint64_t blob_id;

	blob_id = igt_crtc_get_prop(&data->display.crtcs[pipe],
					IGT_CRTC_HISTOGRAM_DATA);
	if (blob_id == 0)
		return NULL;

	return drmModeGetPropertyBlob(data->drm_fd, blob_id);
}

static void read_global_histogram(data_t *data, enum pipe pipe,
				  drmModePropertyBlobRes **hist_blob_ptr)
{
	struct drm_histogram *histogram_ptr;
	drmModePropertyBlobRes *global_hist_blob = NULL;
	global_hist_blob = get_global_histogram_data(data, pipe);

	*hist_blob_ptr = global_hist_blob;
	histogram_ptr = (struct drm_histogram *) global_hist_blob->data;

	/* Verify bin count matches caps before reading histogram data. */
	igt_assert_f(histogram_ptr->nr_elements == data->caps_data.bins_count,
		     "Histogram bin count mismatch: expected %d, got %u\n",
		     data->caps_data.bins_count, histogram_ptr->nr_elements);

	for (int i = 0; i < data->caps_data.bins_count; i++)
		igt_debug("Histogram[%d] = %u\n", i, histogram_ptr->max_rgb[i]);
}

#if defined(HAVE_LIBGHE) || defined(HAVE_LIBDPST)
static void set_pixel_factor(data_t *data, enum pipe pipe, uint32_t *ietlutentries,
			     size_t size, uint32_t iet_mode)
{
	uint32_t i;
	igt_crtc_t *crtc;
	struct drm_iet_1dlut_sample iet_sample = {0};

	crtc = igt_crtc_for_pipe(&data->display, pipe);

	for (i = 0; i < size; i++) {
		/* Displaying IET LUT */
		igt_debug("IET LUT Entry[%d] = %u\n", i, ietlutentries[i]);
	}

	/* Configure IET sample structure for new DRM interface */
	iet_sample.iet_lut = (uint64_t)(uintptr_t)ietlutentries;
	iet_sample.nr_elements = size;
	iet_sample.iet_mode = iet_mode;

	igt_debug("IET sample config: lut_ptr=0x%llx, nr_elements=%u, mode=%d\n",
		   (unsigned long long)iet_sample.iet_lut, iet_sample.nr_elements, iet_sample.iet_mode);

	igt_crtc_replace_prop_blob(crtc, IGT_CRTC_IET_LUT,
				   &iet_sample, sizeof(iet_sample));
}

static void iet_get_caps(data_t *data, enum pipe pipe, struct drm_iet_caps *caps)
{
	drmModePropertyBlobRes *blob;
	uint64_t prop_id;

	prop_id = igt_crtc_get_prop(&data->display.crtcs[pipe], IGT_CRTC_IET_LUT_CAPS);
	igt_assert_f(prop_id, "No IET_LUT_CAPS property for pipe %s\n",
		     kmstest_pipe_name(pipe));

	blob = drmModeGetPropertyBlob(data->drm_fd, prop_id);
	igt_assert_f(blob && blob->data, "Failed to get IET_LUT_CAPS blob for pipe %s\n",
		     kmstest_pipe_name(pipe));
	memcpy(caps, blob->data, sizeof(*caps));
	drmModeFreePropertyBlob(blob);

	igt_debug("IET LUT Caps on pipe %s:\n"
		  "  iet_mode           = 0x%x\n"
		  "  nr_iet_lut_entries = %u\n",
		  kmstest_pipe_name(pipe), caps->iet_mode, caps->nr_iet_lut_entries);
}
#endif

#ifdef HAVE_LIBGHE
static void algo_image_enhancement_factor(data_t *data, enum pipe pipe,
					  igt_output_t *output,
					  drmModePropertyBlobRes *global_hist_blob)
{
	struct drm_histogram *histogram_data;
	struct drm_iet_caps iet_caps = {0};
	struct globalhist_args args = {0};
	drmModeModeInfo *mode;
	int i;

	mode = igt_output_get_mode(output);
	histogram_data = (struct drm_histogram *)global_hist_blob->data;

	/* Extract actual histogram values */
	for (i = 0;  i < histogram_data->nr_elements; i++)
		args.histogram[i] = histogram_data->max_rgb[i];

	args.binscount = histogram_data->nr_elements;
	args.resolution_x = mode->hdisplay;
	args.resolution_y = mode->vdisplay;
	args.histogrammode = DRM_MODE_HISTOGRAM_HSV_MAX_RGB;

	igt_debug("Algorithm input: histogrammode=%d, binscount=%d, "
		  "resolution=%dx%d\n",
		  args.histogrammode, args.binscount,
		  args.resolution_x, args.resolution_y);

	iet_get_caps(data, pipe, &iet_caps);

	igt_debug("Making call to global histogram algorithm.\n");

	histogram_compute_generate_data_bin(&args);

	igt_debug("Writing pixel factor blob.\n");

	set_pixel_factor(data, pipe, args.ietlutentries,
			 iet_caps.nr_iet_lut_entries,
			 iet_caps.iet_mode);

	igt_display_commit2(&data->display, COMMIT_ATOMIC);
}
#endif

#ifdef HAVE_LIBDPST
static void dpst_image_enhancement_factor(data_t *data, enum pipe pipe,
					  igt_output_t *output,
					  drmModePropertyBlobRes *global_hist_blob)
{
	int i;
	int max_brightness;
	int initial_brightness;
	int actual_brightness;
	int expected_brightness;
	drmModeModeInfo *mode;
	DD_DPST_ARGS args = {0};
	struct drm_iet_caps iet_caps = {0};
	struct drm_histogram *histogram_data;
	igt_backlight_context_t context = {
		.backlight_dir_path = BACKLIGHT_PATH,
		.path = "intel_backlight",
	};

	mode = igt_output_get_mode(output);
	histogram_data = (struct drm_histogram *)global_hist_blob->data;

	/* Extract actual histogram values */
	for (i = 0; i < histogram_data->nr_elements; i++)
		args.Histogram[i] = histogram_data->max_rgb[i];

	/* Set DPST parameters */
	args.Aggressiveness_Level = DPST_MAX_AGGRESSIVENESS;
	args.Resolution_X = mode->hdisplay;
	args.Resolution_Y = mode->vdisplay;

	igt_info("DPST Algorithm input: Aggressiveness=%d, resolution=%dx%d\n",
		  (int)args.Aggressiveness_Level, (int)args.Resolution_X,
		  (int)args.Resolution_Y);

	iet_get_caps(data, pipe, &iet_caps);

	/* Read max_brightness for tolerance */
	igt_backlight_read(&max_brightness, "max_brightness", &context);

	/* Read actual_brightness BEFORE applying DPST */
	igt_assert_eq(igt_backlight_read(&initial_brightness, "actual_brightness",
					 &context), 0);
	igt_debug("initial_brightness (before DPST) = %d\n", initial_brightness);

	igt_debug("Making call to DPST algorithm.\n");
	set_histogram_data_bin(&args);

	/* Convert percent from DPST library to expected brightness */
	expected_brightness = ((uint64_t)args.DietFactor[DPST_IET_LUT_LENGTH] *
				initial_brightness) / 10000;

	igt_debug("Writing DPST pixel factor blob and adjusting brightness.\n");
	set_pixel_factor(data, pipe, args.DietFactor,
			 iet_caps.nr_iet_lut_entries + 1,
			 iet_caps.iet_mode);

	igt_display_commit2(&data->display, COMMIT_ATOMIC);

	/* Wait for vblank cycles after commit to read actual_brightness */
	igt_wait_for_vblank_count(igt_crtc_for_pipe(&data->display, pipe), 3);

	/* Read max_brightness after DPST applied */
	igt_assert_eq(igt_backlight_read(&actual_brightness, "actual_brightness",
		      &context), 0);
	igt_debug("actual_brightness = %d\n", actual_brightness);

	igt_assert_f(abs(expected_brightness - actual_brightness) <=
		     max_brightness / 100,
		     "Brightness mismatch :\n"
		     "  percent from library = %u\n"
		     "  expected_brightness  = %d\n"
		     "  actual_brightness    = %d\n"
		     "  diff                 = %d\n"
		     "  tolerance (1%%)      = %d\n",
		     args.DietFactor[DPST_IET_LUT_LENGTH],
		     expected_brightness,
		     actual_brightness,
		     abs(expected_brightness - actual_brightness),
		     max_brightness / 100);


	igt_info("DPST test PASSED \n"
		 "  expected = %d\n"
		 "  actual   = %d\n"
		 "  diff     = %d (within tolerance (1%%) %d)\n",
		 expected_brightness,
		 actual_brightness,
		 abs(expected_brightness - actual_brightness),
		 max_brightness / 100);
}
#endif

static void create_monochrome_fbs(data_t *data, drmModeModeInfo *mode)
{
	/* TODO: Extend the tests for different formats/modifiers. */
	/* These frame buffers used to flip monochrome fbs to get histogram event. */
	igt_assert(igt_create_color_pattern_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
					       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
					       0, 0, 0, &data->fb[0]));

	igt_assert(igt_create_color_pattern_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
					       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
					       1, 1, 1, &data->fb[1]));
}

static void create_color_fbs(data_t *data, drmModeModeInfo *mode)
{
	/* TODO: Extend the tests for different formats/modifiers. */
	/* These frame buffers used to flip color fbs to get histogram event. */
	igt_assert(igt_create_color_pattern_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
					       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
					       0.5, 0, 0.5, &data->fb[0]));

	igt_assert(igt_create_color_pattern_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
					       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
					       1, 0, 0, &data->fb[1]));

	igt_assert(igt_create_color_pattern_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
					       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
					       0, 1, 0, &data->fb[2]));

	igt_assert(igt_create_color_pattern_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
					       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
					       0, 0, 1, &data->fb[3]));

	igt_assert(igt_create_color_pattern_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
					       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
					       1, 0, 1, &data->fb[4]));
}

static void flip_fb(data_t *data, enum pipe pipe, igt_output_t *output, struct igt_fb *fb)
{
	igt_plane_set_fb(igt_output_get_plane_type(output, DRM_PLANE_TYPE_PRIMARY), fb);
	igt_display_commit2(&data->display, COMMIT_ATOMIC);
}

/* 25% gray is dark enough that DPST has room to dim the backlight */
#define DPST_REF_GRAY			0.25
#define HIST_EVENT_TIMEOUT_S		2

/* eDP fixture */

/* The exit handler gets no data pointer, so it reaches the state here */
static data_t *exit_data;

static void edp_restore_brightness(data_t *data)
{
	if (data->orig_brightness < 0)
		return;

	igt_backlight_write(data->orig_brightness, "brightness", &data->bl);
	data->orig_brightness = -1;
}

static void edp_setup(data_t *data, enum pipe pipe, igt_output_t *output)
{
	drmModeModeInfo *mode = igt_output_get_mode(output);

	data->edp_pipe = pipe;
	data->edp_output = output;
	data->orig_brightness = -1;

	igt_assert(igt_create_color_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
				       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
				       0, 0, 0, &data->black_fb));
	igt_assert(igt_create_color_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
				       DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
				       DPST_REF_GRAY, DPST_REF_GRAY, DPST_REF_GRAY,
				       &data->gray_fb));

	/* Modeset with something on screen before reading caps */
	flip_fb(data, pipe, output, &data->black_fb);
}

/* Runs after the subtest whether it passed or failed */
static void edp_cleanup(data_t *data)
{
	if (!data->edp_output)
		return;

	if (data->pipe_crc) {
		igt_pipe_crc_free(data->pipe_crc);
		data->pipe_crc = NULL;
	}

	/* Histogram off (cancels pending IET writes), output off */
	cleanup_pipe(data, data->edp_pipe, data->edp_output);
	/* After the histogram is off, so DPST cannot dim the panel again */
	edp_restore_brightness(data);

	igt_remove_fb(data->drm_fd, &data->black_fb);
	igt_remove_fb(data->drm_fd, &data->gray_fb);
	igt_remove_fb(data->drm_fd, &data->gradient_fb);

	data->edp_output = NULL;
	exit_data = NULL;
}

typedef void (*edp_test_t)(data_t *data);

/*
 * Run the test once, on the first eDP output driven by a pipe with
 * histogram support. setup runs after edp_setup().
 */
static void run_edp_test(data_t *data, edp_test_t setup, edp_test_t test)
{
	igt_output_t *output;
	igt_crtc_t *crtc;

	for_each_crtc(&data->display, crtc) {
		if (!igt_crtc_has_prop(crtc, IGT_CRTC_HISTOGRAM_CAPS))
			continue;

		for_each_valid_output_on_crtc(&data->display, crtc, output) {
			if (output->config.connector->connector_type !=
			    DRM_MODE_CONNECTOR_eDP)
				continue;

			igt_display_reset(&data->display);
			igt_output_set_crtc(output, crtc);
			if (!intel_pipe_output_combo_valid(&data->display))
				continue;

			igt_dynamic_f("pipe-%s-%s", kmstest_pipe_name(crtc->pipe),
				      igt_output_name(output)) {
				edp_setup(data, crtc->pipe, output);
				setup(data);
				test(data);
			}

			/* Reached on pass and on failed asserts alike */
			edp_cleanup(data);
			return;
		}
	}

	igt_skip("No connected eDP output on a pipe with histogram support.\n");
}

/*
 * Global histogram under PSR. No vblank waits and no pipe CRC here: both
 * keep PSR from entering.
 */
static void global_psr_setup(data_t *data)
{
	igt_output_t *output = data->edp_output;

	igt_require_f(psr_sink_support(data->drm_fd, data->debugfs_fd,
				       PSR_MODE_2_SEL_FETCH, output),
		      "eDP panel has no PSR2 selective update support\n");
	igt_assert(psr_enable(data->drm_fd, data->debugfs_fd,
			      PSR_MODE_2_SEL_FETCH, output));

	enable_and_verify_global_histogram(data, data->edp_pipe);

	igt_require_f(selective_fetch_check(data->debugfs_fd, output),
		      "PSR2 selective fetch not enabled on %s\n", igt_output_name(output));
	igt_assert_f(psr_wait_entry(data->debugfs_fd, PSR_MODE_2_SEL_FETCH, output),
		     "PSR did not enter on the static black image\n");
}

static void global_psr(data_t *data)
{
	igt_output_t *output = data->edp_output;
	drmModePropertyBlobRes *blob;
	struct udev_monitor *mon;
	bool hist_event;

	mon = igt_watch_uevents();
	igt_flush_uevents(mon);
	flip_fb(data, data->edp_pipe, output, &data->gray_fb);
	hist_event = igt_global_histogram_event_detected(mon, HIST_EVENT_TIMEOUT_S);
	igt_cleanup_uevents(mon);
	igt_assert_f(hist_event,
		     "No histogram event after flipping to gray from PSR self-refresh\n");

	blob = get_global_histogram_data(data, data->edp_pipe);
	igt_assert_f(blob && blob->data, "Failed to get HISTOGRAM_DATA blob\n");
	drmModeFreePropertyBlob(blob);

	igt_assert_f(psr_wait_entry(data->debugfs_fd, PSR_MODE_2_SEL_FETCH, output),
		     "PSR did not enter again after the histogram event\n");
	psr_sink_error_check(data->debugfs_fd, PSR_MODE_2_SEL_FETCH, output);
}

static void global_psr_idle(data_t *data)
{
	igt_output_t *output = data->edp_output;
	struct udev_monitor *mon;
	bool hist_event;

	mon = igt_watch_uevents();
	igt_flush_uevents(mon);
	hist_event = igt_global_histogram_event_detected(mon, HIST_EVENT_TIMEOUT_S);
	igt_cleanup_uevents(mon);
	igt_assert_f(!hist_event,
		     "Histogram event on a static image in PSR self-refresh\n");

	igt_assert_f(psr_wait_entry(data->debugfs_fd, PSR_MODE_2_SEL_FETCH, output),
		     "PSR not in self-refresh after %d s on a static image\n",
		     HIST_EVENT_TIMEOUT_S);
}

#ifdef HAVE_LIBDPST
/*
 * dpst-reference-capture
 *
 * Flip from black to 25% gray, then at the maximum aggressiveness level
 * measure the panel once with a neutral IET entry (pixels x1.0, backlight 100%) and once with
 * the entry computed by the DPST library, and log both. This is a
 * data-gathering test: it only asserts that the captured data is usable,
 * not that the DPST result is good.
 */
#define DPST_REF_BRIGHTNESS_PCT		80	/* start brightness, % of max */
#define DPST_IET_ENTRY_LEN		(DPST_IET_LUT_LENGTH + 1)
/* The kernel programs IET samples in 1.9 fixed point, so 512 is 1.0 */
#define IET_SAMPLE_UNITY		512
/* Last element of an IET entry: backlight in x100 percent, 10000 is 100% */
#define IET_BACKLIGHT_FULL		10000
#define DPST_LIB_MAX_CALLS		1000
#define DPST_LIB_STABLE_CALLS		5
#define HIST_EVENT_RETRIES		5
#define BL_SETTLE_MAX_FRAMES		30
/* Time allowed for the kernel to phase the backlight back after disable */
#define DPST_RESTORE_MAX_FRAMES		120
/* An IET entry with a clearly visible effect: pixels x1.25, backlight 50% */
#define IET_SAMPLE_BOOST		640
#define IET_BACKLIGHT_HALF		5000
/* dpst-psr-exit-on-iet-write: entries in the blob, one is written per frame */
#define DPST_PSR_IET_ENTRIES		60

/*
 * The bins split the pixel range evenly, so a solid gray lands in the bin at
 * the same fraction of the bin count: 0.25 * 32 = bin 8, at any pixel bit depth.
 */
#define DPST_REF_PEAK_BIN		((int)(DPST_REF_GRAY * DPST_BIN_COUNT))

struct hist_bins {
	uint32_t bin[DPST_BIN_COUNT];
	uint64_t sum;
	int peak;
};

struct dpst_ref_capture {
	int bl_set;		/* brightness written before enabling the histogram */
	int bl_base;		/* actual_brightness with the neutral entry */
	int bl_dpst;		/* actual_brightness with the library entry */
	int bl_restored;	/* actual_brightness after neutral entry + disable */
	int lib_calls;
	bool lib_converged;
	struct hist_bins hist;
	uint32_t entry[DPST_IET_ENTRY_LEN];
	igt_crc_t crc_base;
	igt_crc_t crc_dpst;
};

/* On crash or signal, display commits are unsafe: only restore brightness */
static void edp_exit_handler(int sig)
{
	if (exit_data)
		edp_restore_brightness(exit_data);
}

/* Setup for the DPST tests, after edp_setup() */
static void dpst_setup(data_t *data)
{
	static bool exit_handler_installed;
	struct drm_histogram_caps hist_caps;

	memset(&data->bl, 0, sizeof(data->bl));
	snprintf(data->bl.backlight_dir_path, sizeof(data->bl.backlight_dir_path),
		 "%s", BACKLIGHT_PATH);
	snprintf(data->bl.path, sizeof(data->bl.path), "intel_backlight");

	igt_require_f(igt_backlight_read(&data->bl.max, "max_brightness", &data->bl) == 0,
		      "No %s/%s\n", BACKLIGHT_PATH, data->bl.path);
	igt_require_f(data->bl.max > 0, "%s/%s has max_brightness 0\n",
		      BACKLIGHT_PATH, data->bl.path);
	igt_assert_eq(igt_backlight_read(&data->orig_brightness, "brightness",
					 &data->bl), 0);

	exit_data = data;
	if (!exit_handler_installed) {
		igt_install_exit_handler(edp_exit_handler);
		exit_handler_installed = true;
	}

	iet_get_caps(data, data->edp_pipe, &data->iet_caps);
	igt_assert_f(data->iet_caps.nr_iet_lut_entries == DPST_IET_LUT_LENGTH,
		     "IET LUT length mismatch: kernel %u, DPST library %d\n",
		     data->iet_caps.nr_iet_lut_entries, DPST_IET_LUT_LENGTH);

	get_histogram_caps(data, data->edp_pipe, &hist_caps);
	igt_assert_f(hist_caps.bins_count == DPST_BIN_COUNT,
		     "Histogram bin count mismatch: kernel %u, DPST library %d\n",
		     hist_caps.bins_count, DPST_BIN_COUNT);
}

/* Helpers */

/* Read actual_brightness once per frame until two reads agree */
static int bl_read_settled(data_t *data)
{
	igt_crtc_t *crtc = igt_crtc_for_pipe(&data->display, data->edp_pipe);
	int prev = -1, cur = -1;
	int i;

	for (i = 0; i < BL_SETTLE_MAX_FRAMES; i++) {
		igt_wait_for_vblank_count(crtc, 1);
		igt_assert_eq(igt_backlight_read(&cur, "actual_brightness", &data->bl), 0);
		if (cur == prev)
			return cur;
		prev = cur;
	}

	igt_warn("actual_brightness did not settle within %d frames\n",
		 BL_SETTLE_MAX_FRAMES);

	return cur;
}

/* Pixels x1.0 and backlight 100%: an entry that changes nothing */
static void iet_neutral_entry(uint32_t entry[DPST_IET_ENTRY_LEN])
{
	int i;

	for (i = 0; i < DPST_IET_LUT_LENGTH; i++)
		entry[i] = IET_SAMPLE_UNITY;
	entry[DPST_IET_LUT_LENGTH] = IET_BACKLIGHT_FULL;
}

static void iet_commit(data_t *data, uint32_t entry[DPST_IET_ENTRY_LEN])
{
	set_pixel_factor(data, data->edp_pipe, entry, DPST_IET_ENTRY_LEN,
			 data->iet_caps.iet_mode);
	igt_display_commit2(&data->display, COMMIT_ATOMIC);
}

/*
 * Flip from the contrast fb to the pattern fb and wait for the histogram
 * event caused by that change. The contrast fb's own events are flushed
 * first, so the histogram read afterwards belongs to the pattern.
 */
static bool hist_wait_event(data_t *data, struct igt_fb *contrast,
			    struct igt_fb *pattern)
{
	igt_crtc_t *crtc = igt_crtc_for_pipe(&data->display, data->edp_pipe);
	struct udev_monitor *mon = igt_watch_uevents();
	bool got_event = false;
	int i;

	for (i = 0; i < HIST_EVENT_RETRIES && !got_event; i++) {
		flip_fb(data, data->edp_pipe, data->edp_output, contrast);
		igt_wait_for_vblank_count(crtc, 2);
		igt_flush_uevents(mon);

		flip_fb(data, data->edp_pipe, data->edp_output, pattern);
		got_event = igt_global_histogram_event_detected(mon, HIST_EVENT_TIMEOUT_S);
	}

	igt_cleanup_uevents(mon);

	return got_event;
}

static void hist_read_bins(data_t *data, struct hist_bins *out)
{
	drmModePropertyBlobRes *blob;
	struct drm_histogram *hist;
	int i;

	memset(out, 0, sizeof(*out));

	blob = get_global_histogram_data(data, data->edp_pipe);
	igt_assert_f(blob && blob->data, "Failed to get HISTOGRAM_DATA blob\n");
	hist = blob->data;

	/* The kernel may append the IET write progress after the bins */
	igt_assert_f(hist->nr_elements >= DPST_BIN_COUNT,
		     "Histogram has %u elements, need at least %d\n",
		     hist->nr_elements, DPST_BIN_COUNT);

	for (i = 0; i < DPST_BIN_COUNT; i++) {
		out->bin[i] = hist->max_rgb[i];
		out->sum += out->bin[i];
		if (out->bin[i] > out->bin[out->peak])
			out->peak = i;
	}

	drmModeFreePropertyBlob(blob);
}

/*
 * Run the DPST library on one histogram until its output stops changing.
 * The library keeps static state and smooths its output over calls, so a
 * single call returns a partly converged result.
 */
static bool dpst_compute_entry(const struct hist_bins *hist, uint32_t aggr,
			       drmModeModeInfo *mode,
			       uint32_t entry[DPST_IET_ENTRY_LEN], int *nr_calls)
{
	uint32_t prev[DPST_IET_ENTRY_LEN] = {};
	DD_DPST_ARGS args = {};
	int stable = 0;
	int i;

	args.PipeId = DPST_PIPE_A;
	args.AlgorithmVersion = DPST_ALGORITHM_VERSION_8_0;
	args.Aggressiveness_Level = aggr;
	args.Resolution_X = mode->hdisplay;
	args.Resolution_Y = mode->vdisplay;
	memcpy(args.Histogram, hist->bin, sizeof(args.Histogram));

	for (i = 1; i <= DPST_LIB_MAX_CALLS; i++) {
		set_histogram_data_bin(&args);

		if (!memcmp(prev, args.DietFactor, sizeof(prev))) {
			if (++stable >= DPST_LIB_STABLE_CALLS)
				break;
		} else {
			stable = 0;
		}
		memcpy(prev, args.DietFactor, sizeof(prev));
	}

	memcpy(entry, args.DietFactor, sizeof(args.DietFactor));
	*nr_calls = min(i, DPST_LIB_MAX_CALLS);

	if (stable < DPST_LIB_STABLE_CALLS) {
		igt_warn("DPST library did not converge in %d calls\n",
			 DPST_LIB_MAX_CALLS);
		return false;
	}

	return true;
}

/*
 * With black on screen, enable the histogram, flip to 25% gray, read its
 * histogram and let the DPST library compute an IET entry for it at the
 * maximum aggressiveness level. Returns whether the library converged.
 */
static bool dpst_gray_entry(data_t *data, struct hist_bins *hist,
			    uint32_t entry[DPST_IET_ENTRY_LEN], int *nr_calls)
{
	drmModeModeInfo *mode = igt_output_get_mode(data->edp_output);
	uint32_t lib_bl;
	bool converged;

	enable_and_verify_global_histogram(data, data->edp_pipe);

	igt_assert_f(hist_wait_event(data, &data->black_fb, &data->gray_fb),
		     "No histogram event after flipping to gray\n");
	hist_read_bins(data, hist);

	if (abs(hist->peak - DPST_REF_PEAK_BIN) > 1)
		igt_warn("Histogram peak in bin %d, expected %d\n",
			 hist->peak, DPST_REF_PEAK_BIN);

	converged = dpst_compute_entry(hist, DPST_MAX_AGGRESSIVENESS, mode,
				       entry, nr_calls);

	/* Never send 0%, it blanks the panel */
	lib_bl = entry[DPST_IET_LUT_LENGTH];
	igt_assert_f(lib_bl > 0 && lib_bl <= IET_BACKLIGHT_FULL,
		     "DPST library backlight %u out of range (0, %d]\n",
		     lib_bl, IET_BACKLIGHT_FULL);

	return converged;
}

/* Tests */

static void dpst_ref_log(uint64_t pixels, int tol,
			 const struct dpst_ref_capture *cap)
{
	char line[1024];
	double saving;
	int i, len;

	saving = cap->bl_base ?
		 100.0 * (cap->bl_base - cap->bl_dpst) / cap->bl_base : 0.0;

	igt_info("DPST-REF columns: bl_set,bl_base,bl_dpst,bl_restored,saving_pct,"
		 "lib_bl,lib_calls,lib_converged,hist_peak,hist_peak_expected,"
		 "hist_sum,pixels,lut_first,lut_mid,lut_last,crc_changed,bl_restore_ok\n");

	/* grep for "DPST-REF," to collect the values */
	igt_info("DPST-REF,%d,%d,%d,%d,%.1f,%u,%d,%s,%d,%d,%" PRIu64 ",%" PRIu64
		 ",%u,%u,%u,%s,%s\n",
		 cap->bl_set, cap->bl_base, cap->bl_dpst, cap->bl_restored,
		 saving, cap->entry[DPST_IET_LUT_LENGTH],
		 cap->lib_calls, cap->lib_converged ? "yes" : "no",
		 cap->hist.peak, DPST_REF_PEAK_BIN,
		 cap->hist.sum, pixels,
		 cap->entry[1], cap->entry[DPST_IET_LUT_LENGTH / 2],
		 cap->entry[DPST_IET_LUT_LENGTH - 1],
		 igt_check_crc_equal(&cap->crc_base, &cap->crc_dpst) ? "no" : "yes",
		 abs(cap->bl_restored - cap->bl_set) <= tol ? "yes" : "no");

	len = snprintf(line, sizeof(line), "DPST-REF-HIST");
	for (i = 0; i < DPST_BIN_COUNT; i++)
		len += snprintf(line + len, sizeof(line) - len, ",%u", cap->hist.bin[i]);
	igt_info("%s\n", line);

	len = snprintf(line, sizeof(line), "DPST-REF-LUT");
	for (i = 0; i < DPST_IET_ENTRY_LEN; i++)
		len += snprintf(line + len, sizeof(line) - len, ",%u", cap->entry[i]);
	igt_info("%s\n", line);
}

static void dpst_reference_capture(data_t *data)
{
	igt_crtc_t *crtc = igt_crtc_for_pipe(&data->display, data->edp_pipe);
	drmModeModeInfo *mode = igt_output_get_mode(data->edp_output);
	int tol = max(data->bl.max / 100, 1);
	uint32_t neutral[DPST_IET_ENTRY_LEN];
	struct dpst_ref_capture cap = {};

	data->pipe_crc = igt_pipe_crc_new(data->drm_fd, crtc->crtc_index,
					  IGT_PIPE_CRC_SOURCE_AUTO);
	iet_neutral_entry(neutral);

	igt_info("DPST aggressiveness level: %d\n", DPST_MAX_AGGRESSIVENESS);

	/* 1. Known start brightness; the kernel caches it as "100%" on enable */
	cap.bl_set = data->bl.max * DPST_REF_BRIGHTNESS_PCT / 100;
	igt_assert_eq(igt_backlight_write(cap.bl_set, "brightness", &data->bl), 0);

	/* 2. Black is on screen since edp_setup(): gray histogram, library entry */
	cap.lib_converged = dpst_gray_entry(data, &cap.hist, cap.entry,
					    &cap.lib_calls);

	/* 3. Baseline: neutral entry, pixels x1.0 and backlight 100% */
	iet_commit(data, neutral);
	cap.bl_base = bl_read_settled(data);
	igt_pipe_crc_collect_crc(data->pipe_crc, &cap.crc_base);

	igt_assert_f(abs(cap.bl_base - cap.bl_set) <= tol,
		     "Neutral entry changed the backlight: set %d, read %d\n",
		     cap.bl_set, cap.bl_base);

	/* 4. DPST on */
	iet_commit(data, cap.entry);
	cap.bl_dpst = bl_read_settled(data);
	igt_pipe_crc_collect_crc(data->pipe_crc, &cap.crc_dpst);

	igt_assert_f(cap.bl_dpst <= cap.bl_base + tol,
		     "DPST raised the backlight: base %d, dpst %d\n",
		     cap.bl_base, cap.bl_dpst);

	/* 5. Clean off: neutral entry first (kernel does not restore), then disable */
	iet_commit(data, neutral);
	configure_and_verify_histogram(data, data->edp_pipe, &data->caps_data, false);
	cap.bl_restored = bl_read_settled(data);

	dpst_ref_log((uint64_t)mode->hdisplay * mode->vdisplay, tol, &cap);
}

static void dpst_backlight_reduction(data_t *data)
{
	int tol = max(data->bl.max / 100, 1);
	uint32_t neutral[DPST_IET_ENTRY_LEN];
	uint32_t entry[DPST_IET_ENTRY_LEN];
	struct hist_bins hist;
	int bl_set, bl_ref, bl_dpst, bl_expected;
	uint32_t lib_bl;
	int nr_calls;

	iet_neutral_entry(neutral);

	/* 1. Disabled reference: the kernel saves this as "100%" on enable */
	bl_set = data->bl.max * DPST_REF_BRIGHTNESS_PCT / 100;
	igt_assert_eq(igt_backlight_write(bl_set, "brightness", &data->bl), 0);
	bl_ref = bl_read_settled(data);

	/* 2. Black is on screen since edp_setup(): gray histogram, library entry */
	dpst_gray_entry(data, &hist, entry, &nr_calls);
	lib_bl = entry[DPST_IET_LUT_LENGTH];
	igt_assert_f(lib_bl < IET_BACKLIGHT_FULL,
		     "DPST library asks for no backlight reduction on 25%% gray\n");

	/* 3. DPST on */
	iet_commit(data, entry);
	bl_dpst = bl_read_settled(data);

	/* Same rounding as the kernel */
	bl_expected = DIV_ROUND_CLOSEST(lib_bl * bl_ref, IET_BACKLIGHT_FULL);
	igt_info("Backlight: reference %d, DPST %d, expected %d (%u/%d)\n",
		 bl_ref, bl_dpst, bl_expected, lib_bl, IET_BACKLIGHT_FULL);

	igt_assert_f(bl_dpst < bl_ref,
		     "DPST did not reduce the backlight: reference %d, DPST %d\n",
		     bl_ref, bl_dpst);
	igt_assert_f(abs(bl_dpst - bl_expected) <= tol,
		     "Backlight %d, expected %d (+-%d)\n",
		     bl_dpst, bl_expected, tol);

	/* 4. Clean off: neutral entry first (kernel does not restore), then disable */
	iet_commit(data, neutral);
	configure_and_verify_histogram(data, data->edp_pipe, &data->caps_data, false);
}

static void dpst_disable_restore(data_t *data)
{
	igt_crtc_t *crtc = igt_crtc_for_pipe(&data->display, data->edp_pipe);
	int tol = max(data->bl.max / 100, 1);
	uint32_t entry[DPST_IET_ENTRY_LEN];
	igt_crc_t crc_ref, crc_restored;
	int bl_set, bl_ref, bl_dpst, bl, bl_peak;
	struct hist_bins hist;
	int nr_calls, frames;

	data->pipe_crc = igt_pipe_crc_new(data->drm_fd, crtc->crtc_index,
					  IGT_PIPE_CRC_SOURCE_AUTO);

	/* 1. Disabled reference: brightness and the unenhanced gray picture */
	bl_set = data->bl.max * DPST_REF_BRIGHTNESS_PCT / 100;
	igt_assert_eq(igt_backlight_write(bl_set, "brightness", &data->bl), 0);
	bl_ref = bl_read_settled(data);

	flip_fb(data, data->edp_pipe, data->edp_output, &data->gray_fb);
	igt_pipe_crc_collect_crc(data->pipe_crc, &crc_ref);
	flip_fb(data, data->edp_pipe, data->edp_output, &data->black_fb);

	/* 2. Gray histogram, library entry, applied */
	dpst_gray_entry(data, &hist, entry, &nr_calls);
	igt_assert_f(entry[DPST_IET_LUT_LENGTH] < IET_BACKLIGHT_FULL,
		     "DPST library asks for no backlight reduction on 25%% gray\n");

	iet_commit(data, entry);
	bl_dpst = bl_read_settled(data);
	igt_assert_f(bl_dpst < bl_ref,
		     "DPST did not reduce the backlight: reference %d, DPST %d\n",
		     bl_ref, bl_dpst);

	/* 3. Disable with the DPST entry still applied */
	configure_and_verify_histogram(data, data->edp_pipe, &data->caps_data, false);

	/* 4. Follow the backlight until it is back at the reference */
	bl = bl_dpst;
	bl_peak = bl_dpst;
	for (frames = 0; frames < DPST_RESTORE_MAX_FRAMES; frames++) {
		igt_wait_for_vblank_count(crtc, 1);
		igt_assert_eq(igt_backlight_read(&bl, "actual_brightness", &data->bl), 0);
		bl_peak = max(bl_peak, bl);
		if (abs(bl - bl_ref) <= tol)
			break;
	}

	igt_info("Backlight: reference %d, DPST %d, after disable %d (peak %d) in %d frames\n",
		 bl_ref, bl_dpst, bl, bl_peak, frames);

	igt_assert_f(abs(bl - bl_ref) <= tol,
		     "Backlight not restored on histogram disable: reference %d, "
		     "still %d after %d frames\n", bl_ref, bl, DPST_RESTORE_MAX_FRAMES);
	igt_assert_f(bl_peak <= bl_ref + tol,
		     "Backlight overshot on restore: reference %d, peak %d\n",
		     bl_ref, bl_peak);

	/* 5. The pixel enhancement must be gone too */
	igt_pipe_crc_collect_crc(data->pipe_crc, &crc_restored);
	igt_assert_f(igt_check_crc_equal(&crc_ref, &crc_restored),
		     "Picture not restored on histogram disable\n");
}

/*
 * A full screen solid colour takes a path of the DPST library where some
 * levels share their settings, so use a gradient: it fills all the bins
 * evenly and every level gives a different result.
 */
static void dpst_aggressiveness(data_t *data)
{
	drmModeModeInfo *mode = igt_output_get_mode(data->edp_output);
	uint32_t lib_bl[DPST_MAX_AGGRESSIVENESS + 1];
	int bl[DPST_MAX_AGGRESSIVENESS + 1];
	int tol = max(data->bl.max / 100, 1);
	uint32_t neutral[DPST_IET_ENTRY_LEN];
	uint32_t entry[DPST_IET_ENTRY_LEN];
	struct hist_bins hist;
	int bl_set, bl_ref, nr_calls;
	uint32_t level;
	cairo_t *cr;

	iet_neutral_entry(neutral);

	igt_assert(igt_create_fb(data->drm_fd, mode->hdisplay, mode->vdisplay,
				 DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
				 &data->gradient_fb));
	cr = igt_get_cairo_ctx(data->drm_fd, &data->gradient_fb);
	igt_paint_color_gradient(cr, 0, 0, mode->hdisplay, mode->vdisplay, 1, 1, 1);
	igt_put_cairo_ctx(cr);

	/* Disabled reference: the kernel saves this as "100%" on each enable */
	bl_set = data->bl.max * DPST_REF_BRIGHTNESS_PCT / 100;
	igt_assert_eq(igt_backlight_write(bl_set, "brightness", &data->bl), 0);
	bl_ref = bl_read_settled(data);

	/* One full DPST session per level, from histogram enable to disable */
	for (level = 1; level <= DPST_MAX_AGGRESSIVENESS; level++) {
		enable_and_verify_global_histogram(data, data->edp_pipe);
		igt_assert_f(hist_wait_event(data, &data->black_fb, &data->gradient_fb),
			     "No histogram event after flipping to the gradient\n");
		hist_read_bins(data, &hist);

		dpst_compute_entry(&hist, level, mode, entry, &nr_calls);
		lib_bl[level] = entry[DPST_IET_LUT_LENGTH];
		/* Never send 0%, it blanks the panel */
		igt_assert_f(lib_bl[level] > 0 && lib_bl[level] <= IET_BACKLIGHT_FULL,
			     "DPST library backlight %u out of range (0, %d] at level %u\n",
			     lib_bl[level], IET_BACKLIGHT_FULL, level);

		iet_commit(data, entry);
		bl[level] = bl_read_settled(data);

		igt_info("Level %u: library backlight %u/%d, panel backlight %d (reference %d), %d library calls\n",
			 level, lib_bl[level], IET_BACKLIGHT_FULL, bl[level], bl_ref,
			 nr_calls);

		/* Neutral entry first (backlight back to the reference), then disable */
		iet_commit(data, neutral);
		configure_and_verify_histogram(data, data->edp_pipe,
					       &data->caps_data, false);
	}

	for (level = 2; level <= DPST_MAX_AGGRESSIVENESS; level++) {
		igt_assert_f(lib_bl[level] < lib_bl[level - 1],
			     "DPST library backlight did not decrease from level %u to %u: %u -> %u\n",
			     level - 1, level, lib_bl[level - 1], lib_bl[level]);
		igt_assert_f(bl[level] <= bl[level - 1] + tol,
			     "Panel backlight rose from level %u to %u: %d -> %d\n",
			     level - 1, level, bl[level - 1], bl[level]);
	}
}

static void dpst_negative_disabled(data_t *data)
{
	igt_crtc_t *crtc = igt_crtc_for_pipe(&data->display, data->edp_pipe);
	int tol = max(data->bl.max / 100, 1);
	uint32_t entry[DPST_IET_ENTRY_LEN];
	igt_crc_t crc_ref, crc_iet;
	struct udev_monitor *mon;
	int bl_set, bl_ref, bl_iet, bl_enabled;
	bool got_event;
	int i;

	data->pipe_crc = igt_pipe_crc_new(data->drm_fd, crtc->crtc_index,
					  IGT_PIPE_CRC_SOURCE_AUTO);

	for (i = 0; i < DPST_IET_LUT_LENGTH; i++)
		entry[i] = IET_SAMPLE_BOOST;
	entry[DPST_IET_LUT_LENGTH] = IET_BACKLIGHT_HALF;

	/* 1. Reference with the histogram never enabled: brightness and gray picture */
	bl_set = data->bl.max * DPST_REF_BRIGHTNESS_PCT / 100;
	igt_assert_eq(igt_backlight_write(bl_set, "brightness", &data->bl), 0);
	bl_ref = bl_read_settled(data);

	flip_fb(data, data->edp_pipe, data->edp_output, &data->gray_fb);
	igt_pipe_crc_collect_crc(data->pipe_crc, &crc_ref);

	/* 2. Commit the entry; igt_display_commit2() asserts that it succeeds */
	mon = igt_watch_uevents();
	igt_flush_uevents(mon);

	iet_commit(data, entry);
	bl_iet = bl_read_settled(data);
	igt_pipe_crc_collect_crc(data->pipe_crc, &crc_iet);
	got_event = igt_global_histogram_event_detected(mon, HIST_EVENT_TIMEOUT_S);
	igt_cleanup_uevents(mon);

	igt_info("Backlight: reference %d, after IET commit %d\n", bl_ref, bl_iet);

	/* 3. The entry must have no effect */
	igt_assert_f(abs(bl_iet - bl_ref) <= tol,
		     "IET entry changed the backlight with the histogram disabled: %d -> %d\n",
		     bl_ref, bl_iet);
	igt_assert_f(igt_check_crc_equal(&crc_ref, &crc_iet),
		     "IET entry changed the picture with the histogram disabled\n");
	igt_assert_f(!got_event,
		     "Histogram event with the histogram disabled\n");

	/* 4. Enabling the histogram later must not apply the entry either */
	enable_and_verify_global_histogram(data, data->edp_pipe);
	flip_fb(data, data->edp_pipe, data->edp_output, &data->black_fb);
	bl_enabled = bl_read_settled(data);

	igt_info("Backlight after histogram enable: %d\n", bl_enabled);

	igt_assert_f(abs(bl_enabled - bl_ref) <= tol,
		     "IET entry committed with the histogram disabled was applied "
		     "after enable: backlight %d -> %d\n", bl_ref, bl_enabled);

	configure_and_verify_histogram(data, data->edp_pipe, &data->caps_data, false);
}

/*
 * The histogram is running when its property reads back enabled and a
 * picture change raises a histogram event.
 */
static void hist_assert_running(data_t *data, const char *when)
{
	igt_assert_f(is_global_histogram_enabled(data, data->edp_pipe),
		     "Histogram property reads back disabled %s\n", when);
	igt_assert_f(hist_wait_event(data, &data->black_fb, &data->gray_fb),
		     "No histogram event %s\n", when);
}

static void dpst_dpms(data_t *data)
{
	drmModeConnector *connector = data->edp_output->config.connector;

	enable_and_verify_global_histogram(data, data->edp_pipe);
	hist_assert_running(data, "before DPMS off");

	kmstest_set_connector_dpms(data->drm_fd, connector, DRM_MODE_DPMS_OFF);
	kmstest_set_connector_dpms(data->drm_fd, connector, DRM_MODE_DPMS_ON);

	hist_assert_running(data, "after DPMS on");
}

static void dpst_suspend(data_t *data)
{
	enable_and_verify_global_histogram(data, data->edp_pipe);
	hist_assert_running(data, "before suspend");

	igt_system_suspend_autoresume(SUSPEND_STATE_MEM, SUSPEND_TEST_NONE);

	hist_assert_running(data, "after resume");
}

/*
 * The kernel writes one IET entry per frame from a worker, without an
 * atomic commit, so nothing else wakes the panel from self-refresh. No
 * vblank waits and no pipe CRC here: both keep PSR from entering.
 */
static void dpst_psr_exit_on_iet_write(data_t *data)
{
	drmModeModeInfo *mode = igt_output_get_mode(data->edp_output);
	igt_output_t *output = data->edp_output;
	uint32_t ramp[DPST_PSR_IET_ENTRIES * DPST_IET_ENTRY_LEN];
	uint32_t entry[DPST_IET_ENTRY_LEN], neutral[DPST_IET_ENTRY_LEN];
	uint64_t window_ns = (uint64_t)DPST_PSR_IET_ENTRIES * NSEC_PER_SEC / mode->vrefresh;
	uint64_t stuck_ns = 0;
	struct timespec start = {};
	struct udev_monitor *mon;
	struct hist_bins hist;
	bool hist_event;
	int nr_calls;
	int i, k;

	igt_require_f(psr_sink_support(data->drm_fd, data->debugfs_fd,
				       PSR_MODE_2_SEL_FETCH, output),
		      "eDP panel has no PSR2 selective update support\n");
	igt_assert(psr_enable(data->drm_fd, data->debugfs_fd,
			      PSR_MODE_2_SEL_FETCH, output));

	iet_neutral_entry(neutral);
	dpst_gray_entry(data, &hist, entry, &nr_calls);

	igt_require_f(selective_fetch_check(data->debugfs_fd, output),
		      "PSR2 selective fetch not enabled on %s\n", igt_output_name(output));
	igt_assert_f(psr_wait_entry(data->debugfs_fd, PSR_MODE_2_SEL_FETCH, output),
		     "PSR did not enter on the static gray image\n");

	/* Step from the neutral entry to the library entry */
	for (k = 0; k < DPST_PSR_IET_ENTRIES; k++)
		for (i = 0; i < DPST_IET_ENTRY_LEN; i++)
			ramp[k * DPST_IET_ENTRY_LEN + i] = neutral[i] +
				((int64_t)entry[i] - neutral[i]) * (k + 1) /
				DPST_PSR_IET_ENTRIES;

	mon = igt_watch_uevents();
	set_pixel_factor(data, data->edp_pipe, ramp, ARRAY_SIZE(ramp),
			 data->iet_caps.iet_mode);
	igt_display_commit2(&data->display, COMMIT_ATOMIC);

	/* About once per frame, PSR must not stay in self-refresh */
	igt_nsec_elapsed(&start);
	while (igt_nsec_elapsed(&start) < window_ns) {
		if (!psr_wait_update(data->debugfs_fd, PSR_MODE_2_SEL_FETCH, output)) {
			stuck_ns = igt_nsec_elapsed(&start);
			break;
		}
		usleep(USEC_PER_SEC / mode->vrefresh);
	}

	/* A histogram event cancels the pending entries */
	hist_event = igt_global_histogram_event_detected(mon, 0);
	igt_cleanup_uevents(mon);
	igt_assert_f(!hist_event,
		     "Histogram event during the IET write on a static image\n");

	igt_assert_f(!stuck_ns,
		     "PSR stayed in self-refresh during the IET write, at about entry %u of %d\n",
		     (unsigned int)(stuck_ns * mode->vrefresh / NSEC_PER_SEC) + 1,
		     DPST_PSR_IET_ENTRIES);

	igt_assert_f(psr_wait_entry(data->debugfs_fd, PSR_MODE_2_SEL_FETCH, output),
		     "PSR did not enter again after the last IET entry\n");

	iet_commit(data, neutral);
}
#endif

static void prepare_pipe(data_t *data, enum pipe pipe, igt_output_t *output, bool color_fb)
{
	int i;
	struct udev_monitor *mon = igt_watch_uevents();
	drmModeModeInfo *mode = igt_output_get_mode(output);
	bool event_detected = false;
	int fb_count = color_fb ? 5 : 2;

	if (color_fb)
		create_color_fbs(data, mode);
	else
		create_monochrome_fbs(data, mode);

	flip_fb(data, pipe, output, &data->fb[0]);
	enable_and_verify_global_histogram(data, pipe);

	igt_flush_uevents(mon);
	for (i = 1; i <= FLIP_COUNT; i++) {
		flip_fb(data, pipe, output, &data->fb[i % fb_count]);

		/* TODO: for handling multiple interrupts/events */
		/* Flip and break as soon as a histogram event is detected. */
		if (igt_global_histogram_event_detected(mon, 0)) {
			event_detected = true;
			break;
		}
	}

	igt_cleanup_uevents(mon);

	if (!event_detected)
		cleanup_pipe(data, pipe, output);

	igt_assert_f(event_detected, "Histogram event not generated.\n");
}

static void run_global_histogram_pipeline(data_t *data, enum pipe pipe, igt_output_t *output,
					  bool color_fb, test_t test_pixel_factor)
{
	drmModePropertyBlobRes *global_hist_blob = NULL;
	prepare_pipe(data, pipe, output, color_fb);

	if (!is_global_histogram_enabled(data, pipe)) {
		igt_debug("Skipping read: global histogram is disabled on pipe %s\n",
			   kmstest_pipe_name(pipe));
		cleanup_pipe(data, pipe, output);
		igt_skip("Global histogram disabled; skipping histogram data read.\n");
	}

	read_global_histogram(data, pipe, &global_hist_blob);

	if (test_pixel_factor)
		test_pixel_factor(data, pipe, output, global_hist_blob);

	drmModeFreePropertyBlob(global_hist_blob);

	cleanup_pipe(data, pipe, output);
}

static void run_tests_for_global_histogram(data_t *data, bool color_fb,
					   test_t test_pixel_factor)
{
	enum pipe pipe;
	igt_crtc_t *crtc;
	igt_output_t *output;

	for_each_crtc(&data->display, crtc) {
		pipe = crtc->pipe;
		for_each_valid_output_on_crtc(&data->display, crtc, output) {

			if (!igt_crtc_has_prop(crtc, IGT_CRTC_HISTOGRAM_CAPS))
				continue;

			igt_display_reset(&data->display);

			igt_output_set_crtc(output, igt_crtc_for_pipe(&data->display, pipe));
			if (!intel_pipe_output_combo_valid(&data->display))
				continue;

			igt_dynamic_f("pipe-%s-%s",
				      kmstest_pipe_name(pipe),
				      igt_output_name(output))
				      run_global_histogram_pipeline(data, pipe, output,
								    color_fb,
								    test_pixel_factor);
		}
	}
}

static void run_algo_test(data_t *data, bool color_fb)
{
#ifdef HAVE_LIBGHE
	run_tests_for_global_histogram(data, color_fb, algo_image_enhancement_factor);
#else
	igt_skip("Histogram algorithm library not found.\n");
#endif
}

static void run_dpst_test(data_t *data, bool color_fb)
{
#ifdef HAVE_LIBDPST
	run_tests_for_global_histogram(data, color_fb, dpst_image_enhancement_factor);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_reference_capture(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_reference_capture);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_backlight_reduction(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_backlight_reduction);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_disable_restore(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_disable_restore);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_aggressiveness(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_aggressiveness);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_negative_disabled(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_negative_disabled);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_dpms(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_dpms);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_suspend(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_suspend);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

static void run_dpst_psr_exit_on_iet_write(data_t *data)
{
#ifdef HAVE_LIBDPST
	run_edp_test(data, dpst_setup, dpst_psr_exit_on_iet_write);
#else
	igt_skip("DPST algorithm library not found.\n");
#endif
}

int igt_main()
{
	data_t data = {};

	igt_fixture() {
		data.drm_fd = drm_open_driver_master(DRIVER_ANY);
		kmstest_set_vt_graphics_mode();
		igt_display_require(&data.display, data.drm_fd);
		igt_display_require_output(&data.display);
		igt_require(data.display.is_atomic);
		data.debugfs_fd = igt_debugfs_dir(data.drm_fd);
	}

	igt_describe("Test to enable histogram, flip monochrome fbs, wait for histogram "
		     "event and then read the histogram data.");
	igt_subtest_with_dynamic("global-basic")
		run_tests_for_global_histogram(&data, false, NULL);

	igt_describe("Test to enable histogram, flip color fbs, wait for histogram event "
		     "and then read the histogram data.");
	igt_subtest_with_dynamic("global-color")
		run_tests_for_global_histogram(&data, true, NULL);

	igt_describe("Test to enable histogram, flip monochrome fbs, wait for histogram "
		     "event and then read the histogram data and enhance pixels by multiplying "
		     "by a pixel factor using algo.");
	igt_subtest_with_dynamic("algo-basic")
		run_algo_test(&data, false);

	igt_describe("Test to enable histogram, flip color fbs, wait for histogram event "
		     "and then read the histogram data and enhance pixels by multiplying "
		     "by a pixel factor using algo.");
	igt_subtest_with_dynamic("algo-color")
		run_algo_test(&data, true);

	igt_describe("Test to enable histogram, flip monochrome fbs, wait for histogram "
		     "event and then read the histogram data and enhance pixels by multiplying "
		     "by a pixel factor using DPST algorithm with brightness adjustment.");
	igt_subtest_with_dynamic("dpst-basic")
		run_dpst_test(&data, false);

	igt_describe("Test to enable histogram, flip color fbs, wait for histogram event "
		     "and then read the histogram data and enhance pixels by multiplying "
		     "by a pixel factor using DPST algorithm with brightness adjustment.");
	igt_subtest_with_dynamic("dpst-color")
		run_dpst_test(&data, true);

	igt_describe("On an eDP panel, flip from black to 25% gray and, at the maximum "
		     "DPST aggressiveness level, record backlight, pipe CRC, histogram and "
		     "IET entry with a neutral IET entry and with the DPST library entry.");
	igt_subtest_with_dynamic("dpst-reference-capture")
		run_dpst_reference_capture(&data);

	igt_describe("On an eDP panel, read the brightness with the histogram disabled, "
		     "then enable the histogram, flip from black to 25% gray and commit "
		     "the DPST library entry. The backlight must drop to the requested "
		     "percentage of the disabled reference.");
	igt_subtest_with_dynamic("dpst-backlight-reduction")
		run_dpst_backlight_reduction(&data);

	igt_describe("On an eDP panel, commit the DPST library entry for 25% gray and "
		     "disable the histogram without restoring the entry first. The "
		     "backlight and the picture must return to their disabled reference.");
	igt_subtest_with_dynamic("dpst-disable-restore")
		run_dpst_disable_restore(&data);

	igt_describe("On an eDP panel, for each DPST aggressiveness level, enable the "
		     "histogram, flip from black to a gradient and commit the DPST library "
		     "entry. A higher level must request a lower backlight, and the panel "
		     "backlight must not rise with the level.");
	igt_subtest_with_dynamic("dpst-aggressiveness")
		run_dpst_aggressiveness(&data);

	igt_describe("On an eDP panel, with the histogram never enabled, commit an IET "
		     "entry that boosts the pixels and halves the backlight. The commit "
		     "must succeed and be ignored, also after the histogram is enabled.");
	igt_subtest_with_dynamic("dpst-negative-disabled")
		run_dpst_negative_disabled(&data);

	igt_describe("On an eDP panel, enable the histogram, then DPMS off and on. The "
		     "histogram must still be enabled and raise events on picture changes.");
	igt_subtest_with_dynamic("dpst-dpms")
		run_dpst_dpms(&data);

	igt_describe("On an eDP panel, enable the histogram, then suspend to memory and "
		     "resume. The histogram must still be enabled and raise events on "
		     "picture changes.");
	igt_subtest_with_dynamic("dpst-suspend")
		run_dpst_suspend(&data);

	igt_describe("On an eDP panel with PSR2 selective fetch, flip from black to gray "
		     "while PSR is in self-refresh. A histogram event must arrive and PSR "
		     "must enter again.");
	igt_subtest_with_dynamic("global-psr")
		run_edp_test(&data, global_psr_setup, global_psr);

	igt_describe("On an eDP panel with PSR2 selective fetch, keep a static image in "
		     "PSR self-refresh. No histogram event may arrive and PSR must stay in "
		     "self-refresh.");
	igt_subtest_with_dynamic("global-psr-idle")
		run_edp_test(&data, global_psr_setup, global_psr_idle);

	igt_describe("On an eDP panel with PSR2 selective fetch, commit a multi-entry IET "
		     "blob on a static image. PSR must leave self-refresh while the "
		     "entries are written and enter again after the last one.");
	igt_subtest_with_dynamic("dpst-psr-exit-on-iet-write")
		run_dpst_psr_exit_on_iet_write(&data);

	igt_fixture() {
		igt_display_fini(&data.display);
		close(data.debugfs_fd);
		drm_close_driver(data.drm_fd);
	}
}
