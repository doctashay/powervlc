/* Optional IOVideoDecode H.264 decoder. SPDX-License-Identifier: LGPL-2.1-or-later */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_codec.h>
#include <IOVideoDecode/IOVideoDecode.h>
#include "../packetizer/iso_color_tables.h"

#define FAILED_VAR "iovideodecode-failed"

struct decoder_sys_t
{
    iovd_video *video;
};

static int Open(vlc_object_t *);
static void Close(vlc_object_t *);

vlc_module_begin()
    set_shortname("IOVideoDecode")
    set_description(N_("IOVideoDecode hardware H.264 decoder"))
    set_category(CAT_INPUT)
    set_subcategory(SUBCAT_INPUT_VCODEC)
    set_capability("video decoder", 900)
    add_shortcut("iovideodecode")
    set_callbacks(Open, Close)
vlc_module_end()

static void Probe(const struct iovd_device *device, void *opaque)
{
    const struct iovd_caps *caps = &device->caps;
    if ((caps->flags & (IOVD_READY | IOVD_BUSY)) == IOVD_READY &&
        (caps->codec_mask & IOVD_CODEC_H264) &&
        (caps->output_mask & IOVD_OUTPUT_NV12))
        *(bool *)opaque = true;
}

static void Flush(decoder_t *dec)
{
    iovd_video_flush(dec->p_sys->video);
}

static int Output(decoder_t *dec)
{
    iovd_surface *surface;
    int rc;
    while ((rc = iovd_video_receive(dec->p_sys->video, &surface)) == IOVD_OK)
    {
        struct iovd_view view;
        const struct iovd_surface_info *info = iovd_surface_info_get(surface);
        if (!info || iovd_surface_view(surface, &view) != IOVD_OK ||
            !view.y || !view.uv || !view.width || !view.height ||
            (view.width & 1) || (view.height & 1) || view.stride < view.width)
        {
            iovd_surface_release(surface);
            return VLC_EGENERIC;
        }

        video_format_t *fmt = &dec->fmt_out.video;
        fmt->i_width = fmt->i_visible_width = view.width;
        fmt->i_height = fmt->i_visible_height = view.height;
        fmt->i_x_offset = fmt->i_y_offset = 0;
        if (view.color.matrix && view.color.matrix != 2)
            fmt->space = iso_23001_8_mc_to_vlc_coeffs(view.color.matrix);
        if (view.color.primaries && view.color.primaries != 2)
            fmt->primaries = iso_23001_8_cp_to_vlc_primaries(view.color.primaries);
        if (view.color.transfer && view.color.transfer != 2)
            fmt->transfer = iso_23001_8_tc_to_vlc_xfer(view.color.transfer);
        if (view.color.range != IOVD_RANGE_UNKNOWN)
            fmt->b_color_range_full = view.color.range == IOVD_RANGE_FULL;

        picture_t *pic = NULL;
        if (decoder_UpdateVideoFormat(dec) == VLC_SUCCESS)
            pic = decoder_NewPicture(dec);
        if (!pic)
        {
            iovd_surface_release(surface);
            return VLC_EGENERIC;
        }

        for (unsigned plane = 0; plane < 2; ++plane)
        {
            const uint8_t *src = plane ? view.uv : view.y;
            uint8_t *dst = pic->p[plane].p_pixels;
            unsigned lines = plane ? view.height / 2 : view.height;
            for (unsigned y = 0; y < lines; ++y)
            {
                memcpy(dst, src, view.width);
                src += view.stride;
                dst += pic->p[plane].i_pitch;
            }
        }
        pic->date = info->pts;
        pic->b_progressive = true;
        rc = iovd_surface_release(surface);
        if (rc != IOVD_OK)
        {
            picture_Release(pic);
            return VLC_EGENERIC;
        }
        decoder_QueueVideo(dec, pic);
    }
    return rc == IOVD_AGAIN || rc == IOVD_END ? VLC_SUCCESS : VLC_EGENERIC;
}

static int Reload(decoder_t *dec, int rc)
{
    msg_Warn(dec, "IOVideoDecode failed (%s); retrying another decoder",
             iovd_strerror(rc));
    /* The variable survives module reload and prevents selecting us again. */
    var_SetBool(dec, FAILED_VAR, true);
    return VLCDEC_RELOAD;
}

static int Decode(decoder_t *dec, block_t *block)
{
    iovd_video *video = dec->p_sys->video;
    if (!block)
    {
        int rc = iovd_video_drain(video);
        if (rc != IOVD_OK && rc != IOVD_END)
            return Reload(dec, rc);
        return Output(dec) == VLC_SUCCESS ? VLCDEC_SUCCESS : Reload(dec, IOVD_IO_ERROR);
    }
    if (block->i_flags & (BLOCK_FLAG_DISCONTINUITY | BLOCK_FLAG_CORRUPTED))
        Flush(dec);
    if (!block->i_buffer || (block->i_flags & BLOCK_FLAG_CORRUPTED))
    {
        block_Release(block);
        return VLCDEC_SUCCESS;
    }

    int rc = iovd_video_send(video, block->p_buffer, block->i_buffer, block->i_pts);
    if (rc == IOVD_NEED_IDR)
    {
        block_Release(block);
        return VLCDEC_SUCCESS;
    }
    if (rc != IOVD_OK)
        return Reload(dec, rc);
    if (Output(dec) != VLC_SUCCESS)
        return Reload(dec, IOVD_IO_ERROR);
    block_Release(block);
    return VLCDEC_SUCCESS;
}

static int Open(vlc_object_t *object)
{
    decoder_t *dec = (decoder_t *)object;
    if (dec->fmt_in.i_codec != VLC_CODEC_H264 ||
        iovd_api_version() != IOVD_API_VERSION)
        return VLC_EGENERIC;
    var_Create(dec, FAILED_VAR, VLC_VAR_BOOL);
    if (var_GetBool(dec, FAILED_VAR))
        return VLC_EGENERIC;

    bool available = false;
    if (iovd_enumerate(Probe, &available) != IOVD_OK || !available)
    {
        msg_Dbg(dec, "No available IOVideoDecode H.264 accelerator");
        return VLC_EGENERIC;
    }

    decoder_sys_t *sys = malloc(sizeof(*sys));
    if (!sys)
        return VLC_ENOMEM;
    int rc = iovd_video_open(IOVD_CODEC_H264, dec->fmt_in.p_extra,
                             dec->fmt_in.i_extra, &sys->video);
    if (rc != IOVD_OK)
    {
        free(sys);
        return VLC_EGENERIC;
    }
    if (es_format_Copy(&dec->fmt_out, &dec->fmt_in) != VLC_SUCCESS)
    {
        iovd_video_close(sys->video);
        free(sys);
        return VLC_ENOMEM;
    }
    dec->fmt_out.i_codec = dec->fmt_out.video.i_chroma = VLC_CODEC_NV12;
    if (!dec->fmt_out.video.i_sar_num || !dec->fmt_out.video.i_sar_den)
        dec->fmt_out.video.i_sar_num = dec->fmt_out.video.i_sar_den = 1;
    dec->p_sys = sys;
    dec->pf_decode = Decode;
    dec->pf_flush = Flush;
    msg_Dbg(dec, "Using IOVideoDecode %s (CPU NV12 output)", iovd_library_version());
    return VLC_SUCCESS;
}

static void Close(vlc_object_t *object)
{
    decoder_t *dec = (decoder_t *)object;
    iovd_video_close(dec->p_sys->video);
    free(dec->p_sys);
}
