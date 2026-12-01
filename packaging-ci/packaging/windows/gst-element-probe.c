/*
 * gst-element-probe -- does a packaged Lightning tree really carry a working
 * GStreamer?
 *
 * The Windows packages bundle GStreamer plugins in `gstreamer-1.0/` beside the
 * executable, and a plugin is dlopen'd rather than linked, so no import table
 * names one and no file listing proves one LOADS. This probe reproduces exactly
 * what SfuMediaEngine::runtimeAvailable() does -- point GST_PLUGIN_PATH at the
 * bundled directory, clear GST_PLUGIN_SYSTEM_PATH, gst_init, then ask the
 * registry for each element by name -- and exits non-zero if any is missing.
 *
 * `--decode FILE...` additionally runs each file through the same decodebin
 * chain the custom-sound importer uses and requires non-empty PCM, so a plugin
 * that registers its factory but cannot decode is still caught.
 *
 * It is built into the packaging image and is never shipped in a package.
 */
#include <gst/gst.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

static int decode_files(int argc, char **argv)
{
    int failed = 0;
    for (int i = 2; i < argc; ++i) {
        gchar *out = g_strconcat(argv[i], ".pcm", NULL);
        gchar *description = g_strdup_printf(
            "filesrc location=\"%s\" ! decodebin ! audioconvert ! "
            "audioresample ! audio/x-raw,format=S16LE,channels=2,rate=48000 ! "
            "filesink location=\"%s\"",
            argv[i], out);
        GError *error = NULL;
        GstElement *pipeline = gst_parse_launch(description, &error);
        g_free(description);
        if (!pipeline) {
            printf("DECODE_FAIL %s: %s\n", argv[i],
                   error ? error->message : "pipeline");
            if (error)
                g_error_free(error);
            g_free(out);
            ++failed;
            continue;
        }
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        GstBus *bus = gst_element_get_bus(pipeline);
        GstMessage *message = gst_bus_timed_pop_filtered(
            bus, 30 * GST_SECOND,
            GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        gboolean ok = FALSE;
        if (message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
            GStatBuf stat;
            ok = g_stat(out, &stat) == 0 && stat.st_size > 44;
            printf("%s %s: %ld PCM bytes\n", ok ? "ok    " : "EMPTY ",
                   argv[i], (long)(ok ? stat.st_size - 44 : 0));
        } else {
            GError *err = NULL;
            gchar *debug = NULL;
            if (message)
                gst_message_parse_error(message, &err, &debug);
            printf("DECODE_FAIL %s: %s\n", argv[i],
                   err ? err->message : "no EOS within 30 s");
            if (err)
                g_error_free(err);
            g_free(debug);
        }
        if (message)
            gst_message_unref(message);
        gst_object_unref(bus);
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        g_remove(out);
        g_free(out);
        if (!ok)
            ++failed;
    }
    printf("gst-element-probe: %d file(s), %d failed to decode\n", argc - 2,
           failed);
    return failed == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    const gboolean decode = argc > 2 && strcmp(argv[1], "--decode") == 0;
    if (argc < 2 || (decode && argc < 3)) {
        fprintf(stderr,
                "usage: gst-element-probe ELEMENT...\n"
                "       gst-element-probe --decode FILE...\n");
        return 2;
    }

    gchar *exe = g_win32_get_package_installation_directory_of_module(NULL);
    if (!exe) {
        fprintf(stderr, "gst-element-probe: cannot resolve the executable directory\n");
        return 2;
    }
    gchar *bundled = g_build_filename(exe, "gstreamer-1.0", NULL);
    if (g_file_test(bundled, G_FILE_TEST_IS_DIR)) {
        g_setenv("GST_PLUGIN_PATH", bundled, TRUE);
        g_setenv("GST_PLUGIN_SYSTEM_PATH", "", TRUE);
    } else {
        fprintf(stderr, "gst-element-probe: no bundled plugin directory at %s\n", bundled);
        return 2;
    }
    printf("plugin path: %s\n", bundled);

    GError *error = NULL;
    if (!gst_init_check(NULL, NULL, &error)) {
        fprintf(stderr, "gst-element-probe: gst_init failed: %s\n",
                error ? error->message : "unknown");
        return 2;
    }

    if (decode)
        return decode_files(argc, argv);

    int missing = 0;
    for (int i = 1; i < argc; ++i) {
        GstElementFactory *factory = gst_element_factory_find(argv[i]);
        if (factory) {
            printf("ok      %s\n", argv[i]);
            gst_object_unref(factory);
        } else {
            printf("MISSING %s\n", argv[i]);
            ++missing;
        }
    }
    printf("gst-element-probe: %d requested, %d missing\n", argc - 1, missing);
    return missing == 0 ? 0 : 1;
}
